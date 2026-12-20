#pragma once

#include "midiseq/MidiProcessor.hpp"
#include "midiseq/Types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace midiseq {

struct CCEvent {
    Tick tick = 0;
    uint8_t channel = 0;
    uint8_t cc_number = 0;
    uint8_t value = 0;
};

// Canonical Tick-based sub-component shared losslessly by Piano Roll and Tracker views.
// Holds static source/trigger notes plus an optional non-destructive ProcessorChain.
class MidiBlock {
public:
    MidiBlock() = default;
    explicit MidiBlock(std::string id,
                       std::string name = {},
                       uint8_t default_channel = 0,
                       Tick length_ticks = kPPQ * 4,
                       int lpb = 4);

    MidiBlock(const MidiBlock&) = default;
    MidiBlock& operator=(const MidiBlock&) = default;
    MidiBlock(MidiBlock&&) noexcept = default;
    MidiBlock& operator=(MidiBlock&&) noexcept = default;

    std::string id;
    std::string name;
    uint8_t default_channel = 0;
    Tick length_ticks = kPPQ * 4;

    int lpb() const noexcept { return lpb_; }
    bool setLpb(int lpb) noexcept;
    Tick ticksPerRow() const noexcept { return kPPQ / lpb_; }
    int rowCount() const noexcept;

    uint64_t addNote(Tick start_tick,
                     Tick duration_tick,
                     uint8_t pitch,
                     uint8_t velocity,
                     uint8_t off_velocity = 0,
                     int channel_override = -1);

    uint64_t insertNoteWithId(const NoteEvent& note);
    bool removeNote(uint64_t note_id);
    NoteEvent* findNote(uint64_t note_id) noexcept;
    const NoteEvent* findNote(uint64_t note_id) const noexcept;
    bool moveResizeNote(uint64_t note_id, Tick new_start, Tick new_duration, uint8_t new_pitch);

    void clearNotes() noexcept { notes_.clear(); }
    void transpose(int semitones);
    void quantize(Tick grid_ticks, double strength = 1.0);
    void sortNotes();

    const std::vector<NoteEvent>& notes() const noexcept { return notes_; }
    std::vector<NoteEvent>& notesMutable() noexcept { return notes_; }

    const std::vector<CCEvent>& ccEvents() const noexcept { return cc_events_; }
    std::vector<CCEvent>& ccEventsMutable() noexcept { return cc_events_; }

    ProcessorChain& processors() noexcept { return processors_; }
    const ProcessorChain& processors() const noexcept { return processors_; }

    // Non-destructive render through attached ProcessorChain (if empty, returns notes_).
    std::vector<NoteEvent> renderEffectiveNotes(const ProcessorContext& ctx) const;

    // Permanently replaces notes_ with rendered output and clears ProcessorChain.
    void bakeProcessorsInPlace(const ProcessorContext& ctx);

private:
    int lpb_ = 4;  // Lines Per Beat; must divide kPPQ (960)
    uint64_t next_note_id_ = 1;
    std::vector<NoteEvent> notes_;
    std::vector<CCEvent> cc_events_;
    ProcessorChain processors_;
};

}  // namespace midiseq
