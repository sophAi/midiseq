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

struct PitchBendEvent {
    Tick tick = 0;
    uint8_t channel = 0;
    int16_t value = 0;  // -8192..+8191 (0 = center)
};

struct BankProgramEvent {
    Tick tick = 0;
    uint8_t channel = 0;
    int16_t bank_msb = -1;  // -1 = omit CC0, 0..127 = send CC0
    int16_t bank_lsb = -1;  // -1 = omit CC32, 0..127 = send CC32
    uint8_t program = 0;    // 0..127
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
    std::string description;
    std::vector<std::string> tags;
    uint8_t default_channel = 0;
    Tick length_ticks = kPPQ * 4;
    bool is_melody = false;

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
    void setCCEvent(Tick tick, uint8_t cc_number, uint8_t value, int channel_override = -1);
    void eraseCCRange(uint8_t cc_number, Tick from_tick, Tick to_tick);
    void clearCC(uint8_t cc_number);
    bool hasCC(uint8_t cc_number) const noexcept;
    void thinCC(uint8_t cc_number, int min_delta = 1);

    const std::vector<PitchBendEvent>& pitchBendEvents() const noexcept { return pitch_bend_events_; }
    std::vector<PitchBendEvent>& pitchBendEventsMutable() noexcept { return pitch_bend_events_; }
    void setPitchBendEvent(Tick tick, int16_t value, int channel_override = -1);
    void erasePitchBendRange(Tick from_tick, Tick to_tick);
    void clearPitchBend() noexcept { pitch_bend_events_.clear(); }
    bool hasPitchBend() const noexcept { return !pitch_bend_events_.empty(); }
    void thinPitchBend(int min_delta = 1);

    const std::vector<BankProgramEvent>& bankProgramEvents() const noexcept { return bank_program_events_; }
    std::vector<BankProgramEvent>& bankProgramEventsMutable() noexcept { return bank_program_events_; }
    void setBankProgramEvent(Tick tick,
                             int16_t bank_msb,
                             int16_t bank_lsb,
                             uint8_t program,
                             int channel_override = -1);
    void clearBankProgramEvents() noexcept { bank_program_events_.clear(); }
    bool hasBankProgramEvents() const noexcept { return !bank_program_events_.empty(); }

    ProcessorChain& processors() noexcept { return processors_; }
    const ProcessorChain& processors() const noexcept { return processors_; }

    // Non-destructive render through attached ProcessorChain (if empty, returns notes_ / cc_events_).
    struct RenderedBlockData {
        std::vector<NoteEvent> notes;
        std::vector<CCEvent> cc_events;
    };
    struct RenderFingerprint {
        uint64_t h1 = 0;
        uint64_t h2 = 0;
        bool operator==(const RenderFingerprint&) const noexcept = default;
    };
    RenderFingerprint computeRenderFingerprint(uint8_t song_root_key, ScaleType song_scale) const noexcept;
    RenderedBlockData renderEffectiveEvents(const ProcessorContext& ctx) const;
    std::vector<NoteEvent> renderEffectiveNotes(const ProcessorContext& ctx) const;

    // Permanently replaces notes_ with rendered output, merges rendered CCs, and clears ProcessorChain.
    void bakeProcessorsInPlace(const ProcessorContext& ctx);

private:
    int lpb_ = 4;  // Lines Per Beat; must divide kPPQ (960)
    uint64_t next_note_id_ = 1;
    std::vector<NoteEvent> notes_;
    std::vector<CCEvent> cc_events_;
    std::vector<PitchBendEvent> pitch_bend_events_;
    std::vector<BankProgramEvent> bank_program_events_;
    ProcessorChain processors_;
};

}  // namespace midiseq
