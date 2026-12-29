#pragma once

#include "midiseq/Types.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace midiseq {

namespace hashutil {
inline uint64_t mixU64(uint64_t h, uint64_t v) noexcept {
    // FNV-1a mix + SplitMix avalanche for strong bit diffusion
    h ^= v;
    h *= 1099511628211ULL;
    h ^= (h >> 31);
    return h;
}
inline uint64_t mixI64(uint64_t h, int64_t v) noexcept {
    return mixU64(h, static_cast<uint64_t>(v));
}
inline uint64_t mixBool(uint64_t h, bool v) noexcept {
    return mixU64(h, v ? 0xA5A5A5A5ULL : 0x5A5A5A5AULL);
}
inline uint64_t mixDouble(uint64_t h, double v) noexcept {
    uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return mixU64(h, bits);
}
inline uint64_t mixString(uint64_t h, const std::string& s) noexcept {
    h = mixU64(h, static_cast<uint64_t>(s.size()));
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}
}  // namespace hashutil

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
    uint8_t default_channel = 0;  // Block default MIDI channel for generator FX
};

struct TimedMidiMessage {
    Tick tick = 0;
    MidiMessage msg{};
};

// ---------------------------------------------------------------------------
// Flattened Block Dummy-CC Parameter Modulation Matrix
// ---------------------------------------------------------------------------
enum class ParamControlKind : uint8_t {
    Combo = 0,
    Numeric = 1,
    CheckBox = 2
};

enum class CcMapMode : uint8_t {
    Direct = 0,   // Combo: cc_val -> index; Numeric: clamped raw cc_val; CheckBox: >=64 ON
    Linear = 1,   // Numeric: 0..127 linearly mapped to [out_min, out_max]
    Stepped = 2   // Combo: 0..127 evenly partitioned across N items
};

struct ProcessorParamSpec {
    std::string id;
    std::string label;
    ParamControlKind kind = ParamControlKind::Numeric;
    double min_val = 0.0;
    double max_val = 1.0;
    bool is_integer = true;
    std::vector<std::string> combo_items;
};

struct CcParamBinding {
    uint8_t cc_number = 50;  // Default Dummy CC range 50..60 (any 0..127 allowed)
    std::string param_id;
    CcMapMode mode = CcMapMode::Linear;
    double out_min = 0.0;
    double out_max = 1.0;
    bool invert = false;     // CheckBox only: true => >=64 OFF
    bool enabled = true;
};

struct MatrixBindingEntry {
    size_t stage_index = 0;
    std::string stage_name;
    CcParamBinding binding;
    ProcessorParamSpec spec;
};

CcParamBinding defaultBindingForSpec(const ProcessorParamSpec& spec, uint8_t cc_number = 50);
double evaluateCcBindingValue(const ProcessorParamSpec& spec,
                              const CcParamBinding& binding,
                              uint8_t cc_value) noexcept;
uint8_t inverseCcBindingValue(const ProcessorParamSpec& spec,
                              const CcParamBinding& binding,
                              double target_param_value) noexcept;
std::string formatCcBindingRule(const ProcessorParamSpec& spec, const CcParamBinding& binding);
std::string formatEvaluatedParamValue(const ProcessorParamSpec& spec, double value);

class IMidiProcessor {
public:
    virtual ~IMidiProcessor() = default;

    virtual std::string name() const = 0;
    virtual std::unique_ptr<IMidiProcessor> clone() const = 0;

    void setEnabled(bool enabled) noexcept { enabled_ = enabled; }
    bool isEnabled() const noexcept { return enabled_; }

    // True when this processor generates notes even on an empty Block.
    virtual bool isGenerator() const noexcept { return false; }

    // Flattened Dummy-CC modulation parameter reflection (Stage 1: Combo / Numeric / CheckBox).
    virtual std::vector<ProcessorParamSpec> modulatableParams() const { return {}; }
    virtual bool applyModulatedParam(const std::string& param_id, double value) {
        (void)param_id;
        (void)value;
        return false;
    }

    std::optional<ProcessorParamSpec> findParamSpec(const std::string& param_id) const {
        for (const auto& spec : modulatableParams()) {
            if (spec.id == param_id) {
                return spec;
            }
        }
        return std::nullopt;
    }

    const std::vector<CcParamBinding>& ccBindings() const noexcept { return cc_bindings_; }
    const CcParamBinding* findCcBinding(const std::string& param_id) const noexcept;
    void setCcBinding(const CcParamBinding& binding);
    bool removeCcBinding(const std::string& param_id);
    void clearCcBindings() noexcept { cc_bindings_.clear(); }

    // Returns the earliest internal scheduled event tick strictly > after_tick, or < 0 if none.
    virtual Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept {
        (void)after_tick;
        (void)ctx;
        return -1;
    }

    // Optional whole-block offline pass hook for global lookahead FX (e.g. ChordOptimizer).
    // When enabled and returning true, ProcessorChain::renderEvents() flushes upstream stages
    // into a NoteEvent vector, executes processBlockNotes() globally, and feeds downstream stages.
    virtual bool isBlockPassProcessor() const noexcept { return false; }
    virtual std::vector<NoteEvent> processBlockNotes(
        const std::vector<NoteEvent>& in_notes,
        const std::vector<TimedMidiMessage>& dummy_ccs,
        Tick length_ticks,
        const ProcessorContext& ctx) const {
        (void)dummy_ccs;
        (void)length_ticks;
        (void)ctx;
        return in_notes;
    }

    // Deterministic content fingerprint helpers for persistent per-block render caching.
    virtual bool dependsOnSongScale() const noexcept { return false; }
    virtual uint64_t computeParamsHash() const noexcept = 0;
    uint64_t computeStateHash() const noexcept;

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
    void copyBaseTo(IMidiProcessor& dst) const {
        dst.enabled_ = enabled_;
        dst.cc_bindings_ = cc_bindings_;
    }

    bool enabled_ = true;
    std::vector<CcParamBinding> cc_bindings_;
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
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    bool dependsOnSongScale() const noexcept override { return enabled_ && params_.follow_song_scale; }
    uint64_t computeParamsHash() const noexcept override;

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
    std::array<std::array<uint16_t, kNumNotes>, kNumChannels> out_refcount_{};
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
    Diatonic7th,
    Diatonic9th,
    DiatonicAdd9,
    Maj9,
    Min9,
    Dom9,
    Dom13,
    Min11,
    SixNine,
    NineSus4,
    HalfDim7,
    Dim7,
    Dom7b9,
    Dom7Sharp9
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
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    bool dependsOnSongScale() const noexcept override { return enabled_ && params_.follow_song_scale; }
    uint64_t computeParamsHash() const noexcept override;
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

    void setParams(const ChordParams& params) noexcept;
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
// Chord Progression Generator (Preset Library, Functional Markov Generator,
// Custom Degrees/Roman Numerals; AutoGrid zero-input & StepOnInput modes)
// Emits pure root notes designed to feed ChordGenerator -> ChordVariation -> Arp.
// ---------------------------------------------------------------------------
enum class ProgressionSource : uint8_t {
    Preset = 0,
    Markov,
    Custom
};

enum class ProgressionTriggerMode : uint8_t {
    AutoGrid = 0,
    StepOnInput
};

enum class ProgressionPreset : uint8_t {
    PopAxis = 0,       // I - V - vi - IV
    PopSensitive,      // vi - IV - I - V
    FiftiesDooWop,     // I - vi - IV - V
    RoyalRoad,         // IV - V - iii - vi
    Canon,             // I - V - vi - iii - IV - I - IV - V
    Jazz2516,          // ii - V - I - vi
    Jazz1625,          // I - vi - ii - V
    Jazz3625,          // iii - vi - ii - V
    RockMixolydian,    // I - bVII - IV - I
    AndalusianMinor,   // i - bVII - bVI - V
    EpicMinor,         // i - bVI - bIII - bVII
    Blues12Bar,        // 12-bar I-IV-V blues
    CityPopTwoOfUs,    // IV - III - vi - v (Just the Two of Us)
    CityPopRoyal8,     // IV - V - iii - vi - ii - V - I - I
    JazzMinor251,      // ii - V - i - i (Minor ii-V-i)
    JazzBackdoor,      // IV - bVII - I - I
    JazzColtraneCycle, // I - bIII - bVI - bII - V - I
    FunkDorianVamp,    // i - IV (Dorian vamp)
    FunkSyncVamp,      // i - i - IV - bVII
    ElectronicaHypnotic // i - bVII - bVI - bVII
};

struct ChordProgressionParams {
    ProgressionSource source = ProgressionSource::Preset;
    ProgressionTriggerMode trigger_mode = ProgressionTriggerMode::AutoGrid;
    ProgressionPreset preset = ProgressionPreset::PopAxis;
    uint8_t root_key = 0;
    ScaleType scale = ScaleType::Major;
    bool follow_song_scale = true;
    Tick chord_ticks = kPPQ * 4;  // 1 Bar
    double gate = 0.95;           // 0.25..1.0
    int base_octave = 3;          // 1..6 (3 => C3 = 48)
    uint8_t velocity = 90;        // 1..127
    int markov_length = 4;        // 2..16
    int markov_tension = 30;      // 0..100
    uint32_t random_seed = 12345;
    std::string custom_degrees = "1 5 6 4";
};

class ChordProgressionProcessor final : public IMidiProcessor {
public:
    struct ResolvedStep {
        bool is_rest = false;
        uint8_t pitch = 48;
        std::string label;
    };

    explicit ChordProgressionProcessor(ChordProgressionParams params = {});

    std::string name() const override { return "ChordProgression"; }
    std::unique_ptr<IMidiProcessor> clone() const override;
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    bool dependsOnSongScale() const noexcept override { return enabled_ && params_.follow_song_scale; }
    uint64_t computeParamsHash() const noexcept override;

    bool isGenerator() const noexcept override;
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

    void setParams(const ChordProgressionParams& params);
    const ChordProgressionParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

    static std::vector<ResolvedStep> resolveSequence(const ChordProgressionParams& params,
                                                     const ProcessorContext& ctx);

private:
    const std::vector<ResolvedStep>& getCachedSequence(const ProcessorContext& ctx);

    ChordProgressionParams params_;
    std::vector<ResolvedStep> resolved_cache_;
    uint8_t cached_key_ = 0;
    ScaleType cached_scale_ = ScaleType::Major;
    bool cache_valid_ = false;
    size_t step_index_ = 0;
    int8_t auto_active_ch_ = -1;
    int8_t auto_active_pitch_ = -1;
    std::array<std::array<int8_t, kNumNotes>, kNumChannels> mapped_pitch_{};  // -1 none, -2 rest, >=0 pitch
};

// ---------------------------------------------------------------------------
// Chord Variation (Voicing & Voice-Leading Engine for polyphonic input chords)
// Keeps chord pitch classes intact while applying 8 complementary fingerings,
// smooth voice leading, deterministic variation modes, cluster aggregation,
// and group-aware NoteOff tracking.
// ---------------------------------------------------------------------------
enum class VoicingStyle : uint8_t {
    Close = 0,
    Open,
    Drop2,
    Drop3,
    Drop2And4,
    Shell,
    PianoSplit,
    GuitarFretboard,
    RootlessA,
    RootlessB,
    Quartal
};

enum class VoiceLeadingMode : uint8_t {
    Off = 0,
    SmoothAll,
    SmoothKeepBass
};

enum class VariationMode : uint8_t {
    Fixed = 0,
    CycleInversions,
    SeededRandom
};

struct ChordVariationParams {
    VoicingStyle style = VoicingStyle::Drop2;
    VoiceLeadingMode voice_leading = VoiceLeadingMode::Off;
    VariationMode variation_mode = VariationMode::Fixed;
    int inversion_offset = 0;         // -3..+3
    uint8_t min_pitch = 48;           // C3
    uint8_t max_pitch = 79;           // G5
    int guitar_min_fret = 0;          // 0..15
    int guitar_max_fret = 5;          // 3..20 (effective >= guitar_min_fret + 3)
    Tick cluster_window_ticks = 10;   // 0..60 (0 = exact same-tick cluster)
    Tick strum_ticks = 0;             // 0..240
    bool strum_down = false;
    uint32_t random_seed = 12345;
};

class ChordVariationProcessor final : public IMidiProcessor {
public:
    explicit ChordVariationProcessor(ChordVariationParams params = {});

    std::string name() const override { return "ChordVariation"; }
    std::unique_ptr<IMidiProcessor> clone() const override;
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    uint64_t computeParamsHash() const noexcept override;
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

    void setParams(const ChordVariationParams& params) noexcept;
    const ChordVariationParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

    static std::vector<uint8_t> computeVoicing(const std::vector<uint8_t>& input_pitches,
                                               const ChordVariationParams& params,
                                               const std::vector<uint8_t>* prev_voicing = nullptr,
                                               int dynamic_inv_delta = 0,
                                               uint32_t* rng_state = nullptr);

private:
    struct PendingNote {
        uint8_t pitch = 0;
        uint8_t velocity = 100;
    };

    struct PendingCluster {
        bool active = false;
        Tick start_tick = 0;
        Tick due_tick = 0;
        std::vector<PendingNote> notes;
    };

    struct ActiveGroup {
        uint64_t group_id = 0;
        uint8_t channel = 0;
        std::vector<uint8_t> source_pitches;
        std::vector<uint8_t> output_pitches;
    };

    struct PendingStrum {
        Tick due_tick = 0;
        uint64_t group_id = 0;
        uint8_t channel = 0;
        uint8_t pitch = 0;
        uint8_t velocity = 100;
    };

    void flushCluster(uint8_t ch, Tick emit_tick, std::vector<TimedMidiMessage>& out);
    void releaseSourcePitch(uint8_t ch, uint8_t in_pitch, Tick tick, std::vector<TimedMidiMessage>& out);
    bool isOutputPitchHeldByOther(uint8_t ch, uint8_t out_pitch, uint64_t exclude_group_id) const noexcept;
    bool isOutputPitchSounding(uint8_t ch, uint8_t out_pitch) const noexcept;
    uint32_t nextRandom() noexcept;

    ChordVariationParams params_;
    std::array<PendingCluster, kNumChannels> pending_clusters_{};
    std::array<std::vector<uint8_t>, kNumChannels> prev_voicing_{};
    std::vector<ActiveGroup> active_groups_;
    std::vector<PendingStrum> pending_strums_;
    uint64_t next_group_id_ = 1;
    size_t chord_counter_ = 0;
    uint32_t rng_state_ = 12345;
};

// ---------------------------------------------------------------------------
// Chord Optimizer (Whole-Block Viterbi / Cyclic-DP Global Voice Leading)
// ---------------------------------------------------------------------------
enum class ChordOptPreset : uint8_t {
    BalancedPop = 0,
    JazzSmooth,
    OpenCinematic,
    TightComp,
    PianoBallad,
    Custom
};

enum class ChordOptVoicingPool : uint8_t {
    AutoMix = 0,
    CloseOnly,
    OpenSpread,
    Drop2Drop3,
    PianoSplit
};

enum class ChordOptBassStrategy : uint8_t {
    KeepRootBass = 0,
    SmoothSlash,
    FreeInversion
};

enum class ChordOptTopContour : uint8_t {
    Smooth = 0,
    Arch,
    Ascending,
    Descending
};

struct ChordOptimizerParams {
    ChordOptPreset preset = ChordOptPreset::BalancedPop;
    ChordOptVoicingPool voicing_pool = ChordOptVoicingPool::AutoMix;
    ChordOptBassStrategy bass_strategy = ChordOptBassStrategy::KeepRootBass;
    uint8_t min_pitch = 48;          // C3
    uint8_t max_pitch = 79;          // G5
    uint8_t target_center = 60;      // C4
    int openness_pct = 50;           // 0..100
    int common_tone_weight_pct = 70; // 0..100
    ChordOptTopContour top_contour = ChordOptTopContour::Smooth;
    bool loop_aware = true;
    bool low_interval_guard = true;
    bool keep_top_melody = false;
    Tick cluster_window_ticks = 20;  // 0..60
};

struct ChordOptStats {
    int chord_count = 0;
    int input_motion_st = 0;
    int output_motion_st = 0;
    int loop_input_motion_st = 0;
    int loop_output_motion_st = 0;
    int common_tones_kept = 0;
    double avg_spread_st = 0.0;
    int low_interval_fixes = 0;
};

class ChordOptimizerProcessor final : public IMidiProcessor {
public:
    explicit ChordOptimizerProcessor(ChordOptimizerParams params = {});

    std::string name() const override { return "ChordOptimizer"; }
    std::unique_ptr<IMidiProcessor> clone() const override;
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    uint64_t computeParamsHash() const noexcept override;
    bool isBlockPassProcessor() const noexcept override { return enabled_; }
    std::vector<NoteEvent> processBlockNotes(
        const std::vector<NoteEvent>& in_notes,
        const std::vector<TimedMidiMessage>& dummy_ccs,
        Tick length_ticks,
        const ProcessorContext& ctx) const override;

    void setParams(const ChordOptimizerParams& params) noexcept;
    const ChordOptimizerParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

    static ChordOptimizerParams presetParams(ChordOptPreset preset) noexcept;
    static std::vector<NoteEvent> optimizeBlockNotes(
        const std::vector<NoteEvent>& in_notes,
        const ChordOptimizerParams& base_params,
        const std::vector<TimedMidiMessage>& dummy_ccs,
        const std::vector<CcParamBinding>& bindings,
        Tick length_ticks,
        ChordOptStats* stats_out = nullptr);

private:
    ChordOptimizerParams params_;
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
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    uint64_t computeParamsHash() const noexcept override;
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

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
// Drum Pattern Generator (Scheme A: 12 Genre Weighted Presets + Euclidean
// Polymetric 2..32 steps + 6x16 Custom Grid, Drummer Physics, Auto Fill,
// Crash, Hi-Hat Choke, Swing, Humanize — stateless seek-deterministic)
// ---------------------------------------------------------------------------
static constexpr size_t kNumDrumVoices = 6;

enum class DrumSource : uint8_t {
    Preset = 0,
    Euclidean,
    Custom
};

enum class DrumPreset : uint8_t {
    Rock = 0,
    Pop8Beat,
    Funk16Beat,
    HipHopBoomBap,
    Trap,
    HouseFourOnFloor,
    Disco,
    JazzSwing,
    BossaNova,
    ReggaeOneDrop,
    Ballad,
    MetalDoubleKick
};

enum class DrumTimeFeel : uint8_t {
    Normal = 0,
    HalfTime,
    DoubleTime,
    Triplet12
};

enum class DrumInputMode : uint8_t {
    Layer = 0,
    Replace
};

enum class DrumVoice : uint8_t {
    Kick = 0,
    Snare,
    ClapRim,
    ClosedHat,
    OpenHat,
    PercRide
};

struct DrumEuclideanVoice {
    int steps = 16;    // 2..32
    int pulses = 0;    // 0..steps
    int rotation = 0;  // 0..steps-1
};

struct DrumPatternParams {
    DrumSource source = DrumSource::Preset;
    DrumPreset preset = DrumPreset::Rock;
    DrumTimeFeel time_feel = DrumTimeFeel::Normal;
    DrumInputMode input_mode = DrumInputMode::Layer;
    bool force_channel_10 = true;  // true => MIDI Ch 10 (0-based 9), false => ctx.default_channel

    // GM / XG default pitches: Kick, Snare, Clap/Rim, Closed HH, Open HH, Ride/Perc
    std::array<uint8_t, kNumDrumVoices> voice_pitches{36, 38, 39, 42, 46, 51};
    std::array<bool, kNumDrumVoices> voice_muted{false, false, false, false, false, false};

    int kick_density = 55;   // 0..100
    int snare_density = 55;  // 0..100
    int hat_density = 65;    // 0..100

    std::array<DrumEuclideanVoice, kNumDrumVoices> euclidean{{
        {16, 4, 0},
        {16, 2, 4},
        {16, 0, 0},
        {16, 8, 0},
        {16, 2, 2},
        {16, 0, 0},
    }};

    // 0 = Off, 1 = Ghost, 2 = Normal, 3 = Accent (steps 0..11 used in Triplet12 feel)
    std::array<std::array<uint8_t, 16>, kNumDrumVoices> custom_grid{};

    int ghost_amount = 25;     // 0..100
    int fill_every_bars = 4;   // 0 = Off, 2, 4, 8
    int fill_intensity = 55;   // 0..100
    bool crash_after_fill = true;
    bool hihat_choke = true;
    int swing_pct = 50;        // 50..75
    int humanize_ticks = 0;    // 0..40 (at kPPQ = 960)
    int humanize_vel = 6;      // 0..30
    uint8_t base_velocity = 100;  // 1..127
    uint32_t random_seed = 12345;

    uint8_t crash_pitch = 49;
    uint8_t tom_hi_pitch = 50;
    uint8_t tom_mid_pitch = 47;
    uint8_t tom_low_pitch = 45;
};

class DrumPatternProcessor final : public IMidiProcessor {
public:
    explicit DrumPatternProcessor(DrumPatternParams params = {});

    std::string name() const override { return "DrumPattern"; }
    std::unique_ptr<IMidiProcessor> clone() const override;
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    uint64_t computeParamsHash() const noexcept override;

    bool isGenerator() const noexcept override { return enabled_; }
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

    void setParams(const DrumPatternParams& params) noexcept;
    const DrumPatternParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

    static bool euclideanHit(int step_index, int steps, int pulses, int rotation) noexcept;
    static std::array<std::array<uint8_t, 16>, kNumDrumVoices> previewPatternGrid(
        const DrumPatternParams& params,
        int64_t bar_idx = 0) noexcept;

private:
    struct PlannedHit {
        Tick on_tick = 0;
        Tick off_tick = 0;
        uint8_t channel = 9;
        uint8_t pitch = 36;
        uint8_t velocity = 100;
        bool is_open_hat = false;
        bool is_closed_hat = false;
    };

    struct PendingOff {
        Tick due_tick = 0;
        uint8_t channel = 9;
        uint8_t pitch = 36;
    };

    static constexpr size_t kMaxHitsPerBar = 256;

    void ensureBarPlan(int64_t bar_idx, uint8_t out_ch) const noexcept;
    void appendHit(const PlannedHit& hit) const noexcept;

    DrumPatternParams params_;
    mutable int64_t cached_bar_ = -1;
    mutable uint8_t cached_ch_ = 9;
    mutable size_t cached_hit_count_ = 0;
    mutable std::array<PlannedHit, kMaxHitsPerBar> cached_hits_{};
    std::vector<PendingOff> pending_offs_;
};

// ---------------------------------------------------------------------------
// Bassline Generator (Monophonic, chord-aware + scale-aware, causal Option 1:
// 100% identical between real-time playback and offline rendering)
// ---------------------------------------------------------------------------
enum class BassSource : uint8_t {
    Preset = 0,
    Custom
};

enum class BassPreset : uint8_t {
    JazzWalking = 0,
    JazzTwoFeel,
    CityPopOctave,
    CityPopDisco,
    Funk16thGhost,
    FunkSlapPop,
    ElectronicaRolling16,
    ElectronicaAcid303
};

enum class BassStepMode : uint8_t {
    Off = 0,
    Ghost = 1,
    Normal = 2,
    Accent = 3,
    Slide = 4
};

enum class BassStepRole : uint8_t {
    Root = 0,
    Octave = 1,
    Fifth = 2,
    Third = 3,
    Seventh = 4,
    Approach = 5
};

struct BassPreviewStep {
    BassStepMode mode = BassStepMode::Off;
    BassStepRole role = BassStepRole::Root;
};

struct BasslineParams {
    BassSource source = BassSource::Preset;
    BassPreset preset = BassPreset::Funk16thGhost;
    bool follow_song_scale = true;
    uint8_t root_key = 0;
    ScaleType scale = ScaleType::Major;
    int octave_shift = -1;        // -3..+2
    uint8_t min_pitch = 28;       // E1 (12..96)
    uint8_t max_pitch = 60;       // C4 (24..108)
    int density = 65;             // 0..100
    int octave_jump_pct = 35;     // 0..100
    int approach_pct = 55;        // 0..100
    int ghost_pct = 25;           // 0..100
    int slide_pct = 20;           // 0..100
    int gate_pct = 80;            // 15..110
    int swing_pct = 50;           // 50..75
    uint8_t base_velocity = 100;  // 1..127
    int accent_boost = 22;        // 0..40
    uint32_t random_seed = 12345;
    std::array<uint8_t, 16> custom_modes{};  // BassStepMode 0..4
    std::array<uint8_t, 16> custom_roles{};  // BassStepRole 0..5
};

class BasslineProcessor final : public IMidiProcessor {
public:
    explicit BasslineProcessor(BasslineParams params = {});

    std::string name() const override { return "BasslineGenerator"; }
    std::unique_ptr<IMidiProcessor> clone() const override;
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    bool dependsOnSongScale() const noexcept override { return enabled_ && params_.follow_song_scale; }
    uint64_t computeParamsHash() const noexcept override;
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

    void setParams(const BasslineParams& params) noexcept;
    const BasslineParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

    static std::array<BassPreviewStep, 16> previewBarPattern(const BasslineParams& params,
                                                             int64_t bar_idx = 0) noexcept;

private:
    struct HeldNote {
        uint8_t channel = 0;
        uint8_t pitch = 48;
        uint8_t velocity = 100;
    };

    struct PendingOff {
        Tick due_tick = 0;
        uint8_t channel = 0;
        uint8_t pitch = 36;
    };

    Tick swingOffsetForStep(int step_idx) const noexcept;
    uint8_t resolvePitch(const std::vector<HeldNote>& chord,
                         BassStepRole role,
                         int64_t bar_idx,
                         int step_idx,
                         const ProcessorContext& ctx) const noexcept;
    void flushDueOffs(Tick before_tick, std::vector<TimedMidiMessage>& out);
    void flushAllOffs(Tick tick, std::vector<TimedMidiMessage>& out);

    BasslineParams params_;
    std::vector<HeldNote> held_notes_;
    std::vector<HeldNote> last_held_snapshot_;
    Tick last_release_tick_ = -1;
    bool sounding_active_ = false;
    uint8_t sounding_ch_ = 0;
    uint8_t sounding_pitch_ = 36;
    bool prev_was_slide_ = false;
    std::vector<PendingOff> pending_offs_;
    int64_t last_triggered_abs_step_ = -1;
};

// ---------------------------------------------------------------------------
// Rhythm Comp / Gate Engine (syncopated chord comping, Trance gate, strum,
// voicing split, and Tie sustain)
// ---------------------------------------------------------------------------
enum class RhythmSource : uint8_t {
    Preset = 0,
    Custom
};

enum class RhythmPreset : uint8_t {
    JazzCharleston = 0,
    JazzSyncComp,
    CityPopEP,
    CityPopBrassStab,
    FunkGuitar16th,
    FunkClavinet,
    ElectronicaTranceGate,
    ElectronicaHouseStab
};

enum class RhythmTimeFeel : uint8_t {
    Sixteenth16 = 0,
    Triplet12,
    Eighth8
};

enum class RhythmVoicingSplit : uint8_t {
    FullChord = 0,
    BassAltTop,
    GhostTopOnly
};

enum class RhythmStrumMode : uint8_t {
    Off = 0,
    Down,
    Up,
    Alternate
};

enum class RhythmStepMode : uint8_t {
    Off = 0,
    Ghost = 1,
    Normal = 2,
    Accent = 3,
    Tie = 4
};

struct RhythmCompParams {
    RhythmSource source = RhythmSource::Preset;
    RhythmPreset preset = RhythmPreset::CityPopEP;
    RhythmTimeFeel time_feel = RhythmTimeFeel::Sixteenth16;
    RhythmVoicingSplit voicing_split = RhythmVoicingSplit::FullChord;
    int density = 65;             // 0..100
    int gate_pct = 70;            // 15..100
    int ghost_vel_pct = 42;       // 20..70
    int accent_boost = 22;        // 0..40
    RhythmStrumMode strum_mode = RhythmStrumMode::Off;
    Tick strum_ticks = 0;         // 0..120
    int swing_pct = 50;           // 50..75
    uint32_t random_seed = 12345;
    std::array<uint8_t, 16> custom_steps{};  // RhythmStepMode 0..4
};

class RhythmCompProcessor final : public IMidiProcessor {
public:
    explicit RhythmCompProcessor(RhythmCompParams params = {});

    std::string name() const override { return "RhythmComp"; }
    std::unique_ptr<IMidiProcessor> clone() const override;
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    uint64_t computeParamsHash() const noexcept override;
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

    void setParams(const RhythmCompParams& params) noexcept;
    const RhythmCompParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

    static std::array<RhythmStepMode, 16> previewBarPattern(const RhythmCompParams& params,
                                                            int64_t bar_idx = 0) noexcept;

private:
    struct HeldNote {
        uint8_t channel = 0;
        uint8_t pitch = 60;
        uint8_t velocity = 100;
    };

    struct PendingNoteOn {
        Tick due_tick = 0;
        Tick off_tick = 0;
        uint8_t channel = 0;
        uint8_t pitch = 60;
        uint8_t velocity = 100;
    };

    struct PendingOff {
        Tick due_tick = 0;
        uint8_t channel = 0;
        uint8_t pitch = 60;
    };

    struct ActiveVoice {
        uint8_t channel = 0;
        uint8_t pitch = 60;
    };

    int stepsPerBar() const noexcept;
    Tick stepTicks() const noexcept;
    Tick swingOffsetForStep(int step_idx) const noexcept;
    void flushDueOffs(Tick before_tick, std::vector<TimedMidiMessage>& out);
    void flushAllVoices(Tick tick, std::vector<TimedMidiMessage>& out);

    RhythmCompParams params_;
    std::vector<HeldNote> held_notes_;
    std::vector<HeldNote> last_held_snapshot_;
    Tick last_release_tick_ = -1;
    std::vector<PendingNoteOn> pending_ons_;
    std::vector<PendingOff> pending_offs_;
    std::vector<ActiveVoice> active_voices_;
    int64_t last_triggered_abs_step_ = -1;
};

// ---------------------------------------------------------------------------
// Groove & Humanizer (Causal Option 1: forward swing, pocket lay-back,
// beat accent curve, chord-preserving micro-timing & velocity humanization)
// ---------------------------------------------------------------------------
enum class GrooveSwingGrid : uint8_t {
    Sixteenth16 = 0,
    Eighth8
};

enum class GrooveAccentPreset : uint8_t {
    Off = 0,
    Downbeat13,
    Backbeat24,
    OffbeatSync,
    JazzRide
};

struct GrooveHumanizerParams {
    GrooveSwingGrid swing_grid = GrooveSwingGrid::Sixteenth16;
    int swing_pct = 54;            // 50..75
    int pocket_ticks = 0;          // 0..40 (forward lay-back only)
    GrooveAccentPreset accent_preset = GrooveAccentPreset::Off;
    int accent_depth = 50;         // 0..100
    int humanize_ticks = 6;        // 0..30 (forward jitter [0, humanize_ticks])
    int humanize_vel = 6;          // 0..25 ([-humanize_vel, +humanize_vel])
    bool preserve_chords = true;
    uint32_t random_seed = 12345;
};

class GrooveHumanizerProcessor final : public IMidiProcessor {
public:
    explicit GrooveHumanizerProcessor(GrooveHumanizerParams params = {});

    std::string name() const override { return "GrooveHumanizer"; }
    std::unique_ptr<IMidiProcessor> clone() const override;
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    uint64_t computeParamsHash() const noexcept override;
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

    void setParams(const GrooveHumanizerParams& params) noexcept;
    const GrooveHumanizerParams& params() const noexcept { return params_; }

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
    struct PendingEvent {
        Tick due_tick = 0;
        bool is_off = false;
        uint8_t channel = 0;
        uint8_t pitch = 60;
        uint8_t velocity = 100;
    };

    Tick computeDelayTicks(Tick tick, uint8_t pitch) const noexcept;
    uint8_t shapeVelocity(Tick tick, uint8_t pitch, uint8_t in_vel) const noexcept;

    GrooveHumanizerParams params_;
    std::vector<PendingEvent> pending_events_;
    std::array<std::array<Tick, kNumNotes>, kNumChannels> applied_delay_{};
    std::array<std::array<Tick, kNumNotes>, kNumChannels> last_on_due_{};
    std::array<std::array<uint16_t, kNumNotes>, kNumChannels> sounding_count_{};
};

// ---------------------------------------------------------------------------
// MIDI CC Modulator (Sidechain Pump, LFO, Auto-Wah, 16-Step Filter Sequencer)
// ---------------------------------------------------------------------------
enum class ModWaveform : uint8_t {
    SidechainPump = 0,
    Sine,
    Triangle,
    SawUp,
    SawDown,
    Square,
    Step16
};

enum class ModTriggerMode : uint8_t {
    Always = 0,
    WhileNotesHeld
};

struct MidiModulatorParams {
    uint8_t cc_number = 74;  // 0..127 (74 = Brightness / Cutoff)
    ModWaveform waveform = ModWaveform::SidechainPump;
    ModTriggerMode trigger_mode = ModTriggerMode::Always;
    Tick rate_ticks = kPPQ;        // 1/16 (240t) .. 4 Bars (15360t)
    uint8_t min_val = 20;          // 0..127
    uint8_t max_val = 127;         // 0..127
    int curve_shape = 45;          // -100..+100
    int phase_deg = 0;             // 0..359
    Tick resolution_ticks = kPPQ / 8;  // 60t (1/64), 120t (1/32), 240t (1/16)
    int min_delta = 2;             // 1..16
    std::array<uint8_t, 16> step_values{
        110, 95, 70, 50, 120, 85, 60, 45, 115, 90, 75, 55, 125, 100, 80, 60
    };
};

class MidiModulatorProcessor final : public IMidiProcessor {
public:
    explicit MidiModulatorProcessor(MidiModulatorParams params = {});

    std::string name() const override { return "MidiModulator"; }
    std::unique_ptr<IMidiProcessor> clone() const override;
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    uint64_t computeParamsHash() const noexcept override;

    bool isGenerator() const noexcept override {
        return enabled_ && params_.trigger_mode == ModTriggerMode::Always;
    }
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

    void setParams(const MidiModulatorParams& params) noexcept;
    const MidiModulatorParams& params() const noexcept { return params_; }

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out) override;

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out) override;

    void reset(Tick tick, std::vector<TimedMidiMessage>& out) override;

    static uint8_t evaluateValueAtPhase(const MidiModulatorParams& params, double phase01) noexcept;
    static uint8_t evaluateValueAtTick(const MidiModulatorParams& params, Tick tick) noexcept;

private:
    MidiModulatorParams params_;
    int held_note_count_ = 0;
    bool have_last_channel_ = false;
    uint8_t last_channel_ = 0;
    bool have_last_val_ = false;
    uint8_t last_val_ = 0;
    Tick last_emitted_tick_ = -1;
};

// ---------------------------------------------------------------------------
// MIDI Note Echo (Rhythmic MIDI Delay, Pitch Cascade, Probability)
// ---------------------------------------------------------------------------
struct MidiNoteEchoParams {
    Tick delay_ticks = (kPPQ * 3) / 4;  // 720t = 3/16 Dotted 8th (120..3840)
    int repeats = 3;                    // 1..8
    int vel_decay_pct = 68;             // 20..95
    int gate_scale_pct = 85;            // 30..120
    int pitch_step = 0;                 // -12..+12
    bool quantize_to_scale = true;
    bool follow_song_scale = true;
    uint8_t root_key = 0;
    ScaleType scale = ScaleType::Major;
    bool dry_through = true;
    int probability_pct = 100;          // 10..100
    int swing_pct = 50;                 // 50..75
    uint32_t random_seed = 12345;
};

class MidiNoteEchoProcessor final : public IMidiProcessor {
public:
    explicit MidiNoteEchoProcessor(MidiNoteEchoParams params = {});

    std::string name() const override { return "MidiNoteEcho"; }
    std::unique_ptr<IMidiProcessor> clone() const override;
    std::vector<ProcessorParamSpec> modulatableParams() const override;
    bool applyModulatedParam(const std::string& param_id, double value) override;
    bool dependsOnSongScale() const noexcept override { return enabled_ && params_.follow_song_scale; }
    uint64_t computeParamsHash() const noexcept override;
    Tick nextEventTick(Tick after_tick, const ProcessorContext& ctx) const noexcept override;

    void setParams(const MidiNoteEchoParams& params) noexcept;
    const MidiNoteEchoParams& params() const noexcept { return params_; }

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
    struct PendingEvent {
        Tick due_tick = 0;
        bool is_off = false;
        uint8_t channel = 0;
        uint8_t pitch = 60;
        uint8_t velocity = 100;
    };

    struct OpenEchoEntry {
        uint8_t channel = 0;
        uint8_t src_pitch = 60;
        uint8_t repeat_idx = 1;
        Tick on_tick = 0;
        uint8_t rep_pitch = 60;
    };

    MidiNoteEchoParams params_;
    std::vector<PendingEvent> pending_events_;
    std::vector<OpenEchoEntry> open_echoes_;
    std::array<std::array<Tick, kNumNotes>, kNumChannels> in_note_start_{};
    std::array<std::array<uint16_t, kNumNotes>, kNumChannels> sounding_count_{};
};

// ---------------------------------------------------------------------------
// Processor Chain & Offline Block Renderer
// ---------------------------------------------------------------------------
struct RenderedChainEvents {
    std::vector<NoteEvent> notes;
    std::vector<TimedMidiMessage> cc_messages;
};

class ProcessorChain {
public:
    ProcessorChain();
    ProcessorChain(const ProcessorChain& other);
    ProcessorChain& operator=(const ProcessorChain& other);
    ProcessorChain(ProcessorChain&&) noexcept = default;
    ProcessorChain& operator=(ProcessorChain&&) noexcept = default;

    void add(std::unique_ptr<IMidiProcessor> proc);
    bool insert(size_t index, std::unique_ptr<IMidiProcessor> proc);
    bool remove(size_t index);
    bool move(size_t from_index, size_t to_index);
    bool duplicate(size_t index);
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
    bool dependsOnSongScale() const noexcept;
    uint64_t computeStateHash() const noexcept;

    // Flattened Dummy-CC Modulation Matrix helpers (across all stages).
    std::vector<MatrixBindingEntry> collectCcMatrix(bool enabled_only = false) const;
    std::array<bool, 128> boundCcMask(bool enabled_only = true) const noexcept;
    size_t totalCcBindingCount(bool enabled_only = false) const noexcept;
    std::string describeCcBindings(uint8_t cc_num) const;
    std::string describeCcValueEffect(uint8_t cc_num, uint8_t cc_val) const;
    bool applyDummyCcToAllStages(uint8_t cc_num, uint8_t cc_val);

    void processInput(const MidiMessage& msg,
                      Tick tick,
                      const ProcessorContext& ctx,
                      std::vector<TimedMidiMessage>& out);

    void advance(Tick from_tick,
                 Tick to_tick,
                 const ProcessorContext& ctx,
                 std::vector<TimedMidiMessage>& out);

    void reset(Tick tick, std::vector<TimedMidiMessage>& out);

    // Non-destructive offline rendering of input notes (+ optional Dummy CC events) over [0, length_ticks).
    // Does not mutate this chain's live state.
    RenderedChainEvents renderEvents(const std::vector<NoteEvent>& input_notes,
                                     const std::vector<TimedMidiMessage>& input_ccs,
                                     Tick length_ticks,
                                     const ProcessorContext& ctx) const;
    RenderedChainEvents renderEvents(const std::vector<NoteEvent>& input_notes,
                                     Tick length_ticks,
                                     const ProcessorContext& ctx) const;
    std::vector<NoteEvent> renderNotes(const std::vector<NoteEvent>& input_notes,
                                       Tick length_ticks,
                                       const ProcessorContext& ctx) const;

private:
    std::vector<std::unique_ptr<IMidiProcessor>> stages_;
    std::vector<TimedMidiMessage> scratch_a_;
    std::vector<TimedMidiMessage> scratch_b_;
};

const char* chordQualityName(ChordQuality quality) noexcept;
const char* progressionSourceName(ProgressionSource src) noexcept;
const char* progressionPresetName(ProgressionPreset preset) noexcept;
const char* drumSourceName(DrumSource src) noexcept;
const char* drumPresetName(DrumPreset preset) noexcept;
const char* drumTimeFeelName(DrumTimeFeel feel) noexcept;
const char* drumVoiceName(DrumVoice voice) noexcept;
const char* bassSourceName(BassSource src) noexcept;
const char* bassPresetName(BassPreset preset) noexcept;
const char* bassStepRoleName(BassStepRole role) noexcept;
const char* rhythmSourceName(RhythmSource src) noexcept;
const char* rhythmPresetName(RhythmPreset preset) noexcept;
const char* rhythmTimeFeelName(RhythmTimeFeel feel) noexcept;
const char* rhythmVoicingSplitName(RhythmVoicingSplit split) noexcept;
const char* rhythmStrumModeName(RhythmStrumMode mode) noexcept;
const char* grooveSwingGridName(GrooveSwingGrid grid) noexcept;
const char* grooveAccentPresetName(GrooveAccentPreset preset) noexcept;
const char* modWaveformName(ModWaveform wf) noexcept;
const char* modTriggerModeName(ModTriggerMode mode) noexcept;
const char* voicingStyleName(VoicingStyle style) noexcept;
const char* voiceLeadingModeName(VoiceLeadingMode mode) noexcept;
const char* variationModeName(VariationMode mode) noexcept;
const char* chordOptPresetName(ChordOptPreset preset) noexcept;
const char* chordOptVoicingPoolName(ChordOptVoicingPool pool) noexcept;
const char* chordOptBassStrategyName(ChordOptBassStrategy strategy) noexcept;
const char* chordOptTopContourName(ChordOptTopContour contour) noexcept;
const char* arpModeName(ArpMode mode) noexcept;
std::string summarizeProcessor(const IMidiProcessor& proc);

}  // namespace midiseq
