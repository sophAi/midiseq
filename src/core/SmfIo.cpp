#include "midiseq/SmfIo.hpp"

#include "midiseq/Pattern.hpp"
#include "midiseq/Types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <vector>

namespace midiseq {

namespace {

void writeU16BE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void writeU32BE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void writeVlq(std::vector<uint8_t>& out, uint32_t value) {
    uint8_t buf[5];
    size_t count = 0;
    buf[count++] = static_cast<uint8_t>(value & 0x7F);
    value >>= 7;
    while (value > 0) {
        buf[count++] = static_cast<uint8_t>((value & 0x7F) | 0x80);
        value >>= 7;
    }
    for (size_t i = count; i > 0; --i) {
        out.push_back(buf[i - 1]);
    }
}

void writeTrackChunk(std::vector<uint8_t>& out, const std::vector<uint8_t>& body) {
    out.push_back('M');
    out.push_back('T');
    out.push_back('r');
    out.push_back('k');
    writeU32BE(out, static_cast<uint32_t>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
}

void writeMetaText(std::vector<uint8_t>& trk, uint8_t meta_type, const std::string& text) {
    writeVlq(trk, 0);
    trk.push_back(0xFF);
    trk.push_back(meta_type);
    writeVlq(trk, static_cast<uint32_t>(text.size()));
    for (char c : text) {
        trk.push_back(static_cast<uint8_t>(c));
    }
}

bool readU16BE(const std::vector<uint8_t>& data, size_t& pos, uint16_t& out) {
    if (pos + 2 > data.size()) return false;
    out = static_cast<uint16_t>((static_cast<uint16_t>(data[pos]) << 8) | data[pos + 1]);
    pos += 2;
    return true;
}

bool readU32BE(const std::vector<uint8_t>& data, size_t& pos, uint32_t& out) {
    if (pos + 4 > data.size()) return false;
    out = (static_cast<uint32_t>(data[pos]) << 24) |
          (static_cast<uint32_t>(data[pos + 1]) << 16) |
          (static_cast<uint32_t>(data[pos + 2]) << 8) |
          static_cast<uint32_t>(data[pos + 3]);
    pos += 4;
    return true;
}

bool readVlq(const std::vector<uint8_t>& data, size_t& pos, size_t end, uint32_t& out) {
    out = 0;
    for (int i = 0; i < 4; ++i) {
        if (pos >= end) return false;
        const uint8_t b = data[pos++];
        out = (out << 7) | (b & 0x7F);
        if ((b & 0x80) == 0) {
            return true;
        }
    }
    return false;
}

std::string makeBlockId(uint8_t ch, size_t step_idx) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "M%u_%02zu", static_cast<unsigned>(ch + 1), step_idx);
    return std::string(buf);
}

}  // namespace

std::vector<uint8_t> SmfIo::exportSongToBytes(const Song& song) {
    const SequenceData seq = song.compileToSequence(false);
    const CompiledPlaybackBuffer compiled = CompiledPlaybackBuffer::compile(seq);

    // Bucket events by MIDI channel (0..15)
    std::array<std::vector<ScheduledEvent>, kNumChannels> by_ch{};
    for (const auto& ev : compiled.events) {
        if (ev.msg.type == MidiEventType::Clock ||
            ev.msg.type == MidiEventType::Start ||
            ev.msg.type == MidiEventType::Continue ||
            ev.msg.type == MidiEventType::Stop) {
            continue;
        }
        by_ch[ev.msg.channel & 0x0F].push_back(ev);
    }

    std::vector<uint8_t> active_channels;
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        if (!by_ch[ch].empty()) {
            active_channels.push_back(ch);
        }
    }

    std::vector<uint8_t> out;
    out.reserve(4096);

    // MThd header (Format 1, 1 tempo track + N channel tracks, PPQ = 960)
    out.push_back('M');
    out.push_back('T');
    out.push_back('h');
    out.push_back('d');
    writeU32BE(out, 6);
    writeU16BE(out, 1);
    writeU16BE(out, static_cast<uint16_t>(1 + active_channels.size()));
    writeU16BE(out, static_cast<uint16_t>(kPPQ));

    // Track 0: Conductor / Tempo Track
    {
        std::vector<uint8_t> trk;
        writeMetaText(trk, 0x03, "midiseq Conductor");

        // Time signature 4/4
        writeVlq(trk, 0);
        trk.push_back(0xFF);
        trk.push_back(0x58);
        trk.push_back(0x04);
        trk.push_back(4);   // numerator
        trk.push_back(2);   // denominator 2^2 = 4
        trk.push_back(24);  // MIDI clocks per metronome click
        trk.push_back(8);   // 32nd notes per 24 clocks

        // Tempo meta event
        const double safe_bpm = std::clamp(song.bpm, 20.0, 400.0);
        const uint32_t us_per_beat = static_cast<uint32_t>(std::llround(60'000'000.0 / safe_bpm));
        writeVlq(trk, 0);
        trk.push_back(0xFF);
        trk.push_back(0x51);
        trk.push_back(0x03);
        trk.push_back(static_cast<uint8_t>((us_per_beat >> 16) & 0xFF));
        trk.push_back(static_cast<uint8_t>((us_per_beat >> 8) & 0xFF));
        trk.push_back(static_cast<uint8_t>(us_per_beat & 0xFF));

        // End of Track
        writeVlq(trk, 0);
        trk.push_back(0xFF);
        trk.push_back(0x2F);
        trk.push_back(0x00);

        writeTrackChunk(out, trk);
    }

    // Channel tracks
    for (uint8_t ch : active_channels) {
        auto& evs = by_ch[ch];
        std::stable_sort(evs.begin(), evs.end(), [](const ScheduledEvent& a, const ScheduledEvent& b) {
            if (a.tick != b.tick) return a.tick < b.tick;
            return eventOrderPriority(a.msg.type) < eventOrderPriority(b.msg.type);
        });

        std::vector<uint8_t> trk;
        const std::string& tname = song.tracks[ch].name;
        writeMetaText(trk, 0x03, tname.empty() ? ("Track " + std::to_string(ch + 1)) : tname);

        Tick prev_tick = 0;
        for (const auto& ev : evs) {
            const Tick cur = std::max<Tick>(prev_tick, ev.tick);
            const uint32_t delta = static_cast<uint32_t>(cur - prev_tick);
            prev_tick = cur;

            switch (ev.msg.type) {
                case MidiEventType::NoteOff:
                    writeVlq(trk, delta);
                    trk.push_back(static_cast<uint8_t>(0x80 | ch));
                    trk.push_back(ev.msg.data1 & 0x7F);
                    trk.push_back(ev.msg.data2 & 0x7F);
                    break;
                case MidiEventType::NoteOn:
                    writeVlq(trk, delta);
                    trk.push_back(static_cast<uint8_t>(0x90 | ch));
                    trk.push_back(ev.msg.data1 & 0x7F);
                    trk.push_back(ev.msg.data2 & 0x7F);
                    break;
                case MidiEventType::ControlChange:
                    writeVlq(trk, delta);
                    trk.push_back(static_cast<uint8_t>(0xB0 | ch));
                    trk.push_back(ev.msg.data1 & 0x7F);
                    trk.push_back(ev.msg.data2 & 0x7F);
                    break;
                case MidiEventType::ProgramChange:
                    writeVlq(trk, delta);
                    trk.push_back(static_cast<uint8_t>(0xC0 | ch));
                    trk.push_back(ev.msg.data1 & 0x7F);
                    break;
                case MidiEventType::ChannelPressure:
                    writeVlq(trk, delta);
                    trk.push_back(static_cast<uint8_t>(0xD0 | ch));
                    trk.push_back(ev.msg.data1 & 0x7F);
                    break;
                case MidiEventType::PitchBend: {
                    const int val = std::clamp<int>(ev.msg.pitch_bend + 8192, 0, 16383);
                    writeVlq(trk, delta);
                    trk.push_back(static_cast<uint8_t>(0xE0 | ch));
                    trk.push_back(static_cast<uint8_t>(val & 0x7F));
                    trk.push_back(static_cast<uint8_t>((val >> 7) & 0x7F));
                    break;
                }
                default:
                    break;
            }
        }

        // End of Track
        writeVlq(trk, 0);
        trk.push_back(0xFF);
        trk.push_back(0x2F);
        trk.push_back(0x00);

        writeTrackChunk(out, trk);
    }

    return out;
}

bool SmfIo::exportSongToFile(const std::string& path,
                             const Song& song,
                             std::string* error_out) {
    const auto bytes = exportSongToBytes(song);
    std::ofstream ofs(path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        if (error_out) *error_out = "Failed to open MIDI file for writing: " + path;
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!ofs.good()) {
        if (error_out) *error_out = "Failed writing MIDI file: " + path;
        return false;
    }
    return true;
}

bool SmfIo::importBytesToSong(const std::vector<uint8_t>& bytes,
                              Song& out_song,
                              const SmfImportOptions& opts,
                              std::string* error_out) {
    size_t pos = 0;
    if (bytes.size() < 14 ||
        bytes[0] != 'M' || bytes[1] != 'T' || bytes[2] != 'h' || bytes[3] != 'd') {
        if (error_out) *error_out = "Invalid SMF header (missing MThd)";
        return false;
    }
    pos = 4;
    uint32_t hdr_len = 0;
    uint16_t format = 0;
    uint16_t num_tracks = 0;
    uint16_t division = 0;
    if (!readU32BE(bytes, pos, hdr_len) || hdr_len < 6 ||
        !readU16BE(bytes, pos, format) ||
        !readU16BE(bytes, pos, num_tracks) ||
        !readU16BE(bytes, pos, division)) {
        if (error_out) *error_out = "Truncated SMF header";
        return false;
    }
    if (format > 1) {
        if (error_out) *error_out = "Only SMF Format 0 and 1 are supported";
        return false;
    }
    if (division == 0 || (division & 0x8000) != 0) {
        if (error_out) *error_out = "SMPTE time division is not supported";
        return false;
    }
    pos = 8 + hdr_len;

    double tempo_bpm = 120.0;
    bool got_tempo = false;
    std::array<std::string, kNumChannels> track_names{};
    std::array<std::vector<NoteEvent>, kNumChannels> ch_notes{};
    std::array<std::vector<CCEvent>, kNumChannels> ch_ccs{};
    Tick max_tick = 0;

    auto scaleTick = [division](Tick raw_tick) -> Tick {
        return (raw_tick * static_cast<Tick>(kPPQ)) / static_cast<Tick>(division);
    };

    struct OpenNote {
        Tick start_tick = 0;
        uint8_t velocity = 100;
    };

    for (uint16_t t_idx = 0; t_idx < num_tracks; ++t_idx) {
        if (pos + 8 > bytes.size() ||
            bytes[pos] != 'M' || bytes[pos + 1] != 'T' || bytes[pos + 2] != 'r' || bytes[pos + 3] != 'k') {
            if (error_out) *error_out = "Missing MTrk chunk";
            return false;
        }
        pos += 4;
        uint32_t trk_len = 0;
        if (!readU32BE(bytes, pos, trk_len) || pos + trk_len > bytes.size()) {
            if (error_out) *error_out = "Truncated MTrk chunk";
            return false;
        }
        const size_t trk_end = pos + trk_len;
        Tick raw_tick = 0;
        uint8_t running_status = 0;
        std::string cur_track_name;
        int first_channel_seen = -1;
        std::array<std::array<std::deque<OpenNote>, kNumNotes>, kNumChannels> open{};

        while (pos < trk_end) {
            uint32_t delta = 0;
            if (!readVlq(bytes, pos, trk_end, delta)) {
                if (error_out) *error_out = "Invalid VLQ delta time";
                return false;
            }
            raw_tick += static_cast<Tick>(delta);
            const Tick scaled = scaleTick(raw_tick);
            if (scaled > max_tick) max_tick = scaled;

            if (pos >= trk_end) break;
            uint8_t status = bytes[pos];
            if (status >= 0x80) {
                ++pos;
                if (status < 0xF0) {
                    running_status = status;
                }
            } else {
                if (running_status == 0) {
                    if (error_out) *error_out = "Data byte encountered without running status";
                    return false;
                }
                status = running_status;
            }

            if (status == 0xFF) {
                // Meta event
                if (pos >= trk_end) break;
                const uint8_t meta_type = bytes[pos++];
                uint32_t meta_len = 0;
                if (!readVlq(bytes, pos, trk_end, meta_len) || pos + meta_len > trk_end) {
                    if (error_out) *error_out = "Truncated meta event";
                    return false;
                }
                if (meta_type == 0x51 && meta_len == 3 && !got_tempo) {
                    const uint32_t us = (static_cast<uint32_t>(bytes[pos]) << 16) |
                                        (static_cast<uint32_t>(bytes[pos + 1]) << 8) |
                                        static_cast<uint32_t>(bytes[pos + 2]);
                    if (us > 0) {
                        tempo_bpm = std::clamp(60'000'000.0 / static_cast<double>(us), 20.0, 400.0);
                        got_tempo = true;
                    }
                } else if (meta_type == 0x03 && cur_track_name.empty()) {
                    cur_track_name.assign(reinterpret_cast<const char*>(&bytes[pos]), meta_len);
                } else if (meta_type == 0x2F) {
                    pos += meta_len;
                    break;
                }
                pos += meta_len;
                continue;
            }

            if (status == 0xF0 || status == 0xF7) {
                uint32_t syx_len = 0;
                if (!readVlq(bytes, pos, trk_end, syx_len) || pos + syx_len > trk_end) {
                    if (error_out) *error_out = "Truncated SysEx event";
                    return false;
                }
                pos += syx_len;
                continue;
            }

            const uint8_t kind = status & 0xF0;
            const uint8_t ch = status & 0x0F;
            if (first_channel_seen < 0) first_channel_seen = ch;

            auto needByte = [&](uint8_t& b) -> bool {
                if (pos >= trk_end) return false;
                b = bytes[pos++];
                return true;
            };

            if (kind == 0x80 || kind == 0x90) {
                uint8_t pitch = 0;
                uint8_t vel = 0;
                if (!needByte(pitch) || !needByte(vel)) return false;
                pitch &= 0x7F;
                vel &= 0x7F;
                if (kind == 0x90 && vel > 0) {
                    open[ch][pitch].push_back({scaled, vel});
                } else {
                    auto& q = open[ch][pitch];
                    if (!q.empty()) {
                        const OpenNote on = q.front();
                        q.pop_front();
                        const Tick dur = std::max<Tick>(1, scaled - on.start_tick);
                        ch_notes[ch].push_back({0, on.start_tick, dur, ch, pitch, on.velocity, vel});
                    }
                }
            } else if (kind == 0xA0) {
                uint8_t d1 = 0, d2 = 0;
                if (!needByte(d1) || !needByte(d2)) return false;
            } else if (kind == 0xB0) {
                uint8_t cc_num = 0, cc_val = 0;
                if (!needByte(cc_num) || !needByte(cc_val)) return false;
                cc_num &= 0x7F;
                cc_val &= 0x7F;
                ch_ccs[ch].push_back({scaled, ch, cc_num, cc_val});
            } else if (kind == 0xC0) {
                uint8_t pgm = 0;
                if (!needByte(pgm)) return false;
                // Program Changes are intentionally not imported into TrackConfig
                // so external synth (syxg100-standalone) retains full voice ownership.
            } else if (kind == 0xD0) {
                uint8_t d1 = 0;
                if (!needByte(d1)) return false;
            } else if (kind == 0xE0) {
                uint8_t d1 = 0, d2 = 0;
                if (!needByte(d1) || !needByte(d2)) return false;
            }
        }

        // Close any still-open notes on this track.
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            for (uint8_t p = 0; p < kNumNotes; ++p) {
                auto& q = open[ch][p];
                while (!q.empty()) {
                    const OpenNote on = q.front();
                    q.pop_front();
                    const Tick dur = std::max<Tick>(1, max_tick - on.start_tick);
                    ch_notes[ch].push_back({0, on.start_tick, dur, ch, p, on.velocity, 0});
                }
            }
        }

        if (first_channel_seen >= 0 && !cur_track_name.empty() &&
            track_names[static_cast<size_t>(first_channel_seen)].empty()) {
            track_names[static_cast<size_t>(first_channel_seen)] = cur_track_name;
        }

        pos = trk_end;
    }

    Song song;
    song.bpm = tempo_bpm;
    song.root_key = 0;
    song.scale = ScaleType::Major;

    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        if (!track_names[ch].empty()) {
            song.tracks[ch].name = track_names[ch];
        }
    }

    constexpr Tick kBarTicks = 4 * kPPQ;
    const Tick total_bars = std::max<Tick>(1, (max_tick + kBarTicks - 1) / kBarTicks);
    const Tick step_len = (opts.bars_per_step > 0)
                              ? (static_cast<Tick>(opts.bars_per_step) * kBarTicks)
                              : (total_bars * kBarTicks);
    const size_t num_steps = static_cast<size_t>((total_bars * kBarTicks + step_len - 1) / step_len);

    for (size_t s = 0; s < num_steps; ++s) {
        const Tick step_start = static_cast<Tick>(s) * step_len;
        const Tick step_end = step_start + step_len;
        const size_t idx = song.addStep(step_len, "Part " + std::to_string(s + 1));

        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            bool any = false;
            std::vector<NoteEvent> slice_notes;
            for (const auto& n : ch_notes[ch]) {
                if (n.start_tick >= step_start && n.start_tick < step_end) {
                    NoteEvent local = n;
                    local.start_tick -= step_start;
                    if (local.start_tick + local.duration_tick > step_len) {
                        local.duration_tick = std::max<Tick>(1, step_len - local.start_tick);
                    }
                    slice_notes.push_back(local);
                    any = true;
                }
            }
            std::vector<CCEvent> slice_ccs;
            for (const auto& cc : ch_ccs[ch]) {
                if (cc.tick >= step_start && cc.tick < step_end) {
                    CCEvent local = cc;
                    local.tick -= step_start;
                    slice_ccs.push_back(local);
                    any = true;
                }
            }
            if (!any) {
                continue;
            }
            const std::string bid = makeBlockId(ch, s);
            auto& blk = song.createBlock(bid, song.tracks[ch].name, ch, step_len, 4);
            for (const auto& n : slice_notes) {
                blk.addNote(n.start_tick, n.duration_tick, n.pitch, n.velocity, n.off_velocity, ch);
            }
            blk.sortNotes();
            blk.ccEventsMutable() = std::move(slice_ccs);
            song.setCell(idx, ch, bid);
        }
    }

    out_song = std::move(song);
    return true;
}

bool SmfIo::importFileToSong(const std::string& path,
                             Song& out_song,
                             const SmfImportOptions& opts,
                             std::string* error_out) {
    std::ifstream ifs(path, std::ios::in | std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        if (error_out) *error_out = "Failed to open MIDI file for reading: " + path;
        return false;
    }
    const std::streamsize sz = ifs.tellg();
    if (sz <= 0) {
        if (error_out) *error_out = "MIDI file is empty: " + path;
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) {
        if (error_out) *error_out = "Failed reading MIDI file: " + path;
        return false;
    }
    return importBytesToSong(buf, out_song, opts, error_out);
}

}  // namespace midiseq
