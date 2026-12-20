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

std::vector<NoteEvent> MidiBlock::renderEffectiveNotes(const ProcessorContext& ctx) const {
    if (processors_.empty()) {
        return notes_;
    }
    return processors_.renderNotes(notes_, length_ticks, ctx);
}

void MidiBlock::bakeProcessorsInPlace(const ProcessorContext& ctx) {
    if (processors_.empty()) {
        return;
    }
    auto rendered = renderEffectiveNotes(ctx);
    notes_.clear();
    notes_.reserve(rendered.size());
    next_note_id_ = 1;
    for (const auto& n : rendered) {
        addNote(n.start_tick, n.duration_tick, n.pitch, n.velocity, n.off_velocity, n.channel);
    }
    processors_.clear();
}

}  // namespace midiseq
