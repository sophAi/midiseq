#include "midiseq/SmfIo.hpp"

#include "midiseq/Pattern.hpp"
#include "midiseq/Types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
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
    // Clamp to SMF 1.0 28-bit maximum so we never emit illegal 5-byte VLQs.
    value = std::min<uint32_t>(value, 0x0FFFFFFFu);
    uint8_t buf[4];
    size_t count = 0;
    buf[count++] = static_cast<uint8_t>(value & 0x7F);
    value >>= 7;
    while (value > 0 && count < 4) {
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

        // Merge Tempo meta events (0xFF 0x51) and named Markers (0xFF 0x06) chronologically.
        auto writeTempoMeta = [&](uint32_t delta, double bpm_val) {
            const double safe_bpm = std::isfinite(bpm_val) ? std::clamp(bpm_val, 20.0, 400.0) : 120.0;
            const uint32_t us_per_beat = static_cast<uint32_t>(std::llround(60'000'000.0 / safe_bpm));
            writeVlq(trk, delta);
            trk.push_back(0xFF);
            trk.push_back(0x51);
            trk.push_back(0x03);
            trk.push_back(static_cast<uint8_t>((us_per_beat >> 16) & 0xFF));
            trk.push_back(static_cast<uint8_t>((us_per_beat >> 8) & 0xFF));
            trk.push_back(static_cast<uint8_t>(us_per_beat & 0xFF));
        };
        struct ConductorItem {
            Tick tick = 0;
            bool is_marker = false;
            double bpm = 120.0;
            std::string text;
        };
        std::vector<ConductorItem> cond_items;
        const auto compiled_tempos = song.compileTempoEvents();
        for (const auto& te : compiled_tempos) {
            if (te.tick <= 0) continue;
            cond_items.push_back({te.tick, false, te.bpm, {}});
        }
        for (const auto& m : song.markers) {
            if (m.name.empty() || m.tick < 0) continue;
            cond_items.push_back({m.tick, true, 0.0, m.name});
        }
        std::stable_sort(cond_items.begin(), cond_items.end(),
                         [](const ConductorItem& a, const ConductorItem& b) {
                             if (a.tick != b.tick) return a.tick < b.tick;
                             return static_cast<int>(a.is_marker) < static_cast<int>(b.is_marker);
                         });

        writeTempoMeta(0, song.effectiveBpmAtTick(0));
        Tick prev_t = 0;
        for (const auto& ci : cond_items) {
            const uint32_t delta = static_cast<uint32_t>(
                std::min<Tick>(std::max<Tick>(0, ci.tick - prev_t), 0x0FFFFFFFLL));
            if (ci.is_marker) {
                writeVlq(trk, delta);
                trk.push_back(0xFF);
                trk.push_back(0x06);
                writeVlq(trk, static_cast<uint32_t>(ci.text.size()));
                for (char c : ci.text) {
                    trk.push_back(static_cast<uint8_t>(c));
                }
            } else {
                writeTempoMeta(delta, ci.bpm);
            }
            prev_t = std::max(prev_t, ci.tick);
        }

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
            return eventOrderPriority(a.msg) < eventOrderPriority(b.msg);
        });

        std::vector<uint8_t> trk;
        const std::string& tname = song.tracks[ch].name;
        writeMetaText(trk, 0x03, tname.empty() ? ("Track " + std::to_string(ch + 1)) : tname);

        Tick prev_tick = 0;
        for (const auto& ev : evs) {
            const Tick cur = std::max<Tick>(prev_tick, ev.tick);
            const Tick raw_delta = cur - prev_tick;
            const uint32_t delta = static_cast<uint32_t>(std::min<Tick>(raw_delta, 0x0FFFFFFFLL));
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
    if (hdr_len > bytes.size() - 8) {
        if (error_out) *error_out = "Truncated SMF header chunk";
        return false;
    }
    pos = size_t{8} + static_cast<size_t>(hdr_len);

    static constexpr Tick kMaxImportTicks = static_cast<Tick>(kPPQ) * 4 * 10000;  // 10,000 bars cap
    double tempo_bpm = 120.0;
    std::vector<TempoEvent> imported_tempos;
    std::array<std::string, kNumChannels> track_names{};
    std::array<std::vector<NoteEvent>, kNumChannels> ch_notes{};
    std::array<std::vector<CCEvent>, kNumChannels> ch_ccs{};
    std::array<std::vector<PitchBendEvent>, kNumChannels> ch_pbs{};
    std::array<std::vector<BankProgramEvent>, kNumChannels> ch_bpcs{};
    Tick max_tick = 0;

    auto scaleTick = [division](Tick raw_tick) -> Tick {
        if (raw_tick <= 0) return 0;
        const Tick div = static_cast<Tick>(division);
        const Tick max_raw =
            (kMaxImportTicks * div + (div / 2) + static_cast<Tick>(kPPQ) - 1) / static_cast<Tick>(kPPQ);
        if (raw_tick > max_raw) {
            return -1;
        }
        const Tick scaled = (raw_tick * static_cast<Tick>(kPPQ) + (div / 2)) / div;
        return (scaled > kMaxImportTicks) ? -1 : scaled;
    };

    struct OpenNote {
        Tick start_tick = 0;
        uint8_t velocity = 100;
    };

    for (uint16_t t_idx = 0; t_idx < num_tracks;) {
        if (pos + 8 > bytes.size()) {
            if (error_out) *error_out = "Missing MTrk chunk";
            return false;
        }
        const bool is_mtrk = (bytes[pos] == 'M' && bytes[pos + 1] == 'T' &&
                              bytes[pos + 2] == 'r' && bytes[pos + 3] == 'k');
        pos += 4;
        uint32_t trk_len = 0;
        if (!readU32BE(bytes, pos, trk_len) || static_cast<size_t>(trk_len) > bytes.size() - pos) {
            if (error_out) *error_out = "Truncated SMF chunk";
            return false;
        }
        const size_t trk_end = pos + static_cast<size_t>(trk_len);
        if (!is_mtrk) {
            // Skip unknown non-MTrk chunks per SMF 1.0 spec.
            pos = trk_end;
            continue;
        }
        ++t_idx;
        Tick raw_tick = 0;
        Tick track_max_tick = 0;
        uint8_t running_status = 0;
        std::string cur_track_name;
        int first_channel_seen = -1;
        struct PendingBank {
            bool has_msb = false;
            Tick msb_tick = 0;
            uint8_t msb = 0;
            bool has_lsb = false;
            Tick lsb_tick = 0;
            uint8_t lsb = 0;
        };
        std::array<PendingBank, kNumChannels> pending_bank{};
        std::array<std::array<std::deque<OpenNote>, kNumNotes>, kNumChannels> open{};

        while (pos < trk_end) {
            uint32_t delta = 0;
            if (!readVlq(bytes, pos, trk_end, delta)) {
                if (error_out) *error_out = "Invalid VLQ delta time";
                return false;
            }
            raw_tick += static_cast<Tick>(delta);
            const Tick scaled = scaleTick(raw_tick);
            if (scaled < 0) {
                if (error_out) *error_out = "SMF file exceeds maximum supported length (10,000 bars)";
                return false;
            }
            if (scaled > track_max_tick) track_max_tick = scaled;
            if (scaled > max_tick) max_tick = scaled;

            if (pos >= trk_end) break;
            uint8_t status = bytes[pos];
            if (status >= 0x80) {
                ++pos;
                if (status < 0xF0) {
                    running_status = status;
                } else if (status < 0xF8) {
                    // Per SMF 1.0, Meta/SysEx/Common system events clear running status.
                    running_status = 0;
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
                if (meta_type == 0x51 && meta_len == 3) {
                    const uint32_t us = (static_cast<uint32_t>(bytes[pos]) << 16) |
                                        (static_cast<uint32_t>(bytes[pos + 1]) << 8) |
                                        static_cast<uint32_t>(bytes[pos + 2]);
                    if (us > 0) {
                        const double b = std::clamp(60'000'000.0 / static_cast<double>(us), 20.0, 400.0);
                        imported_tempos.push_back({scaled, b});
                        if (imported_tempos.size() == 1) {
                            tempo_bpm = b;
                        }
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
                if (!readVlq(bytes, pos, trk_end, syx_len) || static_cast<size_t>(syx_len) > trk_end - pos) {
                    if (error_out) *error_out = "Truncated SysEx event";
                    return false;
                }
                pos += syx_len;
                continue;
            }

            if (status >= 0xF1) {
                // System common/realtime status bytes are invalid in SMF; skip known payloads or reject.
                if (status == 0xF1 || status == 0xF3) {
                    if (pos >= trk_end) {
                        if (error_out) *error_out = "Truncated system common event";
                        return false;
                    }
                    ++pos;
                } else if (status == 0xF2) {
                    if (pos + 2 > trk_end) {
                        if (error_out) *error_out = "Truncated song position event";
                        return false;
                    }
                    pos += 2;
                }
                continue;
            }

            const uint8_t kind = status & 0xF0;
            const uint8_t ch = status & 0x0F;
            if (first_channel_seen < 0) first_channel_seen = ch;

            auto needByte = [&](uint8_t& b) -> bool {
                if (pos >= trk_end) {
                    if (error_out) *error_out = "Truncated MIDI channel event";
                    return false;
                }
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
                if (cc_num == 0) {
                    if (pending_bank[ch].has_msb) {
                        ch_ccs[ch].push_back({pending_bank[ch].msb_tick, ch, 0, pending_bank[ch].msb});
                    }
                    pending_bank[ch].has_msb = true;
                    pending_bank[ch].msb_tick = scaled;
                    pending_bank[ch].msb = cc_val;
                } else if (cc_num == 32) {
                    if (pending_bank[ch].has_lsb) {
                        ch_ccs[ch].push_back({pending_bank[ch].lsb_tick, ch, 32, pending_bank[ch].lsb});
                    }
                    pending_bank[ch].has_lsb = true;
                    pending_bank[ch].lsb_tick = scaled;
                    pending_bank[ch].lsb = cc_val;
                } else {
                    ch_ccs[ch].push_back({scaled, ch, cc_num, cc_val});
                }
            } else if (kind == 0xC0) {
                uint8_t pgm = 0;
                if (!needByte(pgm)) return false;
                pgm &= 0x7F;
                int16_t msb = -1;
                int16_t lsb = -1;
                if (pending_bank[ch].has_msb) {
                    if (scaled - pending_bank[ch].msb_tick <= 16) {
                        msb = static_cast<int16_t>(pending_bank[ch].msb);
                    } else {
                        ch_ccs[ch].push_back({pending_bank[ch].msb_tick, ch, 0, pending_bank[ch].msb});
                    }
                    pending_bank[ch].has_msb = false;
                }
                if (pending_bank[ch].has_lsb) {
                    if (scaled - pending_bank[ch].lsb_tick <= 16) {
                        lsb = static_cast<int16_t>(pending_bank[ch].lsb);
                    } else {
                        ch_ccs[ch].push_back({pending_bank[ch].lsb_tick, ch, 32, pending_bank[ch].lsb});
                    }
                    pending_bank[ch].has_lsb = false;
                }
                ch_bpcs[ch].push_back({scaled, ch, msb, lsb, pgm});
            } else if (kind == 0xD0) {
                uint8_t d1 = 0;
                if (!needByte(d1)) return false;
            } else if (kind == 0xE0) {
                uint8_t d1 = 0, d2 = 0;
                if (!needByte(d1) || !needByte(d2)) return false;
                const int raw14 = ((static_cast<int>(d2 & 0x7F) << 7) | static_cast<int>(d1 & 0x7F)) - 8192;
                const int16_t pb_val = static_cast<int16_t>(std::clamp(raw14, -8192, 8191));
                ch_pbs[ch].push_back({scaled, ch, pb_val});
            }
        }

        // Close any still-open notes and flush unconsumed bank-select CCs on this track.
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            if (pending_bank[ch].has_msb) {
                ch_ccs[ch].push_back({pending_bank[ch].msb_tick, ch, 0, pending_bank[ch].msb});
            }
            if (pending_bank[ch].has_lsb) {
                ch_ccs[ch].push_back({pending_bank[ch].lsb_tick, ch, 32, pending_bank[ch].lsb});
            }
            for (uint8_t p = 0; p < kNumNotes; ++p) {
                auto& q = open[ch][p];
                while (!q.empty()) {
                    const OpenNote on = q.front();
                    q.pop_front();
                    const Tick dur = std::max<Tick>(1, track_max_tick - on.start_tick);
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
    if (!imported_tempos.empty()) {
        std::stable_sort(imported_tempos.begin(), imported_tempos.end(),
                         [](const TempoEvent& a, const TempoEvent& b) { return a.tick < b.tick; });
        song.bpm = imported_tempos.front().bpm;
        if (imported_tempos.size() > 1 || imported_tempos.front().tick > 0) {
            for (const auto& te : imported_tempos) {
                song.setTempoEvent(te.tick, te.bpm);
            }
        }
    }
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

    // Pre-bucket all events into O(N) per-step slices (eliminates O(num_steps * N) scans).
    struct StepSlice {
        std::vector<NoteEvent> notes;
        std::vector<CCEvent> ccs;
        std::vector<PitchBendEvent> pbs;
        std::vector<BankProgramEvent> bpcs;
        bool any() const noexcept {
            return !notes.empty() || !ccs.empty() || !pbs.empty() || !bpcs.empty();
        }
    };
    std::array<std::vector<StepSlice>, kNumChannels> buckets{};
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        buckets[ch].resize(num_steps);
        for (const auto& n : ch_notes[ch]) {
            const size_t s = static_cast<size_t>(std::max<Tick>(0, n.start_tick) / step_len);
            if (s >= num_steps) continue;
            NoteEvent local = n;
            local.start_tick -= static_cast<Tick>(s) * step_len;
            if (local.start_tick + local.duration_tick > step_len) {
                local.duration_tick = std::max<Tick>(1, step_len - local.start_tick);
            }
            buckets[ch][s].notes.push_back(local);
        }
        for (const auto& cc : ch_ccs[ch]) {
            const size_t s = static_cast<size_t>(std::max<Tick>(0, cc.tick) / step_len);
            if (s >= num_steps) continue;
            CCEvent local = cc;
            local.tick -= static_cast<Tick>(s) * step_len;
            buckets[ch][s].ccs.push_back(local);
        }
        for (const auto& pb : ch_pbs[ch]) {
            const size_t s = static_cast<size_t>(std::max<Tick>(0, pb.tick) / step_len);
            if (s >= num_steps) continue;
            PitchBendEvent local = pb;
            local.tick -= static_cast<Tick>(s) * step_len;
            buckets[ch][s].pbs.push_back(local);
        }
        for (const auto& bpc : ch_bpcs[ch]) {
            const size_t s = static_cast<size_t>(std::max<Tick>(0, bpc.tick) / step_len);
            if (s >= num_steps) continue;
            BankProgramEvent local = bpc;
            local.tick -= static_cast<Tick>(s) * step_len;
            buckets[ch][s].bpcs.push_back(local);
        }
    }

    for (size_t s = 0; s < num_steps; ++s) {
        const size_t idx = song.addStep(step_len, "Part " + std::to_string(s + 1));

        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            auto& sl = buckets[ch][s];
            if (!sl.any()) {
                continue;
            }
            std::stable_sort(sl.ccs.begin(), sl.ccs.end(), [](const CCEvent& a, const CCEvent& b) {
                if (a.tick != b.tick) return a.tick < b.tick;
                return a.cc_number < b.cc_number;
            });
            std::stable_sort(sl.pbs.begin(), sl.pbs.end(), [](const PitchBendEvent& a, const PitchBendEvent& b) {
                return a.tick < b.tick;
            });
            std::stable_sort(sl.bpcs.begin(), sl.bpcs.end(), [](const BankProgramEvent& a, const BankProgramEvent& b) {
                return a.tick < b.tick;
            });
            const std::string bid = makeBlockId(ch, s);
            auto& blk = song.createBlock(bid, song.tracks[ch].name, ch, step_len, 4);
            for (const auto& n : sl.notes) {
                blk.addNote(n.start_tick, n.duration_tick, n.pitch, n.velocity, n.off_velocity, ch);
            }
            blk.sortNotes();
            blk.ccEventsMutable() = std::move(sl.ccs);
            blk.pitchBendEventsMutable() = std::move(sl.pbs);
            blk.bankProgramEventsMutable() = std::move(sl.bpcs);
            song.setCell(idx, ch, bid);
        }
    }

    song.syncClipsFromSteps();
    out_song = std::move(song);
    return true;
}

bool SmfIo::importFileToSong(const std::string& path,
                             Song& out_song,
                             const SmfImportOptions& opts,
                             std::string* error_out) {
    static constexpr uintmax_t kMaxSmfFileBytes = 64u * 1024u * 1024u;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        if (error_out) *error_out = "MIDI path is not a regular file: " + path;
        return false;
    }
    const uintmax_t fsize = std::filesystem::file_size(path, ec);
    if (ec || fsize == 0 || fsize > kMaxSmfFileBytes) {
        if (error_out) *error_out = "MIDI file is empty or exceeds size limit: " + path;
        return false;
    }
    std::ifstream ifs(path, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) {
        if (error_out) *error_out = "Failed to open MIDI file for reading: " + path;
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(fsize));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(fsize))) {
        if (error_out) *error_out = "Failed reading MIDI file: " + path;
        return false;
    }
    return importBytesToSong(buf, out_song, opts, error_out);
}

}  // namespace midiseq
