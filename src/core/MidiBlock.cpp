#include "midiseq/MidiBlock.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace midiseq {

MidiBlock::MidiBlock(std::string id_in,
                     std::string name_in,
                     uint8_t default_channel_in,
                     Tick length_ticks_in,
                     int lpb_in)
    : id(std::move(id_in)),
      name(name_in.empty() ? id : std::move(name_in)),
      default_channel(static_cast<uint8_t>(default_channel_in & 0x0F)),
      length_ticks(std::max<Tick>(1, length_ticks_in)) {
    if (!setLpb(lpb_in)) {
        lpb_ = 4;
    }
}

bool MidiBlock::setLpb(int lpb) noexcept {
    if (lpb <= 0 || lpb > kPPQ || (kPPQ % lpb) != 0) {
        return false;
    }
    lpb_ = lpb;
    return true;
}

int MidiBlock::rowCount() const noexcept {
    const Tick tpr = ticksPerRow();
    if (tpr <= 0 || length_ticks <= 0) {
        return 0;
    }
    return static_cast<int>((length_ticks + tpr - 1) / tpr);
}

uint64_t MidiBlock::addNote(Tick start_tick,
                            Tick duration_tick,
                            uint8_t pitch,
                            uint8_t velocity,
                            uint8_t off_velocity,
                            int channel_override) {
    const uint8_t ch = (channel_override >= 0)
                           ? static_cast<uint8_t>(channel_override & 0x0F)
                           : static_cast<uint8_t>(default_channel & 0x0F);
    const uint64_t nid = next_note_id_++;
    NoteEvent ev;
    ev.id = nid;
    ev.start_tick = std::max<Tick>(0, start_tick);
    ev.duration_tick = std::max<Tick>(1, duration_tick);
    ev.channel = ch;
    ev.pitch = static_cast<uint8_t>(pitch & 0x7F);
    ev.velocity = static_cast<uint8_t>(std::clamp<int>(velocity, 1, 127));
    ev.off_velocity = static_cast<uint8_t>(off_velocity & 0x7F);
    notes_.push_back(ev);
    return nid;
}

uint64_t MidiBlock::insertNoteWithId(const NoteEvent& note) {
    NoteEvent copy = note;
    if (copy.id == 0) {
        copy.id = next_note_id_++;
    } else if (copy.id >= next_note_id_) {
        next_note_id_ = copy.id + 1;
    }
    copy.start_tick = std::max<Tick>(0, copy.start_tick);
    copy.duration_tick = std::max<Tick>(1, copy.duration_tick);
    copy.channel = static_cast<uint8_t>(copy.channel & 0x0F);
    copy.pitch = static_cast<uint8_t>(copy.pitch & 0x7F);
    copy.velocity = static_cast<uint8_t>(std::clamp<int>(copy.velocity, 1, 127));
    copy.off_velocity = static_cast<uint8_t>(copy.off_velocity & 0x7F);
    notes_.push_back(copy);
    return copy.id;
}

bool MidiBlock::removeNote(uint64_t note_id) {
    const auto old_size = notes_.size();
    notes_.erase(
        std::remove_if(notes_.begin(), notes_.end(),
                       [note_id](const NoteEvent& n) { return n.id == note_id; }),
        notes_.end());
    return notes_.size() != old_size;
}

NoteEvent* MidiBlock::findNote(uint64_t note_id) noexcept {
    for (auto& n : notes_) {
        if (n.id == note_id) {
            return &n;
        }
    }
    return nullptr;
}

const NoteEvent* MidiBlock::findNote(uint64_t note_id) const noexcept {
    for (const auto& n : notes_) {
        if (n.id == note_id) {
            return &n;
        }
    }
    return nullptr;
}

bool MidiBlock::moveResizeNote(uint64_t note_id, Tick new_start, Tick new_duration, uint8_t new_pitch) {
    NoteEvent* n = findNote(note_id);
    if (!n) {
        return false;
    }
    n->start_tick = std::max<Tick>(0, new_start);
    n->duration_tick = std::max<Tick>(1, new_duration);
    n->pitch = static_cast<uint8_t>(new_pitch & 0x7F);
    return true;
}

void MidiBlock::transpose(int semitones) {
    for (auto& n : notes_) {
        n.pitch = static_cast<uint8_t>(std::clamp(static_cast<int>(n.pitch) + semitones, 0, 127));
    }
}

void MidiBlock::quantize(Tick grid_ticks, double strength) {
    if (grid_ticks <= 0) {
        return;
    }
    const double s = std::clamp(strength, 0.0, 1.0);
    for (auto& n : notes_) {
        const Tick snapped = static_cast<Tick>(
            std::llround(static_cast<double>(n.start_tick) / static_cast<double>(grid_ticks)) * grid_ticks);
        const double blended = static_cast<double>(n.start_tick) + s * static_cast<double>(snapped - n.start_tick);
        n.start_tick = std::max<Tick>(0, static_cast<Tick>(std::llround(blended)));
    }
}

void MidiBlock::sortNotes() {
    std::stable_sort(notes_.begin(), notes_.end(), [](const NoteEvent& a, const NoteEvent& b) {
        if (a.start_tick != b.start_tick) {
            return a.start_tick < b.start_tick;
        }
        if (a.pitch != b.pitch) {
            return a.pitch < b.pitch;
        }
        return a.id < b.id;
    });
}

void MidiBlock::setCCEvent(Tick tick, uint8_t cc_number, uint8_t value, int channel_override) {
    const Tick t = std::max<Tick>(0, tick);
    const uint8_t num = static_cast<uint8_t>(cc_number & 0x7F);
    const uint8_t val = static_cast<uint8_t>(value & 0x7F);
    const uint8_t ch = (channel_override >= 0)
                           ? static_cast<uint8_t>(channel_override & 0x0F)
                           : static_cast<uint8_t>(default_channel & 0x0F);

    auto cmp = [](const CCEvent& a, const CCEvent& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        return a.cc_number < b.cc_number;
    };
    const CCEvent key{t, ch, num, val};
    auto it = std::lower_bound(cc_events_.begin(), cc_events_.end(), key, cmp);
    if (it != cc_events_.end() && it->tick == t && it->cc_number == num) {
        it->value = val;
        it->channel = ch;
        // Remove any rare duplicate entries at same (tick, cc_number).
        auto dup = it + 1;
        while (dup != cc_events_.end() && dup->tick == t && dup->cc_number == num) {
            dup = cc_events_.erase(dup);
        }
    } else {
        cc_events_.insert(it, key);
    }
}

void MidiBlock::eraseCCRange(uint8_t cc_number, Tick from_tick, Tick to_tick) {
    const uint8_t num = static_cast<uint8_t>(cc_number & 0x7F);
    const Tick lo = std::min(from_tick, to_tick);
    const Tick hi = std::max(from_tick, to_tick);
    cc_events_.erase(
        std::remove_if(cc_events_.begin(), cc_events_.end(),
                       [num, lo, hi](const CCEvent& ev) {
                           return ev.cc_number == num && ev.tick >= lo && ev.tick <= hi;
                       }),
        cc_events_.end());
}

void MidiBlock::clearCC(uint8_t cc_number) {
    const uint8_t num = static_cast<uint8_t>(cc_number & 0x7F);
    cc_events_.erase(
        std::remove_if(cc_events_.begin(), cc_events_.end(),
                       [num](const CCEvent& ev) { return ev.cc_number == num; }),
        cc_events_.end());
}

bool MidiBlock::hasCC(uint8_t cc_number) const noexcept {
    const uint8_t num = static_cast<uint8_t>(cc_number & 0x7F);
    for (const auto& ev : cc_events_) {
        if (ev.cc_number == num) {
            return true;
        }
    }
    return false;
}

void MidiBlock::thinCC(uint8_t cc_number, int min_delta) {
    const uint8_t num = static_cast<uint8_t>(cc_number & 0x7F);
    std::stable_sort(cc_events_.begin(), cc_events_.end(), [](const CCEvent& a, const CCEvent& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        return a.cc_number < b.cc_number;
    });
    if (min_delta <= 0) {
        return;
    }
    size_t last_match = cc_events_.size();
    for (size_t i = cc_events_.size(); i > 0; --i) {
        if (cc_events_[i - 1].cc_number == num) {
            last_match = i - 1;
            break;
        }
    }
    bool have_prev = false;
    uint8_t prev_val = 0;
    std::vector<CCEvent> kept;
    kept.reserve(cc_events_.size());
    for (size_t i = 0; i < cc_events_.size(); ++i) {
        const auto& ev = cc_events_[i];
        if (ev.cc_number != num) {
            kept.push_back(ev);
            continue;
        }
        const bool is_last = (i == last_match);
        const int diff = have_prev ? std::abs(static_cast<int>(ev.value) - static_cast<int>(prev_val)) : min_delta;
        if (!have_prev || (is_last && ev.value != prev_val) || diff >= min_delta) {
            kept.push_back(ev);
            prev_val = ev.value;
            have_prev = true;
        }
    }
    cc_events_ = std::move(kept);
}

void MidiBlock::setPitchBendEvent(Tick tick, int16_t value, int channel_override) {
    const Tick t = std::max<Tick>(0, tick);
    const int16_t val = static_cast<int16_t>(std::clamp<int>(value, -8192, 8191));
    const uint8_t ch = (channel_override >= 0)
                           ? static_cast<uint8_t>(channel_override & 0x0F)
                           : static_cast<uint8_t>(default_channel & 0x0F);

    const PitchBendEvent key{t, ch, val};
    auto it = std::lower_bound(pitch_bend_events_.begin(), pitch_bend_events_.end(), key,
                               [](const PitchBendEvent& a, const PitchBendEvent& b) {
                                   return a.tick < b.tick;
                               });
    if (it != pitch_bend_events_.end() && it->tick == t) {
        it->value = val;
        it->channel = ch;
        auto dup = it + 1;
        while (dup != pitch_bend_events_.end() && dup->tick == t) {
            dup = pitch_bend_events_.erase(dup);
        }
    } else {
        pitch_bend_events_.insert(it, key);
    }
}

void MidiBlock::erasePitchBendRange(Tick from_tick, Tick to_tick) {
    const Tick lo = std::min(from_tick, to_tick);
    const Tick hi = std::max(from_tick, to_tick);
    pitch_bend_events_.erase(
        std::remove_if(pitch_bend_events_.begin(), pitch_bend_events_.end(),
                       [lo, hi](const PitchBendEvent& ev) {
                           return ev.tick >= lo && ev.tick <= hi;
                       }),
        pitch_bend_events_.end());
}

void MidiBlock::thinPitchBend(int min_delta) {
    std::stable_sort(pitch_bend_events_.begin(), pitch_bend_events_.end(),
                     [](const PitchBendEvent& a, const PitchBendEvent& b) {
                         return a.tick < b.tick;
                     });
    if (min_delta <= 0 || pitch_bend_events_.empty()) {
        return;
    }
    const size_t last_idx = pitch_bend_events_.size() - 1;
    bool have_prev = false;
    int16_t prev_val = 0;
    std::vector<PitchBendEvent> kept;
    kept.reserve(pitch_bend_events_.size());
    for (size_t i = 0; i < pitch_bend_events_.size(); ++i) {
        const auto& ev = pitch_bend_events_[i];
        const bool is_last = (i == last_idx);
        const int diff = have_prev ? std::abs(static_cast<int>(ev.value) - static_cast<int>(prev_val)) : min_delta;
        if (!have_prev || (is_last && ev.value != prev_val) || diff >= min_delta) {
            kept.push_back(ev);
            prev_val = ev.value;
            have_prev = true;
        }
    }
    pitch_bend_events_ = std::move(kept);
}

void MidiBlock::setBankProgramEvent(Tick tick,
                                    int16_t bank_msb,
                                    int16_t bank_lsb,
                                    uint8_t program,
                                    int channel_override) {
    const Tick t = std::max<Tick>(0, tick);
    const uint8_t ch = (channel_override >= 0)
                           ? static_cast<uint8_t>(channel_override & 0x0F)
                           : static_cast<uint8_t>(default_channel & 0x0F);
    const int16_t msb = std::clamp<int16_t>(bank_msb, -1, 127);
    const int16_t lsb = std::clamp<int16_t>(bank_lsb, -1, 127);
    const uint8_t pgm = static_cast<uint8_t>(program & 0x7F);

    const BankProgramEvent key{t, ch, msb, lsb, pgm};
    auto it = std::lower_bound(bank_program_events_.begin(), bank_program_events_.end(), key,
                               [](const BankProgramEvent& a, const BankProgramEvent& b) {
                                   return a.tick < b.tick;
                               });
    if (it != bank_program_events_.end() && it->tick == t) {
        it->channel = ch;
        it->bank_msb = msb;
        it->bank_lsb = lsb;
        it->program = pgm;
        auto dup = it + 1;
        while (dup != bank_program_events_.end() && dup->tick == t) {
            dup = bank_program_events_.erase(dup);
        }
    } else {
        bank_program_events_.insert(it, key);
    }
}

MidiBlock::RenderFingerprint MidiBlock::computeRenderFingerprint(uint8_t song_root_key,
                                                                 ScaleType song_scale) const noexcept {
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 0x9E3779B97F4A7C15ULL;

    auto mix = [&](uint64_t v) noexcept {
        h1 = hashutil::mixU64(h1, v);
        h2 = hashutil::mixU64(h2, v ^ 0xBF58476D1CE4E5B9ULL);
    };

    mix(static_cast<uint64_t>(default_channel & 0x0F));
    mix(static_cast<uint64_t>(length_ticks));
    mix(static_cast<uint64_t>(notes_.size()));
    for (const auto& n : notes_) {
        mix(static_cast<uint64_t>(n.start_tick));
        mix(static_cast<uint64_t>(n.duration_tick));
        mix(static_cast<uint64_t>(n.channel));
        mix(static_cast<uint64_t>(n.pitch));
        mix(static_cast<uint64_t>(n.velocity));
        mix(static_cast<uint64_t>(n.off_velocity));
    }
    mix(static_cast<uint64_t>(cc_events_.size()));
    for (const auto& cc : cc_events_) {
        mix(static_cast<uint64_t>(cc.tick));
        mix(static_cast<uint64_t>(cc.channel));
        mix(static_cast<uint64_t>(cc.cc_number));
        mix(static_cast<uint64_t>(cc.value));
    }
    const uint64_t proc_hash = processors_.computeStateHash();
    mix(proc_hash);
    if (processors_.dependsOnSongScale()) {
        mix(static_cast<uint64_t>(song_root_key % 12));
        mix(static_cast<uint64_t>(song_scale));
        mix(0x5CA1E1ULL);
    } else {
        mix(0x5CA1E0ULL);
    }
    return {h1, h2};
}

MidiBlock::RenderedBlockData MidiBlock::renderEffectiveEvents(const ProcessorContext& ctx) const {
    if (processors_.empty()) {
        return {notes_, cc_events_};
    }
    ProcessorContext eff_ctx = ctx;
    eff_ctx.default_channel = static_cast<uint8_t>(default_channel & 0x0F);

    std::vector<TimedMidiMessage> input_ccs;
    input_ccs.reserve(cc_events_.size());
    for (const auto& ev : cc_events_) {
        input_ccs.push_back({ev.tick, MidiMessage::cc(ev.channel, ev.cc_number, ev.value)});
    }
    const auto consumed_mask = processors_.boundCcMask(true);
    auto chain_out = processors_.renderEvents(notes_, input_ccs, length_ticks, eff_ctx);

    RenderedBlockData result;
    result.notes = std::move(chain_out.notes);
    result.cc_events.reserve(cc_events_.size() + chain_out.cc_messages.size());
    for (const auto& ev : cc_events_) {
        // Bound Dummy CCs modulate FX parameters internally and never leak to MIDI output.
        if (!consumed_mask[ev.cc_number & 0x7F]) {
            result.cc_events.push_back(ev);
        }
    }

    if (!chain_out.cc_messages.empty()) {
        auto cmp = [](const CCEvent& a, const CCEvent& b) {
            if (a.tick != b.tick) return a.tick < b.tick;
            return a.cc_number < b.cc_number;
        };
        std::stable_sort(result.cc_events.begin(), result.cc_events.end(), cmp);
        for (const auto& tm : chain_out.cc_messages) {
            if (tm.msg.type != MidiEventType::ControlChange) continue;
            const Tick t = std::max<Tick>(0, tm.tick);
            const uint8_t ch = static_cast<uint8_t>(tm.msg.channel & 0x0F);
            const uint8_t num = static_cast<uint8_t>(tm.msg.data1 & 0x7F);
            const uint8_t val = static_cast<uint8_t>(tm.msg.data2 & 0x7F);
            if (consumed_mask[num]) continue;
            const CCEvent key{t, ch, num, val};
            auto it = std::lower_bound(result.cc_events.begin(), result.cc_events.end(), key, cmp);
            if (it != result.cc_events.end() && it->tick == t && it->cc_number == num) {
                it->channel = ch;
                it->value = val;
            } else {
                result.cc_events.insert(it, key);
            }
        }
    }
    return result;
}

std::vector<NoteEvent> MidiBlock::renderEffectiveNotes(const ProcessorContext& ctx) const {
    return renderEffectiveEvents(ctx).notes;
}

void MidiBlock::bakeProcessorsInPlace(const ProcessorContext& ctx) {
    if (processors_.empty()) {
        return;
    }
    auto rendered = renderEffectiveEvents(ctx);
    notes_.clear();
    notes_.reserve(rendered.notes.size());
    next_note_id_ = 1;
    for (const auto& n : rendered.notes) {
        addNote(n.start_tick, n.duration_tick, n.pitch, n.velocity, n.off_velocity, n.channel);
    }
    cc_events_ = std::move(rendered.cc_events);
    processors_.clear();
}

}  // namespace midiseq
