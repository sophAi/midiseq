#pragma once

#include "midiseq/Types.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace midiseq {

enum class ScaleType : uint8_t {
    Chromatic = 0,
    Major,
    NaturalMinor,
    HarmonicMinor,
    Dorian,
    Mixolydian,
    PentatonicMajor,
    PentatonicMinor,
    Blues
};

uint16_t scaleBitmask(ScaleType scale) noexcept;
uint8_t quantizePitchToScale(uint8_t pitch, uint8_t root_key, ScaleType scale) noexcept;
std::vector<uint8_t> buildScalePitches(uint8_t root_key, ScaleType scale);
const char* scaleName(ScaleType scale) noexcept;

struct ProcessorContext {
    double bpm = 120.0;
    Tick current_tick = 0;
    uint8_t root_key = 0;  // 0 = C, 1 = C#, ..., 11 = B
    ScaleType scale = ScaleType::Chromatic;
};

struct TimedMidiMessage {
    Tick tick = 0;
    MidiMessage msg{};
};

class IMidiProcessor {
public:
    virtual ~IMidiProcessor() = default;

    virtual std::string name() const = 0;
    virtual std::unique_ptr<IMidiProcessor> clone() const = 0;

    void setEnabled(bool enabled) noexcept { enabled_ = enabled; }
    bool isEnabled() const noexcept { return enabled_; }

    virtual void processInput(const MidiMessage& msg,
                              Tick tick,
                              const ProcessorContext& ctx,
                              std::vector<TimedMidiMessage>& out) = 0;

    virtual void advance(Tick from_tick,
                         Tick to_tick,
                         const ProcessorContext& ctx,
                         std::vector<TimedMidiMessage>& out) = 0;

    virtual void reset(Tick tick, std::vector<TimedMidiMessage>& out) = 0;

protected:
    bool enabled_ = true;
};

// ---------------------------------------------------------------------------
// Scale Quantizer
// ---------------------------------------------------------------------------
struct ScaleQuantizerParams {
    uint8_t root_key = 0;
    ScaleType scale = ScaleType::Major;
    bool follow_song_scale = false;
};

class ScaleQuantizerProcessor final : public IMidiProcessor {
public:
    explicit ScaleQuantizerProcessor(ScaleQuantizerParams params = {});

    std::string name() const override { return "ScaleQuantizer"; }
    std::unique_ptr<IMidiProcessor> clone() const override;

    void setParams(const ScaleQuantizerParams& params) noexcept { params_ = params; }
    const ScaleQuantizerParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

private:
    ScaleQuantizerParams params_;
    std::array<std::array<int8_t, kNumNotes>, kNumChannels> mapped_pitch_{};
};

// ---------------------------------------------------------------------------
// Chord Generator (supports fixed qualities, diatonic harmony, inversions,
// Drop-2 voicing, and strum delay)
// ---------------------------------------------------------------------------
enum class ChordQuality : uint8_t {
    Major = 0,
    Minor,
    Maj7,
    Min7,
    Dom7,
    Sus2,
    Sus4,
    Dim,
    Aug,
    Power5,
    DiatonicTriad,
    Diatonic7th
};

struct ChordParams {
    ChordQuality quality = ChordQuality::Major;
    uint8_t root_key = 0;
    ScaleType scale = ScaleType::Major;
    bool follow_song_scale = false;
    int inversion = 0;      // 0 = root position, 1..3 = inversions
    bool drop2 = false;     // Drop 2nd voice from top down 1 octave
    int octave_shift = 0;   // -3..+3 octaves
    Tick strum_ticks = 0;   // 0 = simultaneous, >0 = strum spacing in ticks
    bool strum_down = false;
};

class ChordGeneratorProcessor final : public IMidiProcessor {
public:
    explicit ChordGeneratorProcessor(ChordParams params = {});

    std::string name() const override { return "ChordGenerator"; }
    std::unique_ptr<IMidiProcessor> clone() const override;

    void setParams(const ChordParams& params) noexcept { params_ = params; }
    const ChordParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

private:
    struct ActiveTone {
        uint8_t trigger_ch = 0;
        uint8_t trigger_pitch = 0;
        uint8_t out_pitch = 0;
    };

    struct PendingTone {
        Tick due_tick = 0;
        uint8_t trigger_ch = 0;
        uint8_t trigger_pitch = 0;
        uint8_t out_pitch = 0;
        uint8_t velocity = 100;
    };

    std::vector<uint8_t> buildChordPitches(uint8_t root_pitch, const ProcessorContext& ctx) const;

    ChordParams params_;
    std::vector<ActiveTone> active_tones_;
    std::vector<PendingTone> pending_tones_;
};

// ---------------------------------------------------------------------------
// Arpeggiator (Up/Down/UpDown/DownUp/Order/Random/ChordPulse, octaves, gate,
// latch, 16-step rhythm mask)
// ---------------------------------------------------------------------------
enum class ArpMode : uint8_t {
    Up = 0,
    Down,
    UpDown,
    DownUp,
    OrderPlayed,
    Random,
    ChordPulse
};

struct ArpParams {
    ArpMode mode = ArpMode::Up;
    Tick step_ticks = kPPQ / 4;   // 16th note (240 ticks)
    int octaves = 1;              // 1..4
    double gate = 0.75;           // 0.05..1.0 fraction of step_ticks
    bool latch = false;
    uint8_t velocity_override = 0;  // 0 = use incoming note velocity
    uint16_t step_mask = 0xFFFF;    // bit (step % 16) enables trigger
    uint32_t random_seed = 12345;
};

class ArpeggiatorProcessor final : public IMidiProcessor {
public:
    explicit ArpeggiatorProcessor(ArpParams params = {});

    std::string name() const override { return "Arpeggiator"; }
    std::unique_ptr<IMidiProcessor> clone() const override;

    void setParams(const ArpParams& params) noexcept;
    const ArpParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

private:
    struct HeldNote {
        uint8_t channel = 0;
        uint8_t pitch = 0;
        uint8_t velocity = 100;
    };

    struct PendingOff {
        Tick due_tick = 0;
        uint8_t channel = 0;
        uint8_t pitch = 0;
    };

    struct ActiveVoice {
        uint8_t channel = 0;
        uint8_t pitch = 0;
    };

    std::vector<HeldNote> buildArpPattern() const;
    void flushActive(Tick tick, std::vector<TimedMidiMessage>& out);
    void flushDueOffs(Tick before_tick, std::vector<TimedMidiMessage>& out);
    uint32_t nextRandom() noexcept;
    const std::vector<HeldNote>& activeSourceNotes() const noexcept;

    ArpParams params_;
    std::vector<HeldNote> held_notes_;
    std::vector<HeldNote> latched_notes_;
    std::vector<PendingOff> pending_offs_;
    std::vector<ActiveVoice> active_voices_;
    Tick next_step_tick_ = 0;
    size_t step_counter_ = 0;
    bool running_ = false;
    uint32_t rng_state_ = 12345;
};

// ---------------------------------------------------------------------------
// Processor Chain & Offline Block Renderer
// ---------------------------------------------------------------------------
class ProcessorChain {
public:
    ProcessorChain() = default;
    ProcessorChain(const ProcessorChain& other);
    ProcessorChain& operator=(const ProcessorChain& other);
    ProcessorChain(ProcessorChain&&) noexcept = default;
    ProcessorChain& operator=(ProcessorChain&&) noexcept = default;

    void add(std::unique_ptr<IMidiProcessor> proc);
    void clear() noexcept { stages_.clear(); }
    bool empty() const noexcept { return stages_.empty(); }
    size_t size() const noexcept { return stages_.size(); }

    IMidiProcessor* stage(size_t index) noexcept {
        return (index < stages_.size()) ? stages_[index].get() : nullptr;
    }
    const IMidiProcessor* stage(size_t index) const noexcept {
        return (index < stages_.size()) ? stages_[index].get() : nullptr;
    }

    ProcessorChain clone() const;

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out);

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out);

    void reset(Tick tick, std::vector<TimedMidiMessage>& out);

    // Non-destructive offline rendering of input notes over [0, length_ticks).
    // Does not mutate this chain's live state.
    std::vector<NoteEvent> renderNotes(const std::vector<NoteEvent>& input_notes,
                                       Tick length_ticks,
                                       const ProcessorContext& ctx) const;

private:
    std::vector<std::unique_ptr<IMidiProcessor>> stages_;
    std::vector<TimedMidiMessage> scratch_a_;
    std::vector<TimedMidiMessage> scratch_b_;
};

}  // namespace midiseq
