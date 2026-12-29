#include "midiseq/MidiProcessor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <iomanip>
#include <set>
#include <sstream>

namespace midiseq {

namespace {

uint8_t clampPitch(int p) noexcept {
    return static_cast<uint8_t>(std::clamp(p, 0, 127));
}

bool isNoteOffMsg(const MidiMessage& msg) noexcept {
    return msg.type == MidiEventType::NoteOff ||
           (msg.type == MidiEventType::NoteOn && msg.data2 == 0);
}

bool isNoteOnMsg(const MidiMessage& msg) noexcept {
    return msg.type == MidiEventType::NoteOn && msg.data2 > 0;
}

std::vector<int> fixedChordIntervals(ChordQuality quality) {
    switch (quality) {
        case ChordQuality::Major:  return {0, 4, 7};
        case ChordQuality::Minor:  return {0, 3, 7};
        case ChordQuality::Maj7:   return {0, 4, 7, 11};
        case ChordQuality::Min7:   return {0, 3, 7, 10};
        case ChordQuality::Dom7:   return {0, 4, 7, 10};
        case ChordQuality::Sus2:   return {0, 2, 7};
        case ChordQuality::Sus4:   return {0, 5, 7};
        case ChordQuality::Dim:    return {0, 3, 6};
        case ChordQuality::Aug:    return {0, 4, 8};
        case ChordQuality::Power5: return {0, 7};
        case ChordQuality::Maj9:       return {0, 4, 7, 11, 14};
        case ChordQuality::Min9:       return {0, 3, 7, 10, 14};
        case ChordQuality::Dom9:       return {0, 4, 7, 10, 14};
        case ChordQuality::Dom13:      return {0, 4, 10, 14, 21};
        case ChordQuality::Min11:      return {0, 3, 10, 14, 17};
        case ChordQuality::SixNine:    return {0, 4, 7, 9, 14};
        case ChordQuality::NineSus4:   return {0, 5, 7, 10, 14};
        case ChordQuality::HalfDim7:   return {0, 3, 6, 10};
        case ChordQuality::Dim7:       return {0, 3, 6, 9};
        case ChordQuality::Dom7b9:     return {0, 4, 7, 10, 13};
        case ChordQuality::Dom7Sharp9: return {0, 4, 7, 10, 15};
        case ChordQuality::DiatonicTriad:
        case ChordQuality::Diatonic7th:
        case ChordQuality::Diatonic9th:
        case ChordQuality::DiatonicAdd9:
            return {0, 4, 7};
    }
    return {0, 4, 7};
}

}  // namespace

uint16_t scaleBitmask(ScaleType scale) noexcept {
    switch (scale) {
        case ScaleType::Chromatic:       return 0b111111111111;
        case ScaleType::Major:           return 0b101010110101;  // 0,2,4,5,7,9,11
        case ScaleType::NaturalMinor:    return 0b010110101101;  // 0,2,3,5,7,8,10
        case ScaleType::HarmonicMinor:   return 0b100110101101;  // 0,2,3,5,7,8,11
        case ScaleType::Dorian:          return 0b011010101101;  // 0,2,3,5,7,9,10
        case ScaleType::Mixolydian:      return 0b011010110101;  // 0,2,4,5,7,9,10
        case ScaleType::PentatonicMajor: return 0b001010010101;  // 0,2,4,7,9
        case ScaleType::PentatonicMinor: return 0b010010101001;  // 0,3,5,7,10
        case ScaleType::Blues:           return 0b010011101001;  // 0,3,5,6,7,10
    }
    return 0b111111111111;
}

const char* scaleName(ScaleType scale) noexcept {
    switch (scale) {
        case ScaleType::Chromatic:       return "Chromatic";
        case ScaleType::Major:           return "Major";
        case ScaleType::NaturalMinor:    return "Natural Minor";
        case ScaleType::HarmonicMinor:   return "Harmonic Minor";
        case ScaleType::Dorian:          return "Dorian";
        case ScaleType::Mixolydian:      return "Mixolydian";
        case ScaleType::PentatonicMajor: return "Pentatonic Major";
        case ScaleType::PentatonicMinor: return "Pentatonic Minor";
        case ScaleType::Blues:           return "Blues";
    }
    return "Chromatic";
}

uint8_t quantizePitchToScale(uint8_t pitch, uint8_t root_key, ScaleType scale) noexcept {
    if (scale == ScaleType::Chromatic) {
        return static_cast<uint8_t>(pitch & 0x7F);
    }
    const uint16_t mask = scaleBitmask(scale);
    const int root = root_key % 12;
    const int p = static_cast<int>(pitch & 0x7F);
    const int degree = ((p - root) % 12 + 12) % 12;
    if ((mask & (1u << degree)) != 0) {
        return static_cast<uint8_t>(p);
    }
    // Search nearest in-scale pitch (prefer downward on exact tie for stable voicing).
    for (int dist = 1; dist <= 6; ++dist) {
        const int down = p - dist;
        if (down >= 0) {
            const int dd = ((down - root) % 12 + 12) % 12;
            if ((mask & (1u << dd)) != 0) {
                return static_cast<uint8_t>(down);
            }
        }
        const int up = p + dist;
        if (up <= 127) {
            const int du = ((up - root) % 12 + 12) % 12;
            if ((mask & (1u << du)) != 0) {
                return static_cast<uint8_t>(up);
            }
        }
    }
    return static_cast<uint8_t>(p);
}

std::vector<uint8_t> buildScalePitches(uint8_t root_key, ScaleType scale) {
    std::vector<uint8_t> result;
    const uint16_t mask = scaleBitmask(scale);
    const int root = root_key % 12;
    result.reserve(80);
    for (int p = 0; p < kNumNotes; ++p) {
        const int deg = ((p - root) % 12 + 12) % 12;
        if ((mask & (1u << deg)) != 0) {
            result.push_back(static_cast<uint8_t>(p));
        }
    }
    return result;
}

// ===========================================================================
// Flattened Dummy-CC Parameter Modulation Helpers
// ===========================================================================
CcParamBinding defaultBindingForSpec(const ProcessorParamSpec& spec, uint8_t cc_number) {
    CcParamBinding b;
    b.cc_number = static_cast<uint8_t>(cc_number & 0x7F);
    b.param_id = spec.id;
    b.invert = false;
    b.enabled = true;
    switch (spec.kind) {
        case ParamControlKind::Combo:
            b.mode = CcMapMode::Direct;
            b.out_min = 0.0;
            b.out_max = spec.combo_items.empty() ? 0.0 : static_cast<double>(spec.combo_items.size() - 1);
            break;
        case ParamControlKind::Numeric:
            b.mode = CcMapMode::Linear;
            b.out_min = spec.min_val;
            b.out_max = spec.max_val;
            break;
        case ParamControlKind::CheckBox:
            b.mode = CcMapMode::Direct;
            b.out_min = 0.0;
            b.out_max = 1.0;
            break;
    }
    return b;
}

double evaluateCcBindingValue(const ProcessorParamSpec& spec,
                              const CcParamBinding& binding,
                              uint8_t cc_value) noexcept {
    const int cv = std::clamp<int>(cc_value, 0, 127);
    switch (spec.kind) {
        case ParamControlKind::Combo: {
            const int n = static_cast<int>(spec.combo_items.size());
            if (n <= 1) {
                return 0.0;
            }
            if (binding.mode == CcMapMode::Stepped) {
                return static_cast<double>(std::clamp<int>((cv * n) / 128, 0, n - 1));
            }
            return static_cast<double>(std::clamp<int>(cv, 0, n - 1));
        }
        case ParamControlKind::Numeric: {
            double val = 0.0;
            if (binding.mode == CcMapMode::Direct) {
                val = static_cast<double>(cv);
            } else {
                const double t = static_cast<double>(cv) / 127.0;
                val = binding.out_min + t * (binding.out_max - binding.out_min);
            }
            if (spec.is_integer) {
                val = std::round(val);
            }
            return std::clamp(val, spec.min_val, spec.max_val);
        }
        case ParamControlKind::CheckBox: {
            bool on = (cv >= 64);
            if (binding.invert) {
                on = !on;
            }
            return on ? 1.0 : 0.0;
        }
    }
    return 0.0;
}

uint8_t inverseCcBindingValue(const ProcessorParamSpec& spec,
                              const CcParamBinding& binding,
                              double target_param_value) noexcept {
    switch (spec.kind) {
        case ParamControlKind::Combo: {
            const int n = static_cast<int>(spec.combo_items.size());
            if (n <= 1) {
                return 0;
            }
            const int idx = std::clamp<int>(static_cast<int>(std::llround(target_param_value)), 0, n - 1);
            if (binding.mode == CcMapMode::Stepped) {
                const int lo = (idx * 128 + n - 1) / n;
                const int hi = ((idx + 1) * 128 - 1) / n;
                return static_cast<uint8_t>(std::clamp((lo + hi) / 2, 0, 127));
            }
            return static_cast<uint8_t>(std::clamp(idx, 0, 127));
        }
        case ParamControlKind::Numeric: {
            if (binding.mode == CcMapMode::Direct) {
                return static_cast<uint8_t>(
                    std::clamp<int>(static_cast<int>(std::llround(target_param_value)), 0, 127));
            }
            const double span = binding.out_max - binding.out_min;
            if (std::fabs(span) < 1e-9) {
                return 0;
            }
            const double t = std::clamp((target_param_value - binding.out_min) / span, 0.0, 1.0);
            return static_cast<uint8_t>(
                std::clamp<int>(static_cast<int>(std::llround(t * 127.0)), 0, 127));
        }
        case ParamControlKind::CheckBox: {
            bool on = (target_param_value >= 0.5);
            if (binding.invert) {
                on = !on;
            }
            return on ? 127 : 0;
        }
    }
    return 0;
}

std::string formatEvaluatedParamValue(const ProcessorParamSpec& spec, double value) {
    switch (spec.kind) {
        case ParamControlKind::Combo: {
            if (spec.combo_items.empty()) {
                return std::to_string(static_cast<int>(std::llround(value)));
            }
            const int idx = std::clamp<int>(static_cast<int>(std::llround(value)),
                                            0, static_cast<int>(spec.combo_items.size()) - 1);
            return spec.combo_items[static_cast<size_t>(idx)];
        }
        case ParamControlKind::Numeric: {
            if (spec.is_integer) {
                return std::to_string(static_cast<int64_t>(std::llround(value)));
            }
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(2) << value;
            return oss.str();
        }
        case ParamControlKind::CheckBox:
            return (value >= 0.5) ? "ON" : "OFF";
    }
    return {};
}

std::string formatCcBindingRule(const ProcessorParamSpec& spec, const CcParamBinding& binding) {
    switch (spec.kind) {
        case ParamControlKind::Combo: {
            const int n = static_cast<int>(spec.combo_items.size());
            std::string s = (binding.mode == CcMapMode::Stepped)
                                ? ("Stepped 0-127 -> " + std::to_string(n) + " items")
                                : ("Direct 0-" + std::to_string(std::max(0, n - 1)));
            if (n > 0) {
                s += " (0=" + spec.combo_items[0];
                if (n > 1) s += ", " + std::to_string(n - 1) + "=" + spec.combo_items[static_cast<size_t>(n - 1)];
                s += ")";
            }
            return s;
        }
        case ParamControlKind::Numeric: {
            if (binding.mode == CcMapMode::Direct) {
                return "Direct [" + formatEvaluatedParamValue(spec, spec.min_val) + ".." +
                       formatEvaluatedParamValue(spec, spec.max_val) + "]";
            }
            return "Linear 0-127 -> " + formatEvaluatedParamValue(spec, binding.out_min) + ".." +
                   formatEvaluatedParamValue(spec, binding.out_max);
        }
        case ParamControlKind::CheckBox:
            return binding.invert ? "Invert (>=64 OFF / <64 ON)" : "Switch (>=64 ON / <64 OFF)";
    }
    return {};
}

const CcParamBinding* IMidiProcessor::findCcBinding(const std::string& param_id) const noexcept {
    for (const auto& b : cc_bindings_) {
        if (b.param_id == param_id) {
            return &b;
        }
    }
    return nullptr;
}

void IMidiProcessor::setCcBinding(const CcParamBinding& binding) {
    CcParamBinding clean = binding;
    clean.cc_number = static_cast<uint8_t>(clean.cc_number & 0x7F);
    for (auto& existing : cc_bindings_) {
        if (existing.param_id == clean.param_id) {
            existing = std::move(clean);
            return;
        }
    }
    cc_bindings_.push_back(std::move(clean));
}

bool IMidiProcessor::removeCcBinding(const std::string& param_id) {
    const size_t before = cc_bindings_.size();
    cc_bindings_.erase(
        std::remove_if(cc_bindings_.begin(), cc_bindings_.end(),
                       [&param_id](const CcParamBinding& b) { return b.param_id == param_id; }),
        cc_bindings_.end());
    return cc_bindings_.size() != before;
}

// ===========================================================================
// ScaleQuantizerProcessor
// ===========================================================================
ScaleQuantizerProcessor::ScaleQuantizerProcessor(ScaleQuantizerParams params) : params_(params) {
    for (auto& row : mapped_pitch_) {
        row.fill(-1);
    }
    for (auto& row : out_refcount_) {
        row.fill(0);
    }
}

std::unique_ptr<IMidiProcessor> ScaleQuantizerProcessor::clone() const {
    auto copy = std::make_unique<ScaleQuantizerProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

void ScaleQuantizerProcessor::processInput(const MidiMessage& msg,
                                           Tick tick,
                                           const ProcessorContext& ctx,
                                           std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }

    const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
    const uint8_t in_pitch = static_cast<uint8_t>(msg.data1 & 0x7F);

    if (isNoteOnMsg(msg)) {
        // Release stale mapping if same input key re-triggers without NoteOff.
        const int8_t prev = mapped_pitch_[ch][in_pitch];
        if (prev >= 0) {
            auto& rc = out_refcount_[ch][static_cast<uint8_t>(prev)];
            if (rc > 0 && --rc == 0) {
                out.push_back({tick, MidiMessage::noteOff(ch, static_cast<uint8_t>(prev), 0)});
            }
            mapped_pitch_[ch][in_pitch] = -1;
        }
        const uint8_t root = params_.follow_song_scale ? ctx.root_key : params_.root_key;
        const ScaleType sc = params_.follow_song_scale ? ctx.scale : params_.scale;
        const uint8_t q = quantizePitchToScale(in_pitch, root, sc);
        mapped_pitch_[ch][in_pitch] = static_cast<int8_t>(q);
        ++out_refcount_[ch][q];
        out.push_back({tick, MidiMessage::noteOn(ch, q, msg.data2)});
    } else if (isNoteOffMsg(msg)) {
        const int8_t mapped = mapped_pitch_[ch][in_pitch];
        mapped_pitch_[ch][in_pitch] = -1;
        if (mapped >= 0) {
            auto& rc = out_refcount_[ch][static_cast<uint8_t>(mapped)];
            if (rc > 0 && --rc == 0) {
                out.push_back({tick, MidiMessage::noteOff(ch, static_cast<uint8_t>(mapped), msg.data2)});
            }
        }
    } else {
        out.push_back({tick, msg});
    }
}

void ScaleQuantizerProcessor::advance(Tick, Tick, const ProcessorContext&, std::vector<TimedMidiMessage>&) {}

void ScaleQuantizerProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        for (uint8_t p = 0; p < kNumNotes; ++p) {
            mapped_pitch_[ch][p] = -1;
            if (out_refcount_[ch][p] > 0) {
                out.push_back({tick, MidiMessage::noteOff(ch, p, 0)});
                out_refcount_[ch][p] = 0;
            }
        }
    }
}

// ===========================================================================
// ChordGeneratorProcessor
// ===========================================================================
ChordGeneratorProcessor::ChordGeneratorProcessor(ChordParams params) {
    setParams(params);
    active_tones_.reserve(64);
    pending_tones_.reserve(64);
}

void ChordGeneratorProcessor::setParams(const ChordParams& params) noexcept {
    params_ = params;
    params_.root_key = static_cast<uint8_t>(params_.root_key % 12);
    params_.inversion = std::clamp(params_.inversion, -4, 4);
    params_.octave_shift = std::clamp(params_.octave_shift, -4, 4);
    params_.strum_ticks = std::clamp<Tick>(params_.strum_ticks, 0, kPPQ);
}

Tick ChordGeneratorProcessor::nextEventTick(Tick after_tick, const ProcessorContext&) const noexcept {
    if (!enabled_ || pending_tones_.empty()) {
        return -1;
    }
    Tick earliest = -1;
    for (const auto& pt : pending_tones_) {
        if (pt.due_tick > after_tick && (earliest < 0 || pt.due_tick < earliest)) {
            earliest = pt.due_tick;
        }
    }
    return earliest;
}

std::unique_ptr<IMidiProcessor> ChordGeneratorProcessor::clone() const {
    auto copy = std::make_unique<ChordGeneratorProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

namespace {
std::vector<std::string> keyNamesVec() {
    return {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
}
std::vector<std::string> scaleNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(ScaleType::Blues); ++i) {
        v.emplace_back(scaleName(static_cast<ScaleType>(i)));
    }
    return v;
}
std::vector<std::string> chordQualityNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(ChordQuality::Dom7Sharp9); ++i) {
        v.emplace_back(chordQualityName(static_cast<ChordQuality>(i)));
    }
    return v;
}
std::vector<std::string> voicingStyleNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(VoicingStyle::Quartal); ++i) {
        v.emplace_back(voicingStyleName(static_cast<VoicingStyle>(i)));
    }
    return v;
}
std::vector<std::string> arpModeNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(ArpMode::ChordPulse); ++i) {
        v.emplace_back(arpModeName(static_cast<ArpMode>(i)));
    }
    return v;
}
constexpr Tick kArpRateTicksTable[6] = {
    kPPQ, kPPQ / 2, kPPQ / 3, kPPQ / 4, kPPQ / 6, kPPQ / 8
};
std::vector<std::string> grooveAccentNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(GrooveAccentPreset::JazzRide); ++i) {
        v.emplace_back(grooveAccentPresetName(static_cast<GrooveAccentPreset>(i)));
    }
    return v;
}
std::vector<std::string> progressionPresetNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(ProgressionPreset::ElectronicaHypnotic); ++i) {
        v.emplace_back(progressionPresetName(static_cast<ProgressionPreset>(i)));
    }
    return v;
}
std::vector<std::string> drumPresetNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(DrumPreset::MetalDoubleKick); ++i) {
        v.emplace_back(drumPresetName(static_cast<DrumPreset>(i)));
    }
    return v;
}
std::vector<std::string> drumTimeFeelNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(DrumTimeFeel::Triplet12); ++i) {
        v.emplace_back(drumTimeFeelName(static_cast<DrumTimeFeel>(i)));
    }
    return v;
}
std::vector<std::string> bassPresetNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(BassPreset::ElectronicaAcid303); ++i) {
        v.emplace_back(bassPresetName(static_cast<BassPreset>(i)));
    }
    return v;
}
std::vector<std::string> rhythmPresetNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(RhythmPreset::ElectronicaHouseStab); ++i) {
        v.emplace_back(rhythmPresetName(static_cast<RhythmPreset>(i)));
    }
    return v;
}
std::vector<std::string> rhythmTimeFeelNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(RhythmTimeFeel::Eighth8); ++i) {
        v.emplace_back(rhythmTimeFeelName(static_cast<RhythmTimeFeel>(i)));
    }
    return v;
}
std::vector<std::string> rhythmVoicingSplitNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(RhythmVoicingSplit::GhostTopOnly); ++i) {
        v.emplace_back(rhythmVoicingSplitName(static_cast<RhythmVoicingSplit>(i)));
    }
    return v;
}
std::vector<std::string> rhythmStrumModeNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(RhythmStrumMode::Alternate); ++i) {
        v.emplace_back(rhythmStrumModeName(static_cast<RhythmStrumMode>(i)));
    }
    return v;
}
std::vector<std::string> modWaveformNamesVec() {
    std::vector<std::string> v;
    for (int i = 0; i <= static_cast<int>(ModWaveform::Step16); ++i) {
        v.emplace_back(modWaveformName(static_cast<ModWaveform>(i)));
    }
    return v;
}
constexpr Tick kProgRateTicksTable[4] = {kPPQ * 8, kPPQ * 4, kPPQ * 2, kPPQ};
constexpr int kDrumFillEveryTable[4] = {0, 2, 4, 8};
constexpr Tick kModRateTicksTable[7] = {
    kPPQ / 4, kPPQ / 2, kPPQ, kPPQ * 2, kPPQ * 4, kPPQ * 8, kPPQ * 16
};
constexpr Tick kModResTicksTable[3] = {kPPQ / 4, kPPQ / 8, kPPQ / 16};
constexpr Tick kEchoDelayTicksTable[9] = {
    kPPQ / 8, kPPQ / 6, kPPQ / 4, kPPQ / 3, kPPQ / 2,
    (kPPQ * 3) / 4, kPPQ, (kPPQ * 3) / 2, kPPQ * 2
};
std::string shortProcessorName(const std::string& name) {
    if (name == "ChordGenerator") return "ChordGen";
    if (name == "ChordVariation") return "ChordVar";
    if (name == "ChordOptimizer") return "ChordOpt";
    if (name == "Arpeggiator") return "Arp";
    if (name == "GrooveHumanizer") return "Groove";
    if (name == "ScaleQuantizer") return "ScaleQ";
    if (name == "ChordProgression") return "Prog";
    if (name == "DrumPattern") return "Drum";
    if (name == "BasslineGenerator") return "Bass";
    if (name == "RhythmComp") return "Rhythm";
    if (name == "MidiModulator") return "Mod";
    if (name == "MidiNoteEcho") return "Echo";
    return name;
}
}  // namespace

std::vector<ProcessorParamSpec> ScaleQuantizerProcessor::modulatableParams() const {
    return {
        {"follow_song_scale", "Follow Song Scale", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"root_key", "Root Key", ParamControlKind::Combo, 0, 11, true, keyNamesVec()},
        {"scale", "Scale", ParamControlKind::Combo, 0, 8, true, scaleNamesVec()},
    };
}

bool ScaleQuantizerProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "follow_song_scale") {
        params_.follow_song_scale = (value >= 0.5);
        return true;
    }
    if (param_id == "root_key") {
        params_.root_key = static_cast<uint8_t>(std::clamp(iv, 0, 11));
        return true;
    }
    if (param_id == "scale") {
        params_.scale = static_cast<ScaleType>(std::clamp(iv, 0, static_cast<int>(ScaleType::Blues)));
        return true;
    }
    return false;
}

std::vector<ProcessorParamSpec> ChordGeneratorProcessor::modulatableParams() const {
    return {
        {"quality", "Chord Quality", ParamControlKind::Combo, 0, 24, true, chordQualityNamesVec()},
        {"follow_song_scale", "Follow Song Scale", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"root_key", "Root Key", ParamControlKind::Combo, 0, 11, true, keyNamesVec()},
        {"scale", "Scale", ParamControlKind::Combo, 0, 8, true, scaleNamesVec()},
        {"inversion", "Inversion", ParamControlKind::Numeric, -2, 3, true, {}},
        {"drop2", "Drop-2 Voicing", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"octave_shift", "Octave Shift", ParamControlKind::Numeric, -3, 3, true, {}},
        {"strum_ticks", "Strum (ticks)", ParamControlKind::Numeric, 0, 240, true, {}},
        {"strum_down", "Strum Down", ParamControlKind::CheckBox, 0, 1, true, {}},
    };
}

bool ChordGeneratorProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "quality") {
        params_.quality = static_cast<ChordQuality>(std::clamp(iv, 0, static_cast<int>(ChordQuality::Dom7Sharp9)));
        return true;
    }
    if (param_id == "follow_song_scale") {
        params_.follow_song_scale = (value >= 0.5);
        return true;
    }
    if (param_id == "root_key") {
        params_.root_key = static_cast<uint8_t>(std::clamp(iv, 0, 11));
        return true;
    }
    if (param_id == "scale") {
        params_.scale = static_cast<ScaleType>(std::clamp(iv, 0, static_cast<int>(ScaleType::Blues)));
        return true;
    }
    if (param_id == "inversion") {
        params_.inversion = std::clamp(iv, -2, 3);
        return true;
    }
    if (param_id == "drop2") {
        params_.drop2 = (value >= 0.5);
        return true;
    }
    if (param_id == "octave_shift") {
        params_.octave_shift = std::clamp(iv, -3, 3);
        return true;
    }
    if (param_id == "strum_ticks") {
        params_.strum_ticks = std::clamp<Tick>(iv, 0, 240);
        return true;
    }
    if (param_id == "strum_down") {
        params_.strum_down = (value >= 0.5);
        return true;
    }
    return false;
}

std::vector<uint8_t> ChordGeneratorProcessor::buildChordPitches(uint8_t root_pitch,
                                                                const ProcessorContext& ctx) const {
    std::vector<int> pitches;
    const int base_root = static_cast<int>(root_pitch) + params_.octave_shift * 12;

    if (params_.quality == ChordQuality::DiatonicTriad ||
        params_.quality == ChordQuality::Diatonic7th ||
        params_.quality == ChordQuality::Diatonic9th ||
        params_.quality == ChordQuality::DiatonicAdd9) {
        const uint8_t key = params_.follow_song_scale ? ctx.root_key : params_.root_key;
        const ScaleType sc = params_.follow_song_scale ? ctx.scale : params_.scale;
        const auto scale_notes = buildScalePitches(key, sc);
        if (scale_notes.empty()) {
            pitches.push_back(base_root);
        } else {
            const uint8_t q_root = quantizePitchToScale(clampPitch(base_root), key, sc);
            auto it = std::lower_bound(scale_notes.begin(), scale_notes.end(), q_root);
            if (it == scale_notes.end()) {
                it = scale_notes.end() - 1;
            }
            const size_t root_idx = static_cast<size_t>(it - scale_notes.begin());
            if (params_.quality == ChordQuality::DiatonicAdd9) {
                static constexpr int kAdd9Offsets[4] = {0, 2, 4, 8};
                for (int off : kAdd9Offsets) {
                    const size_t idx = root_idx + static_cast<size_t>(off);
                    if (idx < scale_notes.size()) {
                        pitches.push_back(scale_notes[idx]);
                    }
                }
            } else {
                const int tone_count = (params_.quality == ChordQuality::Diatonic9th)
                                           ? 5
                                           : ((params_.quality == ChordQuality::Diatonic7th) ? 4 : 3);
                for (int i = 0; i < tone_count; ++i) {
                    const size_t idx = root_idx + static_cast<size_t>(i * 2);
                    if (idx < scale_notes.size()) {
                        pitches.push_back(scale_notes[idx]);
                    }
                }
            }
        }
    } else {
        const auto intervals = fixedChordIntervals(params_.quality);
        pitches.reserve(intervals.size());
        for (int iv : intervals) {
            pitches.push_back(base_root + iv);
        }
    }

    if (pitches.empty()) {
        return {clampPitch(base_root)};
    }

    // Apply inversions
    const int n = static_cast<int>(pitches.size());
    if (params_.inversion > 0 && n > 1) {
        const int inv = params_.inversion % n;
        for (int i = 0; i < inv; ++i) {
            pitches[static_cast<size_t>(i)] += 12;
        }
        std::sort(pitches.begin(), pitches.end());
    } else if (params_.inversion < 0 && n > 1) {
        const int inv = (-params_.inversion) % n;
        for (int i = 0; i < inv; ++i) {
            pitches[static_cast<size_t>(n - 1 - i)] -= 12;
        }
        std::sort(pitches.begin(), pitches.end());
    }

    // Apply Drop-2 voicing on >= 4-voice chords
    if (params_.drop2 && pitches.size() >= 4) {
        pitches[pitches.size() - 2] -= 12;
        std::sort(pitches.begin(), pitches.end());
    }

    // Clamp and deduplicate while preserving pitch order
    std::vector<uint8_t> result;
    result.reserve(pitches.size());
    for (int p : pitches) {
        const uint8_t cp = clampPitch(p);
        if (result.empty() || result.back() != cp) {
            result.push_back(cp);
        }
    }

    if (params_.strum_down) {
        std::reverse(result.begin(), result.end());
    }

    return result;
}

void ChordGeneratorProcessor::processInput(const MidiMessage& msg,
                                           Tick tick,
                                           const ProcessorContext& ctx,
                                           std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }

    const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
    const uint8_t in_pitch = static_cast<uint8_t>(msg.data1 & 0x7F);

    if (isNoteOnMsg(msg)) {
        // Release any stale tones for the same trigger before re-triggering (respecting shared pitches).
        for (auto it = active_tones_.begin(); it != active_tones_.end();) {
            if (it->trigger_ch == ch && it->trigger_pitch == in_pitch) {
                const uint8_t op = it->out_pitch;
                it = active_tones_.erase(it);
                bool still_held = false;
                for (const auto& other : active_tones_) {
                    if (other.trigger_ch == ch && other.out_pitch == op) {
                        still_held = true;
                        break;
                    }
                }
                if (!still_held) {
                    out.push_back({tick, MidiMessage::noteOff(ch, op, 0)});
                }
            } else {
                ++it;
            }
        }
        pending_tones_.erase(
            std::remove_if(pending_tones_.begin(), pending_tones_.end(),
                           [&](const PendingTone& pt) {
                               return pt.trigger_ch == ch && pt.trigger_pitch == in_pitch;
                           }),
            pending_tones_.end());

        const auto tones = buildChordPitches(in_pitch, ctx);
        for (size_t i = 0; i < tones.size(); ++i) {
            const uint8_t p = tones[i];
            if (params_.strum_ticks <= 0 || i == 0) {
                out.push_back({tick, MidiMessage::noteOn(ch, p, msg.data2)});
                active_tones_.push_back({ch, in_pitch, p});
            } else {
                pending_tones_.push_back({tick + static_cast<Tick>(i) * params_.strum_ticks,
                                          ch, in_pitch, p, msg.data2});
            }
        }
    } else if (isNoteOffMsg(msg)) {
        // Cancel unfired strum notes
        pending_tones_.erase(
            std::remove_if(pending_tones_.begin(), pending_tones_.end(),
                           [&](const PendingTone& pt) {
                               return pt.trigger_ch == ch && pt.trigger_pitch == in_pitch;
                           }),
            pending_tones_.end());
        // Release sounding chord tones belonging to this trigger unless another trigger holds the pitch.
        for (auto it = active_tones_.begin(); it != active_tones_.end();) {
            if (it->trigger_ch == ch && it->trigger_pitch == in_pitch) {
                const uint8_t op = it->out_pitch;
                it = active_tones_.erase(it);
                bool still_held = false;
                for (const auto& other : active_tones_) {
                    if (other.trigger_ch == ch && other.out_pitch == op) {
                        still_held = true;
                        break;
                    }
                }
                if (!still_held) {
                    out.push_back({tick, MidiMessage::noteOff(ch, op, msg.data2)});
                }
            } else {
                ++it;
            }
        }
    } else {
        out.push_back({tick, msg});
    }
}

void ChordGeneratorProcessor::advance(Tick from_tick,
                                      Tick to_tick,
                                      const ProcessorContext&,
                                      std::vector<TimedMidiMessage>& out) {
    if (!enabled_ || to_tick <= from_tick || pending_tones_.empty()) {
        return;
    }

    // Fire due strum notes in chronological order.
    std::stable_sort(pending_tones_.begin(), pending_tones_.end(),
                     [](const PendingTone& a, const PendingTone& b) { return a.due_tick < b.due_tick; });

    size_t keep_idx = 0;
    for (size_t i = 0; i < pending_tones_.size(); ++i) {
        const auto& pt = pending_tones_[i];
        if (pt.due_tick < to_tick) {
            const Tick emit_tick = std::max(from_tick, pt.due_tick);
            out.push_back({emit_tick, MidiMessage::noteOn(pt.trigger_ch, pt.out_pitch, pt.velocity)});
            active_tones_.push_back({pt.trigger_ch, pt.trigger_pitch, pt.out_pitch});
        } else {
            pending_tones_[keep_idx++] = pt;
        }
    }
    pending_tones_.resize(keep_idx);
}

void ChordGeneratorProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    pending_tones_.clear();
    for (const auto& t : active_tones_) {
        out.push_back({tick, MidiMessage::noteOff(t.trigger_ch, t.out_pitch, 0)});
    }
    active_tones_.clear();
}

// ===========================================================================
// ChordProgressionProcessor
// ===========================================================================
namespace {

const char* presetDegreesString(ProgressionPreset preset) noexcept {
    switch (preset) {
        case ProgressionPreset::PopAxis:         return "1 5 6 4";
        case ProgressionPreset::PopSensitive:    return "6 4 1 5";
        case ProgressionPreset::FiftiesDooWop:   return "1 6 4 5";
        case ProgressionPreset::RoyalRoad:       return "4 5 3 6";
        case ProgressionPreset::Canon:           return "1 5 6 3 4 1 4 5";
        case ProgressionPreset::Jazz2516:        return "2 5 1 6";
        case ProgressionPreset::Jazz1625:        return "1 6 2 5";
        case ProgressionPreset::Jazz3625:        return "3 6 2 5";
        case ProgressionPreset::RockMixolydian:  return "1 b7 4 1";
        case ProgressionPreset::AndalusianMinor: return "1 b7 b6 5";
        case ProgressionPreset::EpicMinor:         return "1 b6 b3 b7";
        case ProgressionPreset::Blues12Bar:        return "1 1 1 1 4 4 1 1 5 4 1 5";
        case ProgressionPreset::CityPopTwoOfUs:    return "4 3 6 5 4 3 6 6";
        case ProgressionPreset::CityPopRoyal8:     return "4 5 3 6 2 5 1 1";
        case ProgressionPreset::JazzMinor251:      return "2 5 1 1";
        case ProgressionPreset::JazzBackdoor:      return "4 b7 1 1";
        case ProgressionPreset::JazzColtraneCycle: return "1 b3 b6 b2 5 1";
        case ProgressionPreset::FunkDorianVamp:    return "1 4";
        case ProgressionPreset::FunkSyncVamp:      return "1 1 4 b7";
        case ProgressionPreset::ElectronicaHypnotic: return "1 b7 b6 b7";
    }
    return "1 5 6 4";
}

std::array<int, 7> scaleDegreeIntervals(ScaleType scale) noexcept {
    switch (scale) {
        case ScaleType::NaturalMinor:  return {0, 2, 3, 5, 7, 8, 10};
        case ScaleType::HarmonicMinor: return {0, 2, 3, 5, 7, 8, 11};
        case ScaleType::Dorian:        return {0, 2, 3, 5, 7, 9, 10};
        case ScaleType::Mixolydian:    return {0, 2, 4, 5, 7, 9, 10};
        case ScaleType::Major:
        case ScaleType::Chromatic:
        case ScaleType::PentatonicMajor:
        case ScaleType::PentatonicMinor:
        case ScaleType::Blues:
        default:
            return {0, 2, 4, 5, 7, 9, 11};
    }
}

std::string formatPitchName(uint8_t pitch) {
    static constexpr const char* kKeys[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    return std::string(kKeys[pitch % 12]) + std::to_string((static_cast<int>(pitch) / 12) - 1);
}

int parseRomanDegree(const std::string& upper) noexcept {
    if (upper == "VII") return 7;
    if (upper == "VI")  return 6;
    if (upper == "IV")  return 4;
    if (upper == "V")   return 5;
    if (upper == "III") return 3;
    if (upper == "II")  return 2;
    if (upper == "I")   return 1;
    return 0;
}

std::vector<ChordProgressionProcessor::ResolvedStep> parseDegreeTokens(
    const std::string& text,
    uint8_t root_key,
    ScaleType scale,
    int base_octave) {
    static constexpr std::array<int, 7> kMajorIvs = {0, 2, 4, 5, 7, 9, 11};
    const auto diatonic = scaleDegreeIntervals(scale);
    const int base_root = std::clamp(base_octave + 1, 1, 8) * 12 + (root_key % 12);

    std::vector<ChordProgressionProcessor::ResolvedStep> result;
    std::string tok;
    auto flushToken = [&]() {
        if (tok.empty()) return;
        std::string t = tok;
        tok.clear();

        if (t == "-" || t == "r" || t == "R" || t == "rest" || t == "REST") {
            result.push_back({true, 0, "Rest"});
            return;
        }
        if (t == ".") {
            if (!result.empty()) {
                result.push_back(result.back());
            } else {
                const uint8_t p = clampPitch(base_root);
                result.push_back({false, p, formatPitchName(p)});
            }
            return;
        }

        int accidental = 0;
        size_t pos = 0;
        while (pos < t.size() && (t[pos] == 'b' || t[pos] == '#')) {
            accidental += (t[pos] == '#') ? 1 : -1;
            ++pos;
        }
        // Extract degree body (digits 1..7 or Roman numerals I..VII)
        int degree = 0;
        if (pos < t.size() && t[pos] >= '1' && t[pos] <= '7') {
            degree = t[pos] - '0';
        } else {
            std::string roman;
            while (pos < t.size()) {
                const char c = t[pos];
                const char u = (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
                if (u == 'I' || u == 'V') {
                    roman.push_back(u);
                    ++pos;
                } else {
                    break;
                }
            }
            degree = parseRomanDegree(roman);
        }
        if (degree < 1 || degree > 7) {
            return;
        }

        // Plain degrees follow active scale; accidental degrees shift from Major intervals (Nashville standard).
        const int semitone = (accidental == 0)
                                 ? diatonic[static_cast<size_t>(degree - 1)]
                                 : (kMajorIvs[static_cast<size_t>(degree - 1)] + accidental);
        const uint8_t pitch = clampPitch(base_root + semitone);
        result.push_back({false, pitch, formatPitchName(pitch)});
    };

    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',' || c == '|' || c == ';') {
            flushToken();
        } else {
            tok.push_back(c);
        }
    }
    flushToken();

    if (result.empty()) {
        const uint8_t p = clampPitch(base_root);
        result.push_back({false, p, formatPitchName(p)});
    }
    return result;
}

std::vector<ChordProgressionProcessor::ResolvedStep> generateMarkovProgression(
    const ChordProgressionParams& params,
    uint8_t root_key,
    ScaleType scale) {
    // Degrees stored as 1..7 (or negative sentinel for borrowed: -7 = b7, -6 = b6, -3 = b3).
    const int len = std::clamp(params.markov_length, 2, 16);
    const int tension = std::clamp(params.markov_tension, 0, 100);
    uint32_t state = params.random_seed ? params.random_seed : 12345u;
    auto nextPct = [&]() { return static_cast<int>((state = state * 1664525u + 1013904223u) % 100u); };
    auto pickFrom = [&](const std::vector<int>& opts) {
        state = state * 1664525u + 1013904223u;
        return opts[state % opts.size()];
    };

    std::string seq;
    int cur = 1;  // Always start on Tonic
    for (int i = 0; i < len; ++i) {
        if (i > 0) seq.push_back(' ');
        if (cur < 0) {
            seq.push_back('b');
            seq.push_back(static_cast<char>('0' + (-cur)));
        } else {
            seq.push_back(static_cast<char>('0' + cur));
        }
        if (i == len - 1) break;

        // Functional harmony transition rules: Tonic -> Subdominant -> Dominant -> Tonic
        const int roll = nextPct();
        if (i == len - 2) {
            // Encourage strong cadential close (Dominant or Subdominant)
            cur = (roll < 70) ? 5 : ((roll < 90) ? 4 : 2);
        } else if (cur == 1 || cur == 3 || cur == 6) {
            if (roll < tension / 3) {
                cur = pickFrom({-7, -6, 6});
            } else if (cur == 1) {
                cur = pickFrom({4, 5, 6, 2, 3});
            } else if (cur == 6) {
                cur = pickFrom({4, 2, 5, 1});
            } else {
                cur = pickFrom({6, 4, 2});
            }
        } else if (cur == 2 || cur == 4) {
            if (roll < 15 + tension / 4) {
                cur = pickFrom({2, 4, 6});
            } else {
                cur = pickFrom({5, 1, 7});
            }
        } else if (cur == 5 || cur == 7) {
            if (roll < 15 + tension / 3) {
                cur = 6;  // Deceptive cadence V -> vi
            } else if (roll < 35 + tension / 2) {
                cur = 4;
            } else {
                cur = 1;
            }
        } else {
            // From borrowed chords, resolve back cleanly
            cur = pickFrom({4, 5, 1});
        }
    }

    return parseDegreeTokens(seq, root_key, scale, params.base_octave);
}

Tick computeAutoNoteDuration(Tick step_ticks, double gate) noexcept {
    const Tick safe_step = std::max<Tick>(2, step_ticks);
    const Tick raw = static_cast<Tick>(std::llround(static_cast<double>(safe_step) * std::clamp(gate, 0.25, 1.0)));
    return std::clamp<Tick>(raw, 1, safe_step - 1);
}

}  // namespace

ChordProgressionProcessor::ChordProgressionProcessor(ChordProgressionParams params) {
    for (auto& row : mapped_pitch_) {
        row.fill(-1);
    }
    setParams(params);
}

std::unique_ptr<IMidiProcessor> ChordProgressionProcessor::clone() const {
    auto copy = std::make_unique<ChordProgressionProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

std::vector<ProcessorParamSpec> ChordProgressionProcessor::modulatableParams() const {
    return {
        {"source", "Source", ParamControlKind::Combo, 0, 2, true, {"Preset", "Markov Generator", "Custom Degrees"}},
        {"trigger_mode", "Trigger Mode", ParamControlKind::Combo, 0, 1, true, {"Auto (Block Grid)", "Step on Input"}},
        {"preset", "Preset", ParamControlKind::Combo, 0, 19, true, progressionPresetNamesVec()},
        {"follow_song_scale", "Follow Song Scale", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"root_key", "Root Key", ParamControlKind::Combo, 0, 11, true, keyNamesVec()},
        {"scale", "Scale", ParamControlKind::Combo, 0, 8, true, scaleNamesVec()},
        {"chord_ticks", "Chord Rate", ParamControlKind::Combo, 0, 3, true, {"2 Bars", "1 Bar", "1/2 Bar", "1/4 Bar"}},
        {"gate_pct", "Gate (%)", ParamControlKind::Numeric, 25, 100, true, {}},
        {"velocity", "Velocity", ParamControlKind::Numeric, 1, 127, true, {}},
        {"base_octave", "Base Octave", ParamControlKind::Numeric, 1, 6, true, {}},
        {"markov_length", "Markov Steps", ParamControlKind::Numeric, 2, 16, true, {}},
        {"markov_tension", "Markov Tension (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"random_seed", "Random Seed", ParamControlKind::Numeric, 0, 999999, true, {}},
    };
}

bool ChordProgressionProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    bool changed = true;
    if (param_id == "source") {
        params_.source = static_cast<ProgressionSource>(std::clamp(iv, 0, 2));
    } else if (param_id == "trigger_mode") {
        params_.trigger_mode = static_cast<ProgressionTriggerMode>(std::clamp(iv, 0, 1));
    } else if (param_id == "preset") {
        params_.preset = static_cast<ProgressionPreset>(
            std::clamp(iv, 0, static_cast<int>(ProgressionPreset::ElectronicaHypnotic)));
    } else if (param_id == "follow_song_scale") {
        params_.follow_song_scale = (value >= 0.5);
    } else if (param_id == "root_key") {
        params_.root_key = static_cast<uint8_t>(std::clamp(iv, 0, 11));
    } else if (param_id == "scale") {
        params_.scale = static_cast<ScaleType>(std::clamp(iv, 0, static_cast<int>(ScaleType::Blues)));
    } else if (param_id == "chord_ticks") {
        params_.chord_ticks = kProgRateTicksTable[static_cast<size_t>(std::clamp(iv, 0, 3))];
    } else if (param_id == "gate_pct") {
        params_.gate = std::clamp(static_cast<double>(iv) / 100.0, 0.25, 1.0);
    } else if (param_id == "velocity") {
        params_.velocity = static_cast<uint8_t>(std::clamp(iv, 1, 127));
    } else if (param_id == "base_octave") {
        params_.base_octave = std::clamp(iv, 1, 6);
    } else if (param_id == "markov_length") {
        params_.markov_length = std::clamp(iv, 2, 16);
    } else if (param_id == "markov_tension") {
        params_.markov_tension = std::clamp(iv, 0, 100);
    } else if (param_id == "random_seed") {
        params_.random_seed = static_cast<uint32_t>(std::clamp(iv, 0, 999999));
    } else {
        changed = false;
    }
    if (changed) {
        cache_valid_ = false;
    }
    return changed;
}

void ChordProgressionProcessor::setParams(const ChordProgressionParams& params) {
    params_ = params;
    params_.root_key = static_cast<uint8_t>(params_.root_key % 12);
    params_.chord_ticks = std::clamp<Tick>(params_.chord_ticks, kPPQ / 2, kPPQ * 16);
    params_.gate = std::clamp(params_.gate, 0.25, 1.0);
    params_.base_octave = std::clamp(params_.base_octave, 1, 6);
    params_.velocity = static_cast<uint8_t>(std::clamp<int>(params_.velocity, 1, 127));
    params_.markov_length = std::clamp(params_.markov_length, 2, 16);
    params_.markov_tension = std::clamp(params_.markov_tension, 0, 100);
    cache_valid_ = false;
}

const std::vector<ChordProgressionProcessor::ResolvedStep>& ChordProgressionProcessor::getCachedSequence(
    const ProcessorContext& ctx) {
    const uint8_t key = params_.follow_song_scale ? static_cast<uint8_t>(ctx.root_key % 12) : params_.root_key;
    const ScaleType sc = params_.follow_song_scale ? ctx.scale : params_.scale;
    if (!cache_valid_ || cached_key_ != key || cached_scale_ != sc) {
        resolved_cache_ = resolveSequence(params_, ctx);
        cached_key_ = key;
        cached_scale_ = sc;
        cache_valid_ = true;
    }
    return resolved_cache_;
}

bool ChordProgressionProcessor::isGenerator() const noexcept {
    return enabled_ && params_.trigger_mode == ProgressionTriggerMode::AutoGrid;
}

Tick ChordProgressionProcessor::nextEventTick(Tick after_tick, const ProcessorContext&) const noexcept {
    if (!isGenerator()) {
        return -1;
    }
    const Tick step = std::max<Tick>(2, params_.chord_ticks);
    const Tick dur = computeAutoNoteDuration(step, params_.gate);
    const Tick base = std::max<Tick>(0, after_tick);
    const Tick k = base / step;

    const Tick off_k = k * step + dur;
    if (off_k > after_tick) {
        return off_k;
    }
    return (k + 1) * step;
}

std::vector<ChordProgressionProcessor::ResolvedStep> ChordProgressionProcessor::resolveSequence(
    const ChordProgressionParams& params,
    const ProcessorContext& ctx) {
    const uint8_t key = params.follow_song_scale ? ctx.root_key : params.root_key;
    const ScaleType sc = params.follow_song_scale ? ctx.scale : params.scale;

    switch (params.source) {
        case ProgressionSource::Preset:
            return parseDegreeTokens(presetDegreesString(params.preset), key, sc, params.base_octave);
        case ProgressionSource::Markov:
            return generateMarkovProgression(params, key, sc);
        case ProgressionSource::Custom:
            return parseDegreeTokens(params.custom_degrees, key, sc, params.base_octave);
    }
    return parseDegreeTokens(presetDegreesString(ProgressionPreset::PopAxis), key, sc, params.base_octave);
}

void ChordProgressionProcessor::processInput(const MidiMessage& msg,
                                             Tick tick,
                                             const ProcessorContext& ctx,
                                             std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }

    const bool is_on = isNoteOnMsg(msg);
    const bool is_off = isNoteOffMsg(msg);
    if (!is_on && !is_off) {
        out.push_back({tick, msg});
        return;
    }

    if (params_.trigger_mode == ProgressionTriggerMode::AutoGrid) {
        // Suppress incoming notes so stray source notes don't clash with the auto-generated roots.
        return;
    }

    const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
    const uint8_t in_pitch = static_cast<uint8_t>(msg.data1 & 0x7F);

    if (is_on) {
        const auto& seq = getCachedSequence(ctx);
        if (seq.empty()) {
            return;
        }
        const auto& step = seq[step_index_ % seq.size()];
        ++step_index_;

        // Release stale mapping for the same trigger pitch first.
        const int8_t prev = mapped_pitch_[ch][in_pitch];
        if (prev >= 0) {
            out.push_back({tick, MidiMessage::noteOff(ch, static_cast<uint8_t>(prev), 0)});
        }
        if (step.is_rest) {
            mapped_pitch_[ch][in_pitch] = -2;
            return;
        }
        mapped_pitch_[ch][in_pitch] = static_cast<int8_t>(step.pitch);
        out.push_back({tick, MidiMessage::noteOn(ch, step.pitch, msg.data2)});
    } else {
        const int8_t mapped = mapped_pitch_[ch][in_pitch];
        mapped_pitch_[ch][in_pitch] = -1;
        if (mapped >= 0) {
            out.push_back({tick, MidiMessage::noteOff(ch, static_cast<uint8_t>(mapped), msg.data2)});
        }
    }
}

void ChordProgressionProcessor::advance(Tick from_tick,
                                        Tick to_tick,
                                        const ProcessorContext& ctx,
                                        std::vector<TimedMidiMessage>& out) {
    if (!isGenerator() || to_tick <= from_tick) {
        return;
    }
    const auto& seq = getCachedSequence(ctx);
    if (seq.empty()) {
        return;
    }

    const Tick step = std::max<Tick>(2, params_.chord_ticks);
    const Tick dur = computeAutoNoteDuration(step, params_.gate);
    const uint8_t ch = static_cast<uint8_t>(ctx.default_channel & 0x0F);
    const Tick start_idx = std::max<Tick>(0, from_tick) / step;
    const Tick end_idx = (to_tick - 1) / step;

    for (Tick k = start_idx; k <= end_idx; ++k) {
        const Tick on_t = k * step;
        const Tick off_t = on_t + dur;
        const auto& item = seq[static_cast<size_t>(k) % seq.size()];

        if (on_t >= from_tick && on_t < to_tick) {
            if (auto_active_pitch_ >= 0 && auto_active_ch_ >= 0) {
                out.push_back({on_t, MidiMessage::noteOff(static_cast<uint8_t>(auto_active_ch_),
                                                          static_cast<uint8_t>(auto_active_pitch_), 0)});
                auto_active_pitch_ = -1;
                auto_active_ch_ = -1;
            }
            if (!item.is_rest) {
                out.push_back({on_t, MidiMessage::noteOn(ch, item.pitch, params_.velocity)});
                auto_active_ch_ = static_cast<int8_t>(ch);
                auto_active_pitch_ = static_cast<int8_t>(item.pitch);
            }
        }
        if (off_t >= from_tick && off_t < to_tick) {
            if (auto_active_pitch_ >= 0 && auto_active_ch_ >= 0) {
                out.push_back({off_t, MidiMessage::noteOff(static_cast<uint8_t>(auto_active_ch_),
                                                           static_cast<uint8_t>(auto_active_pitch_), 0)});
                auto_active_pitch_ = -1;
                auto_active_ch_ = -1;
            }
        }
    }
}

void ChordProgressionProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    if (auto_active_pitch_ >= 0 && auto_active_ch_ >= 0) {
        out.push_back({tick, MidiMessage::noteOff(static_cast<uint8_t>(auto_active_ch_),
                                                  static_cast<uint8_t>(auto_active_pitch_), 0)});
        auto_active_pitch_ = -1;
        auto_active_ch_ = -1;
    }
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        for (uint8_t p = 0; p < kNumNotes; ++p) {
            const int8_t mapped = mapped_pitch_[ch][p];
            if (mapped >= 0) {
                out.push_back({tick, MidiMessage::noteOff(ch, static_cast<uint8_t>(mapped), 0)});
            }
            mapped_pitch_[ch][p] = -1;
        }
    }
    step_index_ = 0;
}

// ===========================================================================
// DrumPatternProcessor
// ===========================================================================
namespace {

uint32_t drumSplitMix32(uint32_t x) noexcept {
    x += 0x9E3779B9u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    return x ^ (x >> 16);
}

uint32_t drumHash(uint32_t seed, int64_t bar_idx, int step_idx, int voice_id, uint32_t salt) noexcept {
    uint32_t h = drumSplitMix32(seed ^ salt);
    h = drumSplitMix32(h ^ static_cast<uint32_t>(bar_idx & 0xFFFFFFFFLL));
    h = drumSplitMix32(h ^ static_cast<uint32_t>((bar_idx >> 32) & 0xFFFFFFFFLL));
    h = drumSplitMix32(h ^ static_cast<uint32_t>(step_idx * 131 + voice_id * 17));
    return h;
}

struct DrumTimeFeelSpec {
    int steps_per_bar = 16;
    Tick step_ticks = kPPQ / 4;
};

DrumTimeFeelSpec drumTimeFeelSpec(DrumTimeFeel feel) noexcept {
    switch (feel) {
        case DrumTimeFeel::Normal:     return {16, kPPQ / 4};  // 240t @ 960 PPQ
        case DrumTimeFeel::HalfTime:   return {8,  kPPQ / 2};  // 480t
        case DrumTimeFeel::DoubleTime: return {32, kPPQ / 8};  // 120t
        case DrumTimeFeel::Triplet12:  return {12, kPPQ / 3};  // 320t
    }
    return {16, kPPQ / 4};
}

// 12 Genre weight tables: [preset][voice][16-step], values 0..100.
// Voice order: 0=Kick, 1=Snare, 2=Clap/Rim, 3=ClosedHH, 4=OpenHH, 5=Perc/Ride
static constexpr uint8_t kDrumPresetWeights[12][kNumDrumVoices][16] = {
    // 0: Rock
    {
        {100, 0, 20, 0, 0, 0, 35, 0, 90, 0, 65, 0, 0, 0, 40, 15},
        {0, 0, 0, 0, 100, 0, 0, 25, 0, 20, 0, 0, 100, 0, 0, 30},
        {0, 0, 0, 0, 40, 0, 0, 0, 0, 0, 0, 0, 45, 0, 0, 0},
        {95, 20, 85, 20, 90, 20, 85, 20, 95, 20, 85, 20, 90, 20, 60, 25},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 55, 0},
        {30, 0, 0, 0, 25, 0, 0, 0, 30, 0, 0, 0, 25, 0, 0, 0},
    },
    // 1: Pop 8-Beat
    {
        {100, 0, 0, 30, 0, 0, 50, 0, 85, 0, 60, 0, 0, 0, 35, 0},
        {0, 0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 0, 100, 0, 0, 25},
        {0, 0, 0, 0, 75, 0, 0, 0, 0, 0, 0, 0, 80, 0, 0, 0},
        {95, 25, 85, 30, 90, 25, 85, 30, 95, 25, 85, 30, 90, 25, 75, 35},
        {0, 0, 0, 0, 0, 0, 0, 30, 0, 0, 0, 0, 0, 0, 50, 0},
        {0, 0, 20, 0, 0, 0, 20, 0, 0, 0, 20, 0, 0, 0, 20, 0},
    },
    // 2: Funk 16-Beat
    {
        {100, 0, 0, 45, 0, 0, 55, 30, 70, 0, 85, 0, 0, 35, 45, 0},
        {0, 0, 0, 0, 100, 0, 0, 45, 0, 40, 0, 35, 100, 0, 0, 40},
        {0, 0, 0, 0, 50, 0, 0, 0, 0, 0, 0, 0, 55, 0, 0, 20},
        {95, 65, 80, 60, 90, 60, 80, 65, 95, 65, 80, 60, 90, 60, 50, 60},
        {0, 0, 0, 0, 0, 0, 30, 0, 0, 0, 0, 0, 0, 0, 60, 0},
        {20, 0, 0, 25, 0, 0, 20, 0, 20, 0, 0, 25, 0, 0, 20, 0},
    },
    // 3: Hip-Hop Boom-Bap
    {
        {100, 0, 0, 35, 0, 0, 45, 55, 75, 0, 80, 0, 0, 30, 0, 0},
        {0, 0, 0, 0, 100, 0, 0, 25, 0, 0, 0, 0, 100, 0, 0, 35},
        {0, 0, 0, 0, 60, 0, 0, 0, 0, 0, 0, 0, 65, 0, 0, 0},
        {95, 15, 85, 20, 90, 15, 85, 20, 95, 15, 85, 20, 90, 15, 70, 20},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 45, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    },
    // 4: Trap
    {
        {100, 0, 0, 45, 0, 0, 50, 0, 0, 0, 75, 0, 0, 55, 0, 35},
        {0, 0, 0, 0, 0, 0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 25},
        {0, 0, 0, 0, 0, 0, 0, 0, 90, 0, 0, 0, 0, 0, 30, 0},
        {95, 70, 90, 75, 95, 70, 85, 80, 95, 75, 90, 70, 95, 80, 85, 75},
        {0, 0, 0, 0, 0, 0, 40, 0, 0, 0, 0, 0, 0, 0, 55, 0},
        {0, 0, 0, 0, 0, 0, 0, 20, 0, 0, 0, 0, 0, 0, 0, 20},
    },
    // 5: House 4-on-Floor
    {
        {100, 0, 0, 0, 100, 0, 0, 0, 100, 0, 0, 0, 100, 0, 0, 25},
        {0, 0, 0, 0, 35, 0, 0, 0, 0, 0, 0, 0, 35, 0, 0, 0},
        {0, 0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 0, 100, 0, 0, 0},
        {45, 25, 35, 45, 40, 25, 35, 50, 45, 25, 35, 45, 40, 25, 35, 50},
        {0, 0, 90, 0, 0, 0, 90, 0, 0, 0, 90, 0, 0, 0, 90, 0},
        {30, 0, 0, 30, 0, 0, 30, 0, 0, 30, 0, 0, 30, 0, 0, 0},
    },
    // 6: Disco
    {
        {100, 0, 0, 0, 100, 0, 0, 0, 100, 0, 0, 0, 100, 0, 0, 30},
        {0, 0, 0, 0, 95, 0, 0, 0, 0, 0, 0, 0, 95, 0, 0, 25},
        {0, 0, 0, 0, 85, 0, 0, 0, 0, 0, 0, 0, 85, 0, 0, 0},
        {80, 45, 20, 45, 80, 45, 20, 45, 80, 45, 20, 45, 80, 45, 20, 45},
        {0, 0, 90, 0, 0, 0, 90, 0, 0, 0, 90, 0, 0, 0, 90, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    },
    // 7: Jazz Swing
    {
        {80, 0, 0, 0, 35, 0, 0, 25, 70, 0, 0, 0, 35, 0, 0, 30},
        {0, 0, 30, 0, 0, 0, 45, 0, 0, 0, 35, 0, 0, 0, 45, 0},
        {0, 0, 0, 35, 0, 0, 0, 0, 0, 0, 30, 0, 0, 0, 0, 35},
        {0, 0, 0, 0, 95, 0, 0, 0, 0, 0, 0, 0, 95, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {100, 0, 0, 0, 90, 0, 0, 75, 100, 0, 0, 0, 90, 0, 0, 75},
    },
    // 8: Bossa Nova
    {
        {100, 0, 0, 65, 80, 0, 0, 60, 100, 0, 0, 65, 80, 0, 0, 60},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {95, 0, 0, 90, 0, 0, 90, 0, 0, 0, 85, 0, 90, 0, 0, 0},
        {90, 0, 75, 0, 85, 0, 75, 0, 90, 0, 75, 0, 85, 0, 75, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {30, 0, 25, 0, 30, 0, 25, 0, 30, 0, 25, 0, 30, 0, 25, 0},
    },
    // 9: Reggae One-Drop
    {
        {30, 0, 0, 0, 0, 0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 95, 0, 0, 0, 0, 0, 0, 25},
        {0, 0, 0, 0, 0, 0, 0, 0, 85, 0, 0, 0, 0, 0, 0, 0},
        {85, 0, 70, 30, 85, 0, 75, 30, 85, 0, 70, 30, 85, 0, 60, 30},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 45, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    },
    // 10: Ballad
    {
        {100, 0, 0, 0, 0, 0, 0, 0, 70, 0, 55, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 90, 0, 0, 0, 0, 0, 0, 0, 95, 0, 0, 0},
        {0, 0, 0, 0, 30, 0, 0, 0, 0, 0, 0, 0, 35, 0, 0, 0},
        {85, 0, 70, 0, 80, 0, 70, 0, 85, 0, 70, 0, 80, 0, 65, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 30, 0},
        {45, 0, 35, 0, 45, 0, 35, 0, 45, 0, 35, 0, 45, 0, 35, 0},
    },
    // 11: Metal Double-Kick
    {
        {100, 75, 95, 75, 100, 75, 95, 75, 100, 75, 95, 75, 100, 75, 95, 75},
        {0, 0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 0, 100, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {95, 0, 90, 0, 95, 0, 90, 0, 95, 0, 90, 0, 95, 0, 90, 0},
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 50, 0},
        {55, 0, 40, 0, 55, 0, 40, 0, 55, 0, 40, 0, 55, 0, 40, 0},
    },
};

int drumVoiceDensity(const DrumPatternParams& p, size_t v) noexcept {
    switch (v) {
        case 0: return p.kick_density;
        case 1:
        case 2: return p.snare_density;
        default: return p.hat_density;
    }
}

uint8_t drumPresetCellLevel(const DrumPatternParams& p,
                            size_t v,
                            int pat_step_16,
                            int64_t bar_idx) noexcept {
    const size_t pi = static_cast<size_t>(std::clamp(static_cast<int>(p.preset), 0, 11));
    const int weight = kDrumPresetWeights[pi][v][pat_step_16 & 15];
    const int density = std::clamp(drumVoiceDensity(p, v), 0, 100);
    if (density <= 0 || weight <= 0) {
        return 0;
    }
    const int threshold = 100 - density;
    if (weight >= threshold + 35) {
        return 3;  // Accent
    }
    if (weight >= threshold) {
        return 2;  // Normal
    }
    if (weight >= threshold - 12 && weight >= 20) {
        if ((drumHash(p.random_seed, bar_idx, pat_step_16, static_cast<int>(v), 11u) % 100u) < 55u) {
            return 1;  // Soft ghost hit
        }
    }
    return 0;
}

int mapStepToPreset16(DrumTimeFeel feel, int64_t bar_idx, int s) noexcept {
    switch (feel) {
        case DrumTimeFeel::Normal:
            return s & 15;
        case DrumTimeFeel::HalfTime:
            return static_cast<int>((bar_idx * 8 + s) & 15);
        case DrumTimeFeel::DoubleTime:
            return s & 15;
        case DrumTimeFeel::Triplet12: {
            const int beat = s / 3;
            const int sub = s % 3;
            const int mapped = (sub == 0) ? 0 : ((sub == 1) ? 2 : 3);
            return (beat * 4 + mapped) & 15;
        }
    }
    return s & 15;
}

uint8_t computeDrumVelocity(const DrumPatternParams& p,
                            size_t voice_id,
                            uint8_t level,
                            int step_idx,
                            int steps_per_bar,
                            int64_t bar_idx) noexcept {
    double mult = 0.82;
    if (level == 1) mult = 0.42;
    else if (level == 3) mult = 1.08;

    const int beat_sub = std::max(1, steps_per_bar / 4);
    if (step_idx == 0) mult += 0.05;
    else if ((step_idx % beat_sub) != 0 && level == 2) mult -= 0.06;

    double vel = static_cast<double>(p.base_velocity) * mult;
    if (p.humanize_vel > 0) {
        const int span = p.humanize_vel * 2 + 1;
        const int jitter = static_cast<int>(
                               drumHash(p.random_seed, bar_idx, step_idx,
                                        static_cast<int>(voice_id), 43u) %
                               static_cast<uint32_t>(span)) -
                           p.humanize_vel;
        vel += static_cast<double>(jitter);
    }
    return static_cast<uint8_t>(std::clamp(static_cast<int>(std::llround(vel)), 1, 127));
}

}  // namespace

DrumPatternProcessor::DrumPatternProcessor(DrumPatternParams params) {
    pending_offs_.reserve(64);
    setParams(params);
}

std::unique_ptr<IMidiProcessor> DrumPatternProcessor::clone() const {
    auto copy = std::make_unique<DrumPatternProcessor>(params_);
    copyBaseTo(*copy);
    copy->pending_offs_ = pending_offs_;
    return copy;
}

std::vector<ProcessorParamSpec> DrumPatternProcessor::modulatableParams() const {
    return {
        {"source", "Source", ParamControlKind::Combo, 0, 2, true, {"Preset", "Euclidean", "Custom"}},
        {"preset", "Preset", ParamControlKind::Combo, 0, 11, true, drumPresetNamesVec()},
        {"time_feel", "Time Feel", ParamControlKind::Combo, 0, 3, true, drumTimeFeelNamesVec()},
        {"input_mode", "Input Mode", ParamControlKind::Combo, 0, 1, true, {"Layer", "Replace"}},
        {"force_channel_10", "Force Ch 10", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"kick_density", "Kick Density (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"snare_density", "Snare Density (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"hat_density", "Hat Density (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"base_velocity", "Base Velocity", ParamControlKind::Numeric, 1, 127, true, {}},
        {"swing_pct", "Swing (%)", ParamControlKind::Numeric, 50, 75, true, {}},
        {"ghost_amount", "Ghost Amount (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"fill_every_bars", "Fill Every", ParamControlKind::Combo, 0, 3, true, {"Off", "2b", "4b", "8b"}},
        {"fill_intensity", "Fill Intensity (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"crash_after_fill", "Crash After Fill", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"hihat_choke", "Hi-Hat Choke", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"humanize_ticks", "Humanize Timing", ParamControlKind::Numeric, 0, 40, true, {}},
        {"humanize_vel", "Humanize Velocity", ParamControlKind::Numeric, 0, 30, true, {}},
        {"random_seed", "Random Seed", ParamControlKind::Numeric, 0, 999999, true, {}},
    };
}

bool DrumPatternProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    bool changed = true;
    if (param_id == "source") {
        params_.source = static_cast<DrumSource>(std::clamp(iv, 0, 2));
    } else if (param_id == "preset") {
        params_.preset = static_cast<DrumPreset>(
            std::clamp(iv, 0, static_cast<int>(DrumPreset::MetalDoubleKick)));
    } else if (param_id == "time_feel") {
        params_.time_feel = static_cast<DrumTimeFeel>(
            std::clamp(iv, 0, static_cast<int>(DrumTimeFeel::Triplet12)));
    } else if (param_id == "input_mode") {
        params_.input_mode = static_cast<DrumInputMode>(std::clamp(iv, 0, 1));
    } else if (param_id == "force_channel_10") {
        params_.force_channel_10 = (value >= 0.5);
    } else if (param_id == "kick_density") {
        params_.kick_density = std::clamp(iv, 0, 100);
    } else if (param_id == "snare_density") {
        params_.snare_density = std::clamp(iv, 0, 100);
    } else if (param_id == "hat_density") {
        params_.hat_density = std::clamp(iv, 0, 100);
    } else if (param_id == "base_velocity") {
        params_.base_velocity = static_cast<uint8_t>(std::clamp(iv, 1, 127));
    } else if (param_id == "swing_pct") {
        params_.swing_pct = std::clamp(iv, 50, 75);
    } else if (param_id == "ghost_amount") {
        params_.ghost_amount = std::clamp(iv, 0, 100);
    } else if (param_id == "fill_every_bars") {
        params_.fill_every_bars = kDrumFillEveryTable[static_cast<size_t>(std::clamp(iv, 0, 3))];
    } else if (param_id == "fill_intensity") {
        params_.fill_intensity = std::clamp(iv, 0, 100);
    } else if (param_id == "crash_after_fill") {
        params_.crash_after_fill = (value >= 0.5);
    } else if (param_id == "hihat_choke") {
        params_.hihat_choke = (value >= 0.5);
    } else if (param_id == "humanize_ticks") {
        params_.humanize_ticks = std::clamp(iv, 0, 40);
    } else if (param_id == "humanize_vel") {
        params_.humanize_vel = std::clamp(iv, 0, 30);
    } else if (param_id == "random_seed") {
        params_.random_seed = static_cast<uint32_t>(std::clamp(iv, 0, 999999));
    } else {
        changed = false;
    }
    if (changed) {
        cached_bar_ = -1;
    }
    return changed;
}

void DrumPatternProcessor::setParams(const DrumPatternParams& params) noexcept {
    params_ = params;
    params_.source = static_cast<DrumSource>(std::clamp(static_cast<int>(params_.source), 0, 2));
    params_.preset = static_cast<DrumPreset>(std::clamp(static_cast<int>(params_.preset), 0, 11));
    params_.time_feel = static_cast<DrumTimeFeel>(std::clamp(static_cast<int>(params_.time_feel), 0, 3));
    params_.input_mode = static_cast<DrumInputMode>(std::clamp(static_cast<int>(params_.input_mode), 0, 1));
    params_.kick_density = std::clamp(params_.kick_density, 0, 100);
    params_.snare_density = std::clamp(params_.snare_density, 0, 100);
    params_.hat_density = std::clamp(params_.hat_density, 0, 100);
    params_.ghost_amount = std::clamp(params_.ghost_amount, 0, 100);
    params_.fill_every_bars = std::clamp(params_.fill_every_bars, 0, 16);
    params_.fill_intensity = std::clamp(params_.fill_intensity, 0, 100);
    params_.swing_pct = std::clamp(params_.swing_pct, 50, 75);
    params_.humanize_ticks = std::clamp(params_.humanize_ticks, 0, 40);
    params_.humanize_vel = std::clamp(params_.humanize_vel, 0, 30);
    params_.base_velocity = static_cast<uint8_t>(std::clamp<int>(params_.base_velocity, 1, 127));
    params_.crash_pitch = static_cast<uint8_t>(std::min<int>(params_.crash_pitch, 127));
    params_.tom_hi_pitch = static_cast<uint8_t>(std::min<int>(params_.tom_hi_pitch, 127));
    params_.tom_mid_pitch = static_cast<uint8_t>(std::min<int>(params_.tom_mid_pitch, 127));
    params_.tom_low_pitch = static_cast<uint8_t>(std::min<int>(params_.tom_low_pitch, 127));
    for (size_t v = 0; v < kNumDrumVoices; ++v) {
        params_.voice_pitches[v] = static_cast<uint8_t>(std::min<int>(params_.voice_pitches[v], 127));
        auto& eu = params_.euclidean[v];
        eu.steps = std::clamp(eu.steps, 2, 32);
        eu.pulses = std::clamp(eu.pulses, 0, eu.steps);
        eu.rotation = ((eu.rotation % eu.steps) + eu.steps) % eu.steps;
        for (size_t s = 0; s < 16; ++s) {
            params_.custom_grid[v][s] = static_cast<uint8_t>(std::min<int>(params_.custom_grid[v][s], 3));
        }
    }
    cached_bar_ = -1;
}

bool DrumPatternProcessor::euclideanHit(int step_index,
                                        int steps,
                                        int pulses,
                                        int rotation) noexcept {
    const int n = std::clamp(steps, 2, 32);
    const int k = std::clamp(pulses, 0, n);
    if (k <= 0) return false;
    if (k >= n) return true;
    const int rot = ((rotation % n) + n) % n;
    const int idx = ((step_index % n) + n) % n;
    const int src = (idx - rot + n) % n;
    return ((src * k) % n) < k;
}

std::array<std::array<uint8_t, 16>, kNumDrumVoices> DrumPatternProcessor::previewPatternGrid(
    const DrumPatternParams& params,
    int64_t bar_idx) noexcept {
    std::array<std::array<uint8_t, 16>, kNumDrumVoices> grid{};
    const int visible_steps = (params.time_feel == DrumTimeFeel::Triplet12) ? 12 : 16;
    for (size_t v = 0; v < kNumDrumVoices; ++v) {
        for (int s = 0; s < visible_steps; ++s) {
            if (params.source == DrumSource::Preset) {
                const int p16 = (params.time_feel == DrumTimeFeel::Triplet12)
                                    ? mapStepToPreset16(DrumTimeFeel::Triplet12, bar_idx, s)
                                    : s;
                grid[v][static_cast<size_t>(s)] = drumPresetCellLevel(params, v, p16, bar_idx);
            } else if (params.source == DrumSource::Euclidean) {
                const auto& eu = params.euclidean[v];
                const int n = std::clamp(eu.steps, 2, 32);
                const int k = std::clamp(eu.pulses, 0, n);
                const int rot = ((eu.rotation % n) + n) % n;
                const int g = static_cast<int>(bar_idx * visible_steps + s);
                if (euclideanHit(g, n, k, rot)) {
                    const int src = (((g % n) + n) % n - rot + n) % n;
                    grid[v][static_cast<size_t>(s)] = (src == 0) ? 3 : 2;
                }
            } else {
                grid[v][static_cast<size_t>(s)] =
                    static_cast<uint8_t>(std::min<int>(params.custom_grid[v][static_cast<size_t>(s)], 3));
            }
        }
    }
    return grid;
}

void DrumPatternProcessor::appendHit(const PlannedHit& hit) const noexcept {
    if (cached_hit_count_ < kMaxHitsPerBar) {
        cached_hits_[cached_hit_count_++] = hit;
    }
}

void DrumPatternProcessor::ensureBarPlan(int64_t bar_idx, uint8_t out_ch) const noexcept {
    if (cached_bar_ == bar_idx && cached_ch_ == out_ch) {
        return;
    }
    cached_bar_ = bar_idx;
    cached_ch_ = out_ch;
    cached_hit_count_ = 0;

    static constexpr Tick kBarTicks = static_cast<Tick>(kPPQ) * 4;
    const Tick bar_start = static_cast<Tick>(bar_idx) * kBarTicks;
    const Tick bar_end = bar_start + kBarTicks;
    const auto spec = drumTimeFeelSpec(params_.time_feel);
    const int spb = spec.steps_per_bar;
    const Tick step_ticks = spec.step_ticks;

    const bool do_fill =
        (params_.fill_every_bars > 0 && params_.fill_intensity > 0 &&
         ((bar_idx + 1) % params_.fill_every_bars) == 0);
    const int fill_start =
        do_fill ? ((params_.fill_intensity >= 60) ? (spb / 2) : ((spb * 3) / 4)) : spb;
    const uint32_t fill_contour = drumHash(params_.random_seed, bar_idx, 0, 200, 31u) % 4u;

    auto stepOnTick = [&](int s, int voice_id) -> Tick {
        Tick t = bar_start + static_cast<Tick>(s) * step_ticks;
        if (params_.time_feel != DrumTimeFeel::Triplet12 && params_.swing_pct > 50 && (s % 2) == 1) {
            t += ((static_cast<Tick>(params_.swing_pct) - 50) * 2 * step_ticks) / 100;
        }
        if (params_.humanize_ticks > 0) {
            const int max_j = (voice_id == 0) ? (params_.humanize_ticks / 2) : params_.humanize_ticks;
            if (max_j > 0) {
                const int span = max_j * 2 + 1;
                const int j = static_cast<int>(
                                  drumHash(params_.random_seed, bar_idx, s, voice_id, 71u) %
                                  static_cast<uint32_t>(span)) -
                              max_j;
                t += j;
            }
        }
        return std::clamp<Tick>(t, bar_start, bar_end - 2);
    };

    const Tick crisp_dur = std::min<Tick>(kPPQ / 8, std::max<Tick>(1, step_ticks - 1));
    const Tick open_hh_dur = (kPPQ * 3) / 4;
    const Tick cymbal_dur = kPPQ;

    // Crash on downbeat of bar 0 and after every fill cycle
    if (params_.crash_after_fill && params_.fill_every_bars > 0 &&
        (bar_idx % params_.fill_every_bars) == 0) {
        const Tick on_t = stepOnTick(0, 99);
        const uint8_t vel = computeDrumVelocity(params_, 99, 3, 0, spb, bar_idx);
        appendHit({on_t, on_t + cymbal_dur, out_ch, params_.crash_pitch, vel, false, false});
    }

    for (int s = 0; s < spb; ++s) {
        const bool in_fill = do_fill && (s >= fill_start);
        std::array<uint8_t, kNumDrumVoices> levels{};

        for (size_t v = 0; v < kNumDrumVoices; ++v) {
            if (params_.voice_muted[v]) {
                continue;
            }
            if (in_fill && v >= static_cast<size_t>(DrumVoice::ClosedHat)) {
                continue;  // Let hats/ride step aside during fills
            }
            uint8_t lvl = 0;
            if (params_.source == DrumSource::Preset) {
                const int p16 = mapStepToPreset16(params_.time_feel, bar_idx, s);
                lvl = drumPresetCellLevel(params_, v, p16, bar_idx);
            } else if (params_.source == DrumSource::Euclidean) {
                const auto& eu = params_.euclidean[v];
                const int n = std::clamp(eu.steps, 2, 32);
                const int k = std::clamp(eu.pulses, 0, n);
                const int rot = ((eu.rotation % n) + n) % n;
                const int g = static_cast<int>(bar_idx * spb + s);
                if (euclideanHit(g, n, k, rot)) {
                    const int src = (((g % n) + n) % n - rot + n) % n;
                    lvl = (src == 0) ? 3 : 2;
                }
            } else {
                const int idx = (params_.time_feel == DrumTimeFeel::Triplet12) ? (s % 12) : (s & 15);
                lvl = params_.custom_grid[v][static_cast<size_t>(idx)];
            }
            levels[v] = lvl;
        }

        // Extra snare ghost notes on weak empty steps
        if (!in_fill && params_.ghost_amount > 0 && !params_.voice_muted[1] &&
            levels[1] == 0 && s > 0 && ((s % 2 == 1) || (s % 4 == 2))) {
            const uint32_t chance = static_cast<uint32_t>((params_.ghost_amount * 65) / 100);
            if ((drumHash(params_.random_seed, bar_idx, s, 100, 23u) % 100u) < chance) {
                levels[1] = 1;
            }
        }

        // Open HH supersedes Closed HH on the exact same step when choke is active
        if (params_.hihat_choke && levels[4] > 0 && levels[3] > 0) {
            levels[3] = 0;
        }

        for (size_t v = 0; v < kNumDrumVoices; ++v) {
            if (levels[v] == 0) {
                continue;
            }
            const Tick on_t = stepOnTick(s, static_cast<int>(v));
            const uint8_t vel = computeDrumVelocity(params_, v, levels[v], s, spb, bar_idx);
            Tick dur = crisp_dur;
            if (v == 4) dur = open_hh_dur;
            else if (v == 5) dur = cymbal_dur;
            appendHit({on_t, on_t + dur, out_ch, params_.voice_pitches[v], vel,
                       v == 4, v == 3});
        }

        // Auto fill hits with crescendo
        if (in_fill) {
            const int fill_len = std::max(1, spb - fill_start);
            const int fi = s - fill_start;
            const bool emit_fill_step =
                (params_.fill_intensity >= 40) || ((fi % 2) == 0) || (fi == fill_len - 1);
            if (emit_fill_step) {
                const int q = (fi * 4) / fill_len;  // 0..3 across fill window
                uint8_t fpitch = params_.voice_pitches[1];
                if (fill_contour == 0) {
                    static constexpr int kOrder[4] = {0, 1, 2, 3};
                    const int slot = kOrder[std::min(3, q)];
                    fpitch = (slot == 0) ? params_.voice_pitches[1]
                             : (slot == 1) ? params_.tom_hi_pitch
                             : (slot == 2) ? params_.tom_mid_pitch
                                           : params_.tom_low_pitch;
                } else if (fill_contour == 1) {
                    fpitch = (fi == fill_len - 1) ? params_.tom_low_pitch : params_.voice_pitches[1];
                } else if (fill_contour == 2) {
                    fpitch = ((fi % 3) == 0) ? params_.voice_pitches[1]
                             : ((fi % 3) == 1) ? params_.tom_mid_pitch
                                               : params_.voice_pitches[0];
                } else {
                    fpitch = (q == 0) ? params_.voice_pitches[1]
                             : (q == 1) ? params_.tom_hi_pitch
                             : (q == 2) ? params_.tom_mid_pitch
                                        : ((fi == fill_len - 1) ? params_.voice_pitches[0]
                                                                : params_.tom_low_pitch);
                }
                const Tick on_t = stepOnTick(s, 150);
                const double ramp = 0.72 + 0.40 * (static_cast<double>(fi) / std::max(1, fill_len - 1));
                const uint8_t fvel = static_cast<uint8_t>(
                    std::clamp(static_cast<int>(std::llround(params_.base_velocity * ramp)), 1, 127));
                appendHit({on_t, on_t + crisp_dur, out_ch, fpitch, fvel, false, false});
            }
        }
    }

    // Insertion sort cached_hits_[0..cached_hit_count_) by (on_tick, pitch)
    for (size_t i = 1; i < cached_hit_count_; ++i) {
        const PlannedHit key = cached_hits_[i];
        size_t j = i;
        while (j > 0 && (cached_hits_[j - 1].on_tick > key.on_tick ||
                         (cached_hits_[j - 1].on_tick == key.on_tick &&
                          cached_hits_[j - 1].pitch > key.pitch))) {
            cached_hits_[j] = cached_hits_[j - 1];
            --j;
        }
        cached_hits_[j] = key;
    }
}

Tick DrumPatternProcessor::nextEventTick(Tick after_tick,
                                         const ProcessorContext& ctx) const noexcept {
    if (!isGenerator()) {
        return -1;
    }
    Tick best = -1;
    auto consider = [&](Tick t) {
        if (t > after_tick && (best < 0 || t < best)) {
            best = t;
        }
    };

    for (const auto& po : pending_offs_) {
        consider(po.due_tick);
    }

    static constexpr Tick kBarTicks = static_cast<Tick>(kPPQ) * 4;
    const uint8_t out_ch = params_.force_channel_10 ? uint8_t{9} : static_cast<uint8_t>(ctx.default_channel & 0x0F);
    const int64_t start_bar = (after_tick >= 0) ? (after_tick / kBarTicks) : 0;

    for (int64_t b = start_bar; b < start_bar + 8; ++b) {
        ensureBarPlan(b, out_ch);
        for (size_t i = 0; i < cached_hit_count_; ++i) {
            consider(cached_hits_[i].on_tick);
            consider(cached_hits_[i].off_tick);
        }
        if (best >= 0 && best < (b + 1) * kBarTicks) {
            break;
        }
    }
    return best;
}

void DrumPatternProcessor::processInput(const MidiMessage& msg,
                                        Tick tick,
                                        const ProcessorContext&,
                                        std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }
    const bool is_note = isNoteOnMsg(msg) || isNoteOffMsg(msg);
    if (is_note && params_.input_mode == DrumInputMode::Replace) {
        return;
    }
    out.push_back({tick, msg});
}

void DrumPatternProcessor::advance(Tick from_tick,
                                   Tick to_tick,
                                   const ProcessorContext& ctx,
                                   std::vector<TimedMidiMessage>& out) {
    if (!isGenerator() || to_tick <= from_tick) {
        return;
    }

    auto flushOffsUpTo = [&](Tick limit_tick, bool inclusive) {
        size_t w = 0;
        for (size_t i = 0; i < pending_offs_.size(); ++i) {
            const auto& po = pending_offs_[i];
            const bool due = inclusive ? (po.due_tick <= limit_tick) : (po.due_tick < limit_tick);
            if (due) {
                const Tick ev_t = std::max(from_tick, po.due_tick);
                out.push_back({ev_t, MidiMessage::noteOff(po.channel, po.pitch, 0)});
            } else {
                pending_offs_[w++] = po;
            }
        }
        pending_offs_.resize(w);
    };

    static constexpr Tick kBarTicks = static_cast<Tick>(kPPQ) * 4;
    const uint8_t out_ch = params_.force_channel_10 ? uint8_t{9} : static_cast<uint8_t>(ctx.default_channel & 0x0F);
    const int64_t bar_lo = std::max<Tick>(0, from_tick) / kBarTicks;
    const int64_t bar_hi = (to_tick - 1) / kBarTicks;

    for (int64_t b = bar_lo; b <= bar_hi; ++b) {
        ensureBarPlan(b, out_ch);
        for (size_t i = 0; i < cached_hit_count_; ++i) {
            const auto& hit = cached_hits_[i];
            if (hit.on_tick < from_tick || hit.on_tick >= to_tick) {
                continue;
            }
            flushOffsUpTo(hit.on_tick, true);

            // Hi-Hat choke: closed HH immediately silences any ringing open HH on the same channel
            if (params_.hihat_choke && hit.is_closed_hat) {
                const uint8_t oh_pitch = params_.voice_pitches[4];
                size_t w = 0;
                for (size_t j = 0; j < pending_offs_.size(); ++j) {
                    const auto& po = pending_offs_[j];
                    if (po.channel == hit.channel && po.pitch == oh_pitch) {
                        out.push_back({hit.on_tick, MidiMessage::noteOff(po.channel, po.pitch, 0)});
                    } else {
                        pending_offs_[w++] = po;
                    }
                }
                pending_offs_.resize(w);
            }

            // Clean retrigger if same (ch, pitch) is already ringing
            {
                size_t w = 0;
                for (size_t j = 0; j < pending_offs_.size(); ++j) {
                    const auto& po = pending_offs_[j];
                    if (po.channel == hit.channel && po.pitch == hit.pitch) {
                        out.push_back({hit.on_tick, MidiMessage::noteOff(po.channel, po.pitch, 0)});
                    } else {
                        pending_offs_[w++] = po;
                    }
                }
                pending_offs_.resize(w);
            }

            out.push_back({hit.on_tick, MidiMessage::noteOn(hit.channel, hit.pitch, hit.velocity)});
            pending_offs_.push_back({hit.off_tick, hit.channel, hit.pitch});
        }
    }

    flushOffsUpTo(to_tick, false);
}

void DrumPatternProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    std::array<std::array<bool, kNumNotes>, kNumChannels> released{};
    for (const auto& po : pending_offs_) {
        if (!released[po.channel][po.pitch]) {
            released[po.channel][po.pitch] = true;
            out.push_back({tick, MidiMessage::noteOff(po.channel, po.pitch, 0)});
        }
    }
    pending_offs_.clear();
}

// ===========================================================================
// BasslineProcessor (Causal Option 1: identical in Live & Offline Render)
// ===========================================================================
namespace {

uint32_t bassHash(uint32_t seed, int64_t bar_idx, int step_idx, uint32_t salt) noexcept {
    uint64_t x = static_cast<uint64_t>(seed) ^
                 (static_cast<uint64_t>(bar_idx) * 0x9E3779B97F4A7C15ULL) ^
                 (static_cast<uint64_t>(step_idx + 1) * 0xBF58476D1CE4E5B9ULL) ^
                 (static_cast<uint64_t>(salt + 17u) * 0x94D049BB133111EBULL);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    x = x ^ (x >> 31);
    return static_cast<uint32_t>(x & 0xFFFFFFFFu);
}

int foldPitchIntoRange(int pitch, int min_p, int max_p) noexcept {
    int p = pitch;
    while (p < min_p && p + 12 <= max_p) p += 12;
    while (p > max_p && p - 12 >= min_p) p -= 12;
    if (p < min_p) {
        while (p < min_p && p + 12 <= 127) p += 12;
    }
    if (p > max_p) {
        while (p > max_p && p - 12 >= 0) p -= 12;
    }
    return std::clamp(p, 0, 127);
}

int scaleDegreeOffsetSemitones(uint8_t in_root_pc,
                               uint8_t key_pc,
                               ScaleType scale,
                               int degree_step) noexcept {
    const uint16_t mask = scaleBitmask(scale);
    if (mask == 0 || mask == 0x0FFFu) {
        static constexpr int kMajorDefaults[7] = {0, 2, 4, 5, 7, 9, 11};
        return kMajorDefaults[((degree_step % 7) + 7) % 7];
    }
    // Collect pitch classes of the scale relative to key_pc.
    std::array<int, 12> scale_pcs{};
    int count = 0;
    for (int iv = 0; iv < 12; ++iv) {
        const int pc = (static_cast<int>(key_pc) + iv) % 12;
        if ((mask & (1u << pc)) != 0) {
            scale_pcs[static_cast<size_t>(count++)] = pc;
        }
    }
    if (count == 0) {
        return 0;
    }
    // Find nearest scale degree at or below in_root_pc.
    int best_idx = 0;
    int best_dist = 99;
    for (int i = 0; i < count; ++i) {
        const int d = (static_cast<int>(in_root_pc) - scale_pcs[static_cast<size_t>(i)] + 12) % 12;
        if (d < best_dist) {
            best_dist = d;
            best_idx = i;
        }
    }
    const int target_idx = (best_idx + degree_step) % count;
    const int target_pc = scale_pcs[static_cast<size_t>(target_idx)];
    int offset = (target_pc - static_cast<int>(in_root_pc) + 12) % 12;
    if (offset == 0 && degree_step > 0) {
        offset = 12;
    }
    return offset;
}

bool bassPresetUsesEighthSwing(const BasslineParams& p) noexcept {
    return p.source == BassSource::Preset &&
           (p.preset == BassPreset::JazzWalking || p.preset == BassPreset::JazzTwoFeel);
}

}  // namespace

BasslineProcessor::BasslineProcessor(BasslineParams params) {
    setParams(params);
    held_notes_.reserve(16);
    last_held_snapshot_.reserve(16);
    pending_offs_.reserve(8);
}

void BasslineProcessor::setParams(const BasslineParams& params) noexcept {
    params_ = params;
    params_.root_key = static_cast<uint8_t>(params_.root_key % 12);
    params_.octave_shift = std::clamp(params_.octave_shift, -3, 2);
    params_.min_pitch = static_cast<uint8_t>(std::clamp<int>(params_.min_pitch, 12, 96));
    params_.max_pitch = static_cast<uint8_t>(std::clamp<int>(params_.max_pitch, 24, 108));
    if (params_.min_pitch > params_.max_pitch) {
        std::swap(params_.min_pitch, params_.max_pitch);
    }
    params_.density = std::clamp(params_.density, 0, 100);
    params_.octave_jump_pct = std::clamp(params_.octave_jump_pct, 0, 100);
    params_.approach_pct = std::clamp(params_.approach_pct, 0, 100);
    params_.ghost_pct = std::clamp(params_.ghost_pct, 0, 100);
    params_.slide_pct = std::clamp(params_.slide_pct, 0, 100);
    params_.gate_pct = std::clamp(params_.gate_pct, 15, 110);
    params_.swing_pct = std::clamp(params_.swing_pct, 50, 75);
    params_.base_velocity = static_cast<uint8_t>(std::clamp<int>(params_.base_velocity, 1, 127));
    params_.accent_boost = std::clamp(params_.accent_boost, 0, 40);
    for (size_t i = 0; i < 16; ++i) {
        params_.custom_modes[i] = static_cast<uint8_t>(std::min<uint8_t>(params_.custom_modes[i], 4));
        params_.custom_roles[i] = static_cast<uint8_t>(std::min<uint8_t>(params_.custom_roles[i], 5));
    }
}

std::unique_ptr<IMidiProcessor> BasslineProcessor::clone() const {
    auto copy = std::make_unique<BasslineProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

std::vector<ProcessorParamSpec> BasslineProcessor::modulatableParams() const {
    return {
        {"source", "Source", ParamControlKind::Combo, 0, 1, true, {"Preset", "Custom"}},
        {"preset", "Preset", ParamControlKind::Combo, 0, 7, true, bassPresetNamesVec()},
        {"follow_song_scale", "Follow Song Key/Scale", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"root_key", "Root Key", ParamControlKind::Combo, 0, 11, true, keyNamesVec()},
        {"scale", "Scale", ParamControlKind::Combo, 0, 8, true, scaleNamesVec()},
        {"octave_shift", "Octave Shift", ParamControlKind::Numeric, -3, 2, true, {}},
        {"min_pitch", "Pitch Range Min", ParamControlKind::Numeric, 12, 96, true, {}},
        {"max_pitch", "Pitch Range Max", ParamControlKind::Numeric, 24, 108, true, {}},
        {"density", "Density (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"octave_jump_pct", "Oct Jump (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"approach_pct", "Approach (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"ghost_pct", "Ghost (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"slide_pct", "Slide (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"gate_pct", "Gate (%)", ParamControlKind::Numeric, 15, 110, true, {}},
        {"swing_pct", "Swing (%)", ParamControlKind::Numeric, 50, 75, true, {}},
        {"base_velocity", "Velocity", ParamControlKind::Numeric, 1, 127, true, {}},
        {"accent_boost", "Accent Boost", ParamControlKind::Numeric, 0, 40, true, {}},
        {"random_seed", "Random Seed", ParamControlKind::Numeric, 0, 999999, true, {}},
    };
}

bool BasslineProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "source") {
        params_.source = static_cast<BassSource>(std::clamp(iv, 0, 1));
        return true;
    }
    if (param_id == "preset") {
        params_.preset = static_cast<BassPreset>(
            std::clamp(iv, 0, static_cast<int>(BassPreset::ElectronicaAcid303)));
        return true;
    }
    if (param_id == "follow_song_scale") {
        params_.follow_song_scale = (value >= 0.5);
        return true;
    }
    if (param_id == "root_key") {
        params_.root_key = static_cast<uint8_t>(std::clamp(iv, 0, 11));
        return true;
    }
    if (param_id == "scale") {
        params_.scale = static_cast<ScaleType>(std::clamp(iv, 0, static_cast<int>(ScaleType::Blues)));
        return true;
    }
    if (param_id == "octave_shift") {
        params_.octave_shift = std::clamp(iv, -3, 2);
        return true;
    }
    if (param_id == "min_pitch") {
        params_.min_pitch = static_cast<uint8_t>(std::clamp(iv, 12, 96));
        if (params_.max_pitch < params_.min_pitch) params_.max_pitch = params_.min_pitch;
        return true;
    }
    if (param_id == "max_pitch") {
        params_.max_pitch = static_cast<uint8_t>(std::clamp(iv, 24, 108));
        if (params_.max_pitch < params_.min_pitch) params_.min_pitch = params_.max_pitch;
        return true;
    }
    if (param_id == "density") {
        params_.density = std::clamp(iv, 0, 100);
        return true;
    }
    if (param_id == "octave_jump_pct") {
        params_.octave_jump_pct = std::clamp(iv, 0, 100);
        return true;
    }
    if (param_id == "approach_pct") {
        params_.approach_pct = std::clamp(iv, 0, 100);
        return true;
    }
    if (param_id == "ghost_pct") {
        params_.ghost_pct = std::clamp(iv, 0, 100);
        return true;
    }
    if (param_id == "slide_pct") {
        params_.slide_pct = std::clamp(iv, 0, 100);
        return true;
    }
    if (param_id == "gate_pct") {
        params_.gate_pct = std::clamp(iv, 15, 110);
        return true;
    }
    if (param_id == "swing_pct") {
        params_.swing_pct = std::clamp(iv, 50, 75);
        return true;
    }
    if (param_id == "base_velocity") {
        params_.base_velocity = static_cast<uint8_t>(std::clamp(iv, 1, 127));
        return true;
    }
    if (param_id == "accent_boost") {
        params_.accent_boost = std::clamp(iv, 0, 40);
        return true;
    }
    if (param_id == "random_seed") {
        params_.random_seed = static_cast<uint32_t>(std::clamp(iv, 0, 999999));
        return true;
    }
    return false;
}

std::array<BassPreviewStep, 16> BasslineProcessor::previewBarPattern(const BasslineParams& params,
                                                                     int64_t bar_idx) noexcept {
    std::array<BassPreviewStep, 16> out{};
    if (params.source == BassSource::Custom) {
        for (size_t i = 0; i < 16; ++i) {
            out[i].mode = static_cast<BassStepMode>(std::min<uint8_t>(params.custom_modes[i], 4));
            out[i].role = static_cast<BassStepRole>(std::min<uint8_t>(params.custom_roles[i], 5));
        }
        return out;
    }

    auto roll = [&](int step, uint32_t salt, int pct) noexcept {
        if (pct <= 0) return false;
        if (pct >= 100) return true;
        return static_cast<int>(bassHash(params.random_seed, bar_idx, step, salt) % 100u) < pct;
    };
    auto setStep = [&](int s, BassStepMode m, BassStepRole r) noexcept {
        if (s >= 0 && s < 16) {
            out[static_cast<size_t>(s)] = {m, r};
        }
    };

    const int dens = std::clamp(params.density, 0, 100);
    const int oct_p = std::clamp(params.octave_jump_pct, 0, 100);
    const int app_p = std::clamp(params.approach_pct, 0, 100);
    const int gho_p = std::clamp(params.ghost_pct, 0, 100);
    const int sld_p = std::clamp(params.slide_pct, 0, 100);

    switch (params.preset) {
        case BassPreset::JazzWalking: {
            setStep(0, BassStepMode::Normal, BassStepRole::Root);
            setStep(4, BassStepMode::Normal,
                    roll(4, 1, 60) ? BassStepRole::Third : BassStepRole::Fifth);
            if (dens >= 20) {
                setStep(8, BassStepMode::Normal,
                        roll(8, 2, 55) ? BassStepRole::Fifth : BassStepRole::Seventh);
            }
            if (dens >= 35) {
                const BassStepRole r12 = roll(12, 3, app_p)
                                             ? BassStepRole::Approach
                                             : (roll(12, 4, 50) ? BassStepRole::Fifth : BassStepRole::Third);
                setStep(12, roll(12, 5, 35) ? BassStepMode::Accent : BassStepMode::Normal, r12);
            }
            // Occasional swing skip pickups
            if (roll(6, 6, (gho_p + dens) / 3)) {
                setStep(6, BassStepMode::Ghost, BassStepRole::Root);
            }
            if (roll(14, 7, (dens + app_p) / 3)) {
                setStep(14, roll(14, 8, gho_p) ? BassStepMode::Ghost : BassStepMode::Normal,
                        roll(14, 9, app_p) ? BassStepRole::Approach : BassStepRole::Seventh);
            }
            break;
        }
        case BassPreset::JazzTwoFeel: {
            setStep(0, BassStepMode::Accent, BassStepRole::Root);
            if (dens >= 25) {
                setStep(8, BassStepMode::Normal,
                        roll(8, 10, 75) ? BassStepRole::Fifth : BassStepRole::Third);
            }
            if (roll(12, 11, (dens + app_p) / 2)) {
                setStep(12, BassStepMode::Normal,
                        roll(12, 12, app_p) ? BassStepRole::Approach : BassStepRole::Third);
            }
            if (roll(14, 13, gho_p / 2)) {
                setStep(14, BassStepMode::Ghost, BassStepRole::Approach);
            }
            break;
        }
        case BassPreset::CityPopOctave: {
            setStep(0, BassStepMode::Accent, BassStepRole::Root);
            if (dens >= 20) setStep(2, BassStepMode::Normal, roll(2, 20, oct_p) ? BassStepRole::Octave : BassStepRole::Root);
            if (roll(3, 21, (dens + oct_p) / 2)) setStep(3, BassStepMode::Normal, BassStepRole::Octave);
            if (dens >= 30) setStep(6, BassStepMode::Normal, BassStepRole::Fifth);
            if (roll(7, 22, (dens + oct_p) / 2)) setStep(7, roll(7, 23, sld_p) ? BassStepMode::Slide : BassStepMode::Normal, BassStepRole::Octave);
            setStep(8, BassStepMode::Normal, BassStepRole::Root);
            if (roll(10, 24, oct_p)) setStep(10, BassStepMode::Normal, BassStepRole::Octave);
            if (roll(11, 25, dens)) setStep(11, BassStepMode::Normal, roll(11, 26, 45) ? BassStepRole::Seventh : BassStepRole::Fifth);
            if (roll(14, 27, (dens + app_p) / 2)) {
                setStep(14, roll(14, 28, sld_p) ? BassStepMode::Slide : BassStepMode::Accent,
                        roll(14, 29, app_p) ? BassStepRole::Approach : BassStepRole::Fifth);
            }
            if (roll(15, 30, gho_p)) setStep(15, BassStepMode::Ghost, BassStepRole::Octave);
            break;
        }
        case BassPreset::CityPopDisco: {
            for (int s = 0; s < 16; s += 2) {
                const bool off = ((s / 2) % 2 == 1);
                if (s == 0) {
                    setStep(s, BassStepMode::Accent, BassStepRole::Root);
                } else if (dens >= (off ? 20 : 35)) {
                    const BassStepRole r = off ? (roll(s, 40, oct_p + 35) ? BassStepRole::Octave : BassStepRole::Fifth)
                                               : BassStepRole::Root;
                    BassStepMode m = off ? BassStepMode::Normal : BassStepMode::Accent;
                    if (s == 14 && roll(s, 41, app_p)) {
                        m = roll(s, 42, sld_p) ? BassStepMode::Slide : BassStepMode::Normal;
                    }
                    setStep(s, m, (s == 14 && roll(s, 43, app_p)) ? BassStepRole::Approach : r);
                }
            }
            if (roll(7, 44, dens / 2)) setStep(7, BassStepMode::Ghost, BassStepRole::Seventh);
            if (roll(13, 45, dens / 2)) setStep(13, BassStepMode::Normal, BassStepRole::Fifth);
            if (roll(15, 46, (dens + app_p) / 2)) setStep(15, BassStepMode::Normal, BassStepRole::Approach);
            break;
        }
        case BassPreset::Funk16thGhost: {
            setStep(0, BassStepMode::Accent, BassStepRole::Root);  // On the One
            if (roll(1, 50, gho_p)) setStep(1, BassStepMode::Ghost, BassStepRole::Root);
            if (dens >= 25) setStep(3, BassStepMode::Normal, roll(3, 51, oct_p) ? BassStepRole::Octave : BassStepRole::Seventh);
            if (roll(5, 52, gho_p)) setStep(5, BassStepMode::Ghost, BassStepRole::Root);
            if (dens >= 35) setStep(6, BassStepMode::Normal, BassStepRole::Fifth);
            if (roll(7, 53, gho_p)) setStep(7, BassStepMode::Ghost, BassStepRole::Third);
            if (roll(9, 54, gho_p + 15)) setStep(9, BassStepMode::Ghost, BassStepRole::Root);
            if (dens >= 20) setStep(10, BassStepMode::Accent, roll(10, 55, oct_p) ? BassStepRole::Octave : BassStepRole::Root);
            if (roll(13, 56, gho_p)) setStep(13, BassStepMode::Ghost, BassStepRole::Fifth);
            if (dens >= 40) {
                setStep(14, roll(14, 57, sld_p) ? BassStepMode::Slide : BassStepMode::Normal,
                        roll(14, 58, app_p) ? BassStepRole::Approach : BassStepRole::Seventh);
            }
            if (roll(15, 59, gho_p / 2)) setStep(15, BassStepMode::Ghost, BassStepRole::Approach);
            break;
        }
        case BassPreset::FunkSlapPop: {
            setStep(0, BassStepMode::Accent, BassStepRole::Root);
            if (roll(2, 60, gho_p)) setStep(2, BassStepMode::Ghost, BassStepRole::Root);
            if (dens >= 25) setStep(3, BassStepMode::Accent, BassStepRole::Octave);
            if (roll(5, 61, gho_p + 10)) setStep(5, BassStepMode::Ghost, BassStepRole::Root);
            if (dens >= 30) setStep(6, BassStepMode::Normal, BassStepRole::Root);
            if (roll(7, 62, (dens + oct_p) / 2)) setStep(7, BassStepMode::Accent, BassStepRole::Octave);
            if (roll(9, 63, gho_p)) setStep(9, BassStepMode::Ghost, BassStepRole::Root);
            if (dens >= 25) setStep(10, BassStepMode::Normal, BassStepRole::Root);
            if (roll(11, 64, oct_p)) setStep(11, BassStepMode::Normal, BassStepRole::Seventh);
            if (dens >= 45) setStep(14, BassStepMode::Accent, roll(14, 65, oct_p) ? BassStepRole::Octave : BassStepRole::Fifth);
            if (roll(15, 66, (app_p + dens) / 3)) setStep(15, BassStepMode::Normal, BassStepRole::Approach);
            break;
        }
        case BassPreset::ElectronicaRolling16: {
            for (int s = 0; s < 16; ++s) {
                const bool down = (s % 4 == 0);
                const bool off8 = (s % 4 == 2);
                const bool keep = down || (off8 && dens >= 20) || (!down && !off8 && roll(s, 70, dens));
                if (!keep) continue;
                BassStepMode m = down ? BassStepMode::Accent
                                      : (off8 ? BassStepMode::Normal : (roll(s, 71, gho_p / 2) ? BassStepMode::Ghost : BassStepMode::Normal));
                if (!down && roll(s, 72, sld_p / 2)) {
                    m = BassStepMode::Slide;
                }
                const BassStepRole r = (off8 && roll(s, 73, oct_p))
                                           ? BassStepRole::Octave
                                           : (s == 15 && roll(s, 74, app_p) ? BassStepRole::Approach : BassStepRole::Root);
                setStep(s, m, r);
            }
            break;
        }
        case BassPreset::ElectronicaAcid303: {
            static constexpr std::array<int, 8> kAcidSteps = {0, 2, 3, 6, 7, 10, 12, 14};
            for (int idx = 0; idx < 8; ++idx) {
                const int s = kAcidSteps[static_cast<size_t>(idx)];
                if (s != 0 && !roll(s, 80, std::max(30, dens))) continue;
                BassStepMode m = BassStepMode::Normal;
                if (s == 0 || s == 3 || s == 10 || s == 12) {
                    m = BassStepMode::Accent;
                }
                if ((s == 2 || s == 7 || s == 14) && sld_p > 0 && roll(s, 81, std::max(45, sld_p))) {
                    m = BassStepMode::Slide;
                }
                BassStepRole r = BassStepRole::Root;
                if (s == 3 || s == 10 || s == 14) {
                    if (roll(s, 82, oct_p + 25)) r = BassStepRole::Octave;
                    else if (roll(s, 83, 50)) r = BassStepRole::Seventh;
                } else if (s == 6 || s == 12) {
                    if (roll(s, 84, 55)) r = BassStepRole::Fifth;
                    else if (roll(s, 85, 45)) r = BassStepRole::Third;
                } else if (s == 7 && roll(s, 86, app_p)) {
                    r = BassStepRole::Approach;
                }
                setStep(s, m, r);
            }
            if (roll(11, 87, sld_p / 2)) setStep(11, BassStepMode::Slide, BassStepRole::Octave);
            if (roll(15, 88, dens / 2)) setStep(15, BassStepMode::Ghost, BassStepRole::Approach);
            break;
        }
    }
    return out;
}

Tick BasslineProcessor::swingOffsetForStep(int step_idx) const noexcept {
    const int sw = std::clamp(params_.swing_pct, 50, 75);
    if (sw <= 50) return 0;
    if (bassPresetUsesEighthSwing(params_)) {
        if ((step_idx % 4) == 2) {
            constexpr Tick kEighthTicks = kPPQ / 2;
            const Tick raw = ((sw - 50) * kEighthTicks) / 50;
            return std::clamp<Tick>(raw, 0, kEighthTicks - 10);
        }
        return 0;
    }
    if ((step_idx % 2) == 1) {
        constexpr Tick kSixteenthTicks = kPPQ / 4;
        const Tick raw = ((sw - 50) * kSixteenthTicks) / 50;
        return std::clamp<Tick>(raw, 0, kSixteenthTicks - 10);
    }
    return 0;
}

uint8_t BasslineProcessor::resolvePitch(const std::vector<HeldNote>& chord,
                                        BassStepRole role,
                                        int64_t bar_idx,
                                        int step_idx,
                                        const ProcessorContext& ctx) const noexcept {
    if (chord.empty()) {
        return params_.min_pitch;
    }
    const int in_root = chord.front().pitch;
    const uint8_t in_root_pc = static_cast<uint8_t>(in_root % 12);
    const int base_root = foldPitchIntoRange(in_root + params_.octave_shift * 12,
                                             params_.min_pitch,
                                             params_.max_pitch);

    const uint8_t key_pc = params_.follow_song_scale ? (ctx.root_key % 12) : (params_.root_key % 12);
    const ScaleType eff_scale = params_.follow_song_scale ? ctx.scale : params_.scale;

    auto findChordInterval = [&](int iv_a, int iv_b, int iv_c) -> int {
        if (chord.size() < 2) return -1;
        for (size_t i = 1; i < chord.size(); ++i) {
            const int iv = (static_cast<int>(chord[i].pitch) - in_root + 120) % 12;
            if (iv == iv_a || iv == iv_b || iv == iv_c) {
                return iv;
            }
        }
        return -1;
    };

    int target = base_root;
    switch (role) {
        case BassStepRole::Root:
            target = base_root;
            break;
        case BassStepRole::Octave:
            target = (base_root + 12 <= params_.max_pitch) ? (base_root + 12) : base_root;
            break;
        case BassStepRole::Third: {
            int iv = findChordInterval(3, 4, -1);
            if (iv < 0) iv = scaleDegreeOffsetSemitones(in_root_pc, key_pc, eff_scale, 2);
            target = foldPitchIntoRange(base_root + iv, params_.min_pitch, params_.max_pitch);
            break;
        }
        case BassStepRole::Fifth: {
            int iv = findChordInterval(7, 6, 8);
            if (iv < 0) iv = scaleDegreeOffsetSemitones(in_root_pc, key_pc, eff_scale, 4);
            target = foldPitchIntoRange(base_root + iv, params_.min_pitch, params_.max_pitch);
            break;
        }
        case BassStepRole::Seventh: {
            int iv = findChordInterval(10, 11, 9);
            if (iv < 0) iv = scaleDegreeOffsetSemitones(in_root_pc, key_pc, eff_scale, 6);
            target = foldPitchIntoRange(base_root + iv, params_.min_pitch, params_.max_pitch);
            break;
        }
        case BassStepRole::Approach: {
            // Causal chromatic approach (Option 1: deterministic without future lookahead)
            const uint32_t h = bassHash(params_.random_seed, bar_idx, step_idx, 97u) % 3u;
            const int offset = (h == 0u) ? -1 : ((h == 1u) ? 1 : 4);
            target = foldPitchIntoRange(base_root + offset, params_.min_pitch, params_.max_pitch);
            break;
        }
    }
    return static_cast<uint8_t>(std::clamp(target, 0, 127));
}

void BasslineProcessor::flushDueOffs(Tick before_tick, std::vector<TimedMidiMessage>& out) {
    size_t keep = 0;
    for (size_t i = 0; i < pending_offs_.size(); ++i) {
        const auto& po = pending_offs_[i];
        if (po.due_tick <= before_tick) {
            out.push_back({po.due_tick, MidiMessage::noteOff(po.channel, po.pitch, 0)});
            if (sounding_active_ && sounding_ch_ == po.channel && sounding_pitch_ == po.pitch) {
                sounding_active_ = false;
                prev_was_slide_ = false;
            }
        } else {
            pending_offs_[keep++] = po;
        }
    }
    pending_offs_.resize(keep);
}

void BasslineProcessor::flushAllOffs(Tick tick, std::vector<TimedMidiMessage>& out) {
    for (const auto& po : pending_offs_) {
        out.push_back({tick, MidiMessage::noteOff(po.channel, po.pitch, 0)});
    }
    pending_offs_.clear();
    if (sounding_active_) {
        sounding_active_ = false;
    }
    prev_was_slide_ = false;
}

Tick BasslineProcessor::nextEventTick(Tick after_tick, const ProcessorContext&) const noexcept {
    if (!enabled_) return -1;
    Tick earliest = -1;
    for (const auto& po : pending_offs_) {
        if (po.due_tick > after_tick && (earliest < 0 || po.due_tick < earliest)) {
            earliest = po.due_tick;
        }
    }
    const bool has_source = !held_notes_.empty() ||
                            (!last_held_snapshot_.empty() && params_.swing_pct > 50);
    if (!has_source) {
        return earliest;
    }
    constexpr Tick kBarTicks = kPPQ * 4;
    constexpr Tick kStepTicks = kPPQ / 4;
    const Tick safe_after = std::max<Tick>(-1, after_tick);
    const int64_t start_bar = std::max<int64_t>(0, safe_after / kBarTicks);
    for (int64_t b = start_bar; b <= start_bar + 1; ++b) {
        for (int s = 0; s < 16; ++s) {
            const Tick raw_t = b * kBarTicks + static_cast<Tick>(s) * kStepTicks;
            const Tick sw_t = raw_t + swingOffsetForStep(s);
            if (sw_t > after_tick && (earliest < 0 || sw_t < earliest)) {
                if (!held_notes_.empty() ||
                    (!last_held_snapshot_.empty() && raw_t < last_release_tick_ && sw_t >= last_release_tick_)) {
                    earliest = sw_t;
                }
            }
        }
    }
    return earliest;
}

void BasslineProcessor::processInput(const MidiMessage& msg,
                                     Tick tick,
                                     const ProcessorContext&,
                                     std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }
    if (isNoteOnMsg(msg)) {
        const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(msg.data1 & 0x7F);
        const uint8_t vel = msg.data2;
        bool updated = false;
        for (auto& hn : held_notes_) {
            if (hn.channel == ch && hn.pitch == pitch) {
                hn.velocity = vel;
                updated = true;
                break;
            }
        }
        if (!updated) {
            held_notes_.push_back({ch, pitch, vel});
        }
        std::sort(held_notes_.begin(), held_notes_.end(), [](const HeldNote& a, const HeldNote& b) {
            if (a.pitch != b.pitch) return a.pitch < b.pitch;
            return a.channel < b.channel;
        });
        return;
    }
    if (isNoteOffMsg(msg)) {
        const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(msg.data1 & 0x7F);
        const bool was_nonempty = !held_notes_.empty();
        std::vector<HeldNote> prev_copy;
        if (was_nonempty && held_notes_.size() == 1 &&
            held_notes_.front().channel == ch && held_notes_.front().pitch == pitch) {
            prev_copy = held_notes_;
        }
        held_notes_.erase(
            std::remove_if(held_notes_.begin(), held_notes_.end(),
                           [ch, pitch](const HeldNote& hn) {
                               return hn.channel == ch && hn.pitch == pitch;
                           }),
            held_notes_.end());
        if (was_nonempty && held_notes_.empty()) {
            last_held_snapshot_ = std::move(prev_copy);
            last_release_tick_ = tick;
        }
        return;
    }
    out.push_back({tick, msg});
}

void BasslineProcessor::advance(Tick from_tick,
                                Tick to_tick,
                                const ProcessorContext& ctx,
                                std::vector<TimedMidiMessage>& out) {
    if (!enabled_ || to_tick <= from_tick) {
        return;
    }
    constexpr Tick kBarTicks = kPPQ * 4;
    constexpr Tick kStepTicks = kPPQ / 4;

    const int64_t b_start = std::max<int64_t>(0, (from_tick / kBarTicks) - 1);
    const int64_t b_end = std::max<int64_t>(b_start, to_tick / kBarTicks + 1);

    for (int64_t b = b_start; b <= b_end; ++b) {
        const auto pattern = previewBarPattern(params_, b);
        for (int s = 0; s < 16; ++s) {
            const int64_t abs_step = b * 16 + s;
            if (abs_step <= last_triggered_abs_step_) {
                continue;
            }
            const Tick raw_t = b * kBarTicks + static_cast<Tick>(s) * kStepTicks;
            const Tick sw_t = raw_t + swingOffsetForStep(s);
            if (sw_t < from_tick || sw_t >= to_tick) {
                continue;
            }
            flushDueOffs(sw_t, out);

            const std::vector<HeldNote>* active_chord = nullptr;
            if (!held_notes_.empty()) {
                active_chord = &held_notes_;
            } else if (!last_held_snapshot_.empty() &&
                       raw_t < last_release_tick_ && sw_t >= last_release_tick_) {
                active_chord = &last_held_snapshot_;
            }
            if (!active_chord) {
                continue;
            }

            const BassPreviewStep st = pattern[static_cast<size_t>(s)];
            if (st.mode == BassStepMode::Off) {
                continue;
            }
            last_triggered_abs_step_ = abs_step;

            const uint8_t out_ch = active_chord->front().channel;
            const uint8_t pitch = resolvePitch(*active_chord, st.role, b, s, ctx);
            int vel = static_cast<int>(params_.base_velocity);
            if (st.mode == BassStepMode::Ghost) {
                vel = static_cast<int>(std::llround(vel * 0.42));
            } else if (st.mode == BassStepMode::Accent || st.mode == BassStepMode::Slide) {
                vel += (st.mode == BassStepMode::Accent) ? params_.accent_boost : (params_.accent_boost / 2);
            }
            const uint8_t out_vel = static_cast<uint8_t>(std::clamp(vel, 1, 127));

            const bool is_slide = (st.mode == BassStepMode::Slide);
            const bool overlap_prev = prev_was_slide_ && sounding_active_ && sounding_pitch_ != pitch;
            if (overlap_prev) {
                // Emit new pitch first, delay previous pitch NoteOff for true legato slide.
                out.push_back({sw_t, MidiMessage::noteOn(out_ch, pitch, out_vel)});
                for (auto& po : pending_offs_) {
                    if (po.channel == sounding_ch_ && po.pitch == sounding_pitch_) {
                        po.due_tick = sw_t + 20;
                    }
                }
            } else {
                flushAllOffs(sw_t, out);
                out.push_back({sw_t, MidiMessage::noteOn(out_ch, pitch, out_vel)});
            }

            Tick dur = 0;
            if (is_slide) {
                dur = kStepTicks + 24;
            } else if (st.mode == BassStepMode::Ghost) {
                const int ghost_gate = std::min(params_.gate_pct, 40);
                dur = std::max<Tick>(1, (kStepTicks * ghost_gate) / 100);
            } else {
                dur = std::max<Tick>(1, (kStepTicks * params_.gate_pct) / 100);
            }
            pending_offs_.push_back({sw_t + dur, out_ch, pitch});
            sounding_active_ = true;
            sounding_ch_ = out_ch;
            sounding_pitch_ = pitch;
            prev_was_slide_ = is_slide;
        }
    }

    flushDueOffs(to_tick - 1, out);
}

void BasslineProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    held_notes_.clear();
    last_held_snapshot_.clear();
    last_release_tick_ = -1;
    last_triggered_abs_step_ = -1;
    flushAllOffs(tick, out);
}

// ===========================================================================
// RhythmCompProcessor (Syncopated Comping, Trance Gate, Strum, Tie Sustain)
// ===========================================================================
namespace {

uint32_t rhythmHash(uint32_t seed, int64_t bar_idx, int step_idx, uint32_t salt) noexcept {
    uint64_t x = static_cast<uint64_t>(seed) ^
                 (static_cast<uint64_t>(bar_idx) * 0xA24BAED4963EE407ULL) ^
                 (static_cast<uint64_t>(step_idx + 1) * 0x9FB21C651E98DF25ULL) ^
                 (static_cast<uint64_t>(salt + 29u) * 0xD1B54A32D192ED03ULL);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    x = x ^ (x >> 31);
    return static_cast<uint32_t>(x & 0xFFFFFFFFu);
}

int rhythmStepsForFeel(RhythmTimeFeel feel) noexcept {
    switch (feel) {
        case RhythmTimeFeel::Sixteenth16: return 16;
        case RhythmTimeFeel::Triplet12:   return 12;
        case RhythmTimeFeel::Eighth8:     return 8;
    }
    return 16;
}

}  // namespace

RhythmCompProcessor::RhythmCompProcessor(RhythmCompParams params) {
    setParams(params);
    held_notes_.reserve(16);
    last_held_snapshot_.reserve(16);
    pending_ons_.reserve(32);
    pending_offs_.reserve(32);
    active_voices_.reserve(32);
}

void RhythmCompProcessor::setParams(const RhythmCompParams& params) noexcept {
    params_ = params;
    params_.density = std::clamp(params_.density, 0, 100);
    params_.gate_pct = std::clamp(params_.gate_pct, 15, 100);
    params_.ghost_vel_pct = std::clamp(params_.ghost_vel_pct, 20, 70);
    params_.accent_boost = std::clamp(params_.accent_boost, 0, 40);
    params_.strum_ticks = std::clamp<Tick>(params_.strum_ticks, 0, 120);
    params_.swing_pct = std::clamp(params_.swing_pct, 50, 75);
    for (size_t i = 0; i < 16; ++i) {
        params_.custom_steps[i] = static_cast<uint8_t>(std::min<uint8_t>(params_.custom_steps[i], 4));
    }
}

std::unique_ptr<IMidiProcessor> RhythmCompProcessor::clone() const {
    auto copy = std::make_unique<RhythmCompProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

std::vector<ProcessorParamSpec> RhythmCompProcessor::modulatableParams() const {
    return {
        {"source", "Source", ParamControlKind::Combo, 0, 1, true, {"Preset", "Custom"}},
        {"preset", "Preset", ParamControlKind::Combo, 0, 7, true, rhythmPresetNamesVec()},
        {"time_feel", "Time Feel", ParamControlKind::Combo, 0, 2, true, rhythmTimeFeelNamesVec()},
        {"voicing_split", "Voicing Split", ParamControlKind::Combo, 0, 2, true, rhythmVoicingSplitNamesVec()},
        {"strum_mode", "Strum Mode", ParamControlKind::Combo, 0, 3, true, rhythmStrumModeNamesVec()},
        {"strum_ticks", "Strum Delay (t)", ParamControlKind::Numeric, 0, 120, true, {}},
        {"density", "Density (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"gate_pct", "Gate (%)", ParamControlKind::Numeric, 15, 100, true, {}},
        {"ghost_vel_pct", "Ghost Vel (%)", ParamControlKind::Numeric, 20, 70, true, {}},
        {"accent_boost", "Accent Boost", ParamControlKind::Numeric, 0, 40, true, {}},
        {"swing_pct", "Swing (%)", ParamControlKind::Numeric, 50, 75, true, {}},
        {"random_seed", "Random Seed", ParamControlKind::Numeric, 0, 999999, true, {}},
    };
}

bool RhythmCompProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "source") {
        params_.source = static_cast<RhythmSource>(std::clamp(iv, 0, 1));
        return true;
    }
    if (param_id == "preset") {
        params_.preset = static_cast<RhythmPreset>(
            std::clamp(iv, 0, static_cast<int>(RhythmPreset::ElectronicaHouseStab)));
        return true;
    }
    if (param_id == "time_feel") {
        params_.time_feel = static_cast<RhythmTimeFeel>(std::clamp(iv, 0, 2));
        return true;
    }
    if (param_id == "voicing_split") {
        params_.voicing_split = static_cast<RhythmVoicingSplit>(std::clamp(iv, 0, 2));
        return true;
    }
    if (param_id == "strum_mode") {
        params_.strum_mode = static_cast<RhythmStrumMode>(std::clamp(iv, 0, 3));
        return true;
    }
    if (param_id == "strum_ticks") {
        params_.strum_ticks = std::clamp<Tick>(iv, 0, 120);
        return true;
    }
    if (param_id == "density") {
        params_.density = std::clamp(iv, 0, 100);
        return true;
    }
    if (param_id == "gate_pct") {
        params_.gate_pct = std::clamp(iv, 15, 100);
        return true;
    }
    if (param_id == "ghost_vel_pct") {
        params_.ghost_vel_pct = std::clamp(iv, 20, 70);
        return true;
    }
    if (param_id == "accent_boost") {
        params_.accent_boost = std::clamp(iv, 0, 40);
        return true;
    }
    if (param_id == "swing_pct") {
        params_.swing_pct = std::clamp(iv, 50, 75);
        return true;
    }
    if (param_id == "random_seed") {
        params_.random_seed = static_cast<uint32_t>(std::clamp(iv, 0, 999999));
        return true;
    }
    return false;
}

int RhythmCompProcessor::stepsPerBar() const noexcept {
    return rhythmStepsForFeel(params_.time_feel);
}

Tick RhythmCompProcessor::stepTicks() const noexcept {
    const int steps = std::max(1, stepsPerBar());
    return (kPPQ * 4) / steps;
}

Tick RhythmCompProcessor::swingOffsetForStep(int step_idx) const noexcept {
    const int sw = std::clamp(params_.swing_pct, 50, 75);
    if (sw <= 50 || params_.time_feel == RhythmTimeFeel::Triplet12) {
        return 0;
    }
    if ((step_idx % 2) == 1) {
        const Tick st = stepTicks();
        const Tick raw = ((sw - 50) * st) / 50;
        return std::clamp<Tick>(raw, 0, st - 10);
    }
    return 0;
}

std::array<RhythmStepMode, 16> RhythmCompProcessor::previewBarPattern(const RhythmCompParams& params,
                                                                      int64_t bar_idx) noexcept {
    std::array<RhythmStepMode, 16> out{};
    const int steps = rhythmStepsForFeel(params.time_feel);
    if (params.source == RhythmSource::Custom) {
        for (int i = 0; i < steps; ++i) {
            out[static_cast<size_t>(i)] =
                static_cast<RhythmStepMode>(std::min<uint8_t>(params.custom_steps[static_cast<size_t>(i)], 4));
        }
        return out;
    }

    auto roll = [&](int step, uint32_t salt, int pct) noexcept {
        if (pct <= 0) return false;
        if (pct >= 100) return true;
        return static_cast<int>(rhythmHash(params.random_seed, bar_idx, step, salt) % 100u) < pct;
    };
    auto set16 = [&](int s16, RhythmStepMode m) noexcept {
        if (steps == 16) {
            if (s16 >= 0 && s16 < 16) out[static_cast<size_t>(s16)] = m;
        } else {
            const int mapped = (s16 * steps + 8) / 16;
            if (mapped >= 0 && mapped < steps) {
                const auto cur = out[static_cast<size_t>(mapped)];
                if (cur == RhythmStepMode::Off || cur == RhythmStepMode::Tie) {
                    out[static_cast<size_t>(mapped)] = m;
                }
            }
        }
    };

    const int dens = std::clamp(params.density, 0, 100);
    switch (params.preset) {
        case RhythmPreset::JazzCharleston:
            set16(0, RhythmStepMode::Accent);
            set16(1, RhythmStepMode::Tie);
            set16(2, RhythmStepMode::Tie);
            if (dens >= 20) {
                set16(6, RhythmStepMode::Normal);
                set16(7, RhythmStepMode::Tie);
            }
            if (roll(12, 1, dens / 2)) set16(12, RhythmStepMode::Ghost);
            if (roll(14, 2, dens / 2)) set16(14, RhythmStepMode::Normal);
            break;
        case RhythmPreset::JazzSyncComp:
            if (roll(0, 10, 45)) set16(0, RhythmStepMode::Normal);
            else set16(2, RhythmStepMode::Normal);
            set16(6, RhythmStepMode::Accent);
            set16(7, RhythmStepMode::Tie);
            if (roll(10, 11, dens / 2)) set16(10, RhythmStepMode::Ghost);
            if (dens >= 30) set16(14, RhythmStepMode::Normal);
            if (roll(15, 12, dens / 3)) set16(15, RhythmStepMode::Ghost);
            break;
        case RhythmPreset::CityPopEP:
            set16(0, RhythmStepMode::Accent);
            set16(1, RhythmStepMode::Tie);
            set16(2, RhythmStepMode::Tie);
            if (dens >= 25) set16(3, RhythmStepMode::Normal);
            if (dens >= 50) set16(6, RhythmStepMode::Ghost);
            set16(8, RhythmStepMode::Normal);
            set16(9, RhythmStepMode::Tie);
            if (dens >= 35) set16(11, RhythmStepMode::Normal);
            if (dens >= 20) {
                set16(14, RhythmStepMode::Accent);
                set16(15, RhythmStepMode::Tie);
            }
            break;
        case RhythmPreset::CityPopBrassStab:
            set16(0, RhythmStepMode::Accent);
            if (dens >= 30) set16(3, RhythmStepMode::Normal);
            set16(6, RhythmStepMode::Accent);
            if (dens >= 40) set16(11, RhythmStepMode::Normal);
            if (dens >= 20) set16(14, RhythmStepMode::Accent);
            break;
        case RhythmPreset::FunkGuitar16th:
            set16(0, RhythmStepMode::Accent);
            if (dens >= 35) set16(2, RhythmStepMode::Ghost);
            set16(3, RhythmStepMode::Normal);
            if (dens >= 45) set16(4, RhythmStepMode::Ghost);
            set16(6, RhythmStepMode::Accent);
            if (dens >= 30) set16(8, RhythmStepMode::Ghost);
            if (dens >= 25) set16(9, RhythmStepMode::Normal);
            if (dens >= 50) set16(10, RhythmStepMode::Ghost);
            set16(12, RhythmStepMode::Accent);
            if (dens >= 40) set16(14, RhythmStepMode::Ghost);
            if (dens >= 60) set16(15, RhythmStepMode::Normal);
            break;
        case RhythmPreset::FunkClavinet:
            set16(0, RhythmStepMode::Accent);
            if (dens >= 25) set16(3, RhythmStepMode::Normal);
            if (dens >= 50) set16(5, RhythmStepMode::Ghost);
            set16(6, RhythmStepMode::Accent);
            if (dens >= 30) set16(10, RhythmStepMode::Normal);
            if (dens >= 55) set16(12, RhythmStepMode::Ghost);
            if (dens >= 20) set16(14, RhythmStepMode::Accent);
            break;
        case RhythmPreset::ElectronicaTranceGate:
            set16(0, RhythmStepMode::Accent);
            if (dens >= 25) set16(1, RhythmStepMode::Normal);
            if (dens >= 35) set16(3, RhythmStepMode::Normal);
            set16(4, RhythmStepMode::Accent);
            set16(5, RhythmStepMode::Tie);
            if (dens >= 30) set16(6, RhythmStepMode::Normal);
            set16(8, RhythmStepMode::Accent);
            if (dens >= 25) set16(9, RhythmStepMode::Normal);
            if (dens >= 45) set16(10, RhythmStepMode::Normal);
            set16(12, RhythmStepMode::Accent);
            set16(13, RhythmStepMode::Tie);
            if (dens >= 30) set16(14, RhythmStepMode::Normal);
            if (dens >= 65) set16(15, RhythmStepMode::Ghost);
            break;
        case RhythmPreset::ElectronicaHouseStab:
            set16(0, RhythmStepMode::Accent);
            if (dens >= 25) set16(3, RhythmStepMode::Normal);
            set16(6, RhythmStepMode::Accent);
            if (dens >= 35) {
                set16(10, RhythmStepMode::Normal);
                set16(11, RhythmStepMode::Tie);
            }
            if (dens >= 20) set16(14, RhythmStepMode::Normal);
            break;
    }
    return out;
}

void RhythmCompProcessor::flushDueOffs(Tick before_tick, std::vector<TimedMidiMessage>& out) {
    size_t keep = 0;
    for (size_t i = 0; i < pending_offs_.size(); ++i) {
        const auto& po = pending_offs_[i];
        if (po.due_tick <= before_tick) {
            out.push_back({po.due_tick, MidiMessage::noteOff(po.channel, po.pitch, 0)});
            active_voices_.erase(
                std::remove_if(active_voices_.begin(), active_voices_.end(),
                               [&](const ActiveVoice& av) {
                                   return av.channel == po.channel && av.pitch == po.pitch;
                               }),
                active_voices_.end());
        } else {
            pending_offs_[keep++] = po;
        }
    }
    pending_offs_.resize(keep);
}

void RhythmCompProcessor::flushAllVoices(Tick tick, std::vector<TimedMidiMessage>& out) {
    pending_ons_.clear();
    pending_offs_.clear();
    for (const auto& av : active_voices_) {
        out.push_back({tick, MidiMessage::noteOff(av.channel, av.pitch, 0)});
    }
    active_voices_.clear();
}

Tick RhythmCompProcessor::nextEventTick(Tick after_tick, const ProcessorContext&) const noexcept {
    if (!enabled_) return -1;
    Tick earliest = -1;
    for (const auto& po : pending_offs_) {
        if (po.due_tick > after_tick && (earliest < 0 || po.due_tick < earliest)) {
            earliest = po.due_tick;
        }
    }
    for (const auto& pn : pending_ons_) {
        if (pn.due_tick > after_tick && (earliest < 0 || pn.due_tick < earliest)) {
            earliest = pn.due_tick;
        }
    }
    const bool has_source = !held_notes_.empty() ||
                            (!last_held_snapshot_.empty() && params_.swing_pct > 50);
    if (!has_source) {
        return earliest;
    }
    constexpr Tick kBarTicks = kPPQ * 4;
    const int steps = stepsPerBar();
    const Tick st = stepTicks();
    const Tick safe_after = std::max<Tick>(-1, after_tick);
    const int64_t start_bar = std::max<int64_t>(0, safe_after / kBarTicks);
    for (int64_t b = start_bar; b <= start_bar + 1; ++b) {
        for (int s = 0; s < steps; ++s) {
            const Tick raw_t = b * kBarTicks + static_cast<Tick>(s) * st;
            const Tick sw_t = raw_t + swingOffsetForStep(s);
            if (sw_t > after_tick && (earliest < 0 || sw_t < earliest)) {
                if (!held_notes_.empty() ||
                    (!last_held_snapshot_.empty() && raw_t < last_release_tick_ && sw_t >= last_release_tick_)) {
                    earliest = sw_t;
                }
            }
        }
    }
    return earliest;
}

void RhythmCompProcessor::processInput(const MidiMessage& msg,
                                       Tick tick,
                                       const ProcessorContext&,
                                       std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }
    if (isNoteOnMsg(msg)) {
        const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(msg.data1 & 0x7F);
        const uint8_t vel = msg.data2;
        bool updated = false;
        for (auto& hn : held_notes_) {
            if (hn.channel == ch && hn.pitch == pitch) {
                hn.velocity = vel;
                updated = true;
                break;
            }
        }
        if (!updated) {
            held_notes_.push_back({ch, pitch, vel});
        }
        std::sort(held_notes_.begin(), held_notes_.end(), [](const HeldNote& a, const HeldNote& b) {
            if (a.pitch != b.pitch) return a.pitch < b.pitch;
            return a.channel < b.channel;
        });
        return;
    }
    if (isNoteOffMsg(msg)) {
        const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(msg.data1 & 0x7F);
        const bool was_nonempty = !held_notes_.empty();
        std::vector<HeldNote> prev_copy;
        if (was_nonempty && held_notes_.size() == 1 &&
            held_notes_.front().channel == ch && held_notes_.front().pitch == pitch) {
            prev_copy = held_notes_;
        }
        held_notes_.erase(
            std::remove_if(held_notes_.begin(), held_notes_.end(),
                           [ch, pitch](const HeldNote& hn) {
                               return hn.channel == ch && hn.pitch == pitch;
                           }),
            held_notes_.end());
        if (was_nonempty && held_notes_.empty()) {
            last_held_snapshot_ = std::move(prev_copy);
            last_release_tick_ = tick;
        }
        return;
    }
    out.push_back({tick, msg});
}

void RhythmCompProcessor::advance(Tick from_tick,
                                  Tick to_tick,
                                  const ProcessorContext&,
                                  std::vector<TimedMidiMessage>& out) {
    if (!enabled_ || to_tick <= from_tick) {
        return;
    }
    constexpr Tick kBarTicks = kPPQ * 4;
    const int steps = stepsPerBar();
    const Tick st = stepTicks();

    auto flushDueStrums = [&](Tick upto_tick) {
        size_t keep = 0;
        for (size_t i = 0; i < pending_ons_.size(); ++i) {
            const auto& pn = pending_ons_[i];
            if (pn.due_tick <= upto_tick) {
                out.push_back({pn.due_tick, MidiMessage::noteOn(pn.channel, pn.pitch, pn.velocity)});
                active_voices_.push_back({pn.channel, pn.pitch});
                pending_offs_.push_back({pn.off_tick, pn.channel, pn.pitch});
            } else {
                pending_ons_[keep++] = pn;
            }
        }
        pending_ons_.resize(keep);
    };

    const int64_t b_start = std::max<int64_t>(0, (from_tick / kBarTicks) - 1);
    const int64_t b_end = std::max<int64_t>(b_start, to_tick / kBarTicks + 1);

    for (int64_t b = b_start; b <= b_end; ++b) {
        const auto pattern = previewBarPattern(params_, b);
        for (int s = 0; s < steps; ++s) {
            const int64_t abs_step = b * steps + s;
            if (abs_step <= last_triggered_abs_step_) {
                continue;
            }
            const Tick raw_t = b * kBarTicks + static_cast<Tick>(s) * st;
            const Tick sw_t = raw_t + swingOffsetForStep(s);
            if (sw_t < from_tick || sw_t >= to_tick) {
                continue;
            }
            flushDueStrums(sw_t);
            flushDueOffs(sw_t, out);

            const RhythmStepMode mode = pattern[static_cast<size_t>(s)];
            if (mode == RhythmStepMode::Off || mode == RhythmStepMode::Tie) {
                continue;
            }

            const std::vector<HeldNote>* active_chord = nullptr;
            if (!held_notes_.empty()) {
                active_chord = &held_notes_;
            } else if (!last_held_snapshot_.empty() &&
                       raw_t < last_release_tick_ && sw_t >= last_release_tick_) {
                active_chord = &last_held_snapshot_;
            }
            if (!active_chord) {
                continue;
            }
            last_triggered_abs_step_ = abs_step;

            // Count consecutive Tie steps immediately following s within this bar.
            int tie_count = 0;
            for (int k = s + 1; k < steps; ++k) {
                if (pattern[static_cast<size_t>(k)] == RhythmStepMode::Tie) {
                    ++tie_count;
                } else {
                    break;
                }
            }
            const int eff_gate = (mode == RhythmStepMode::Ghost)
                                     ? std::min(params_.gate_pct, 40)
                                     : params_.gate_pct;
            const Tick dur = static_cast<Tick>(tie_count) * st +
                             std::max<Tick>(1, (st * eff_gate) / 100);
            const Tick off_tick = sw_t + dur;

            // Build voicing slice per VoicingSplit mode.
            std::vector<HeldNote> voices = *active_chord;
            if (params_.voicing_split == RhythmVoicingSplit::BassAltTop &&
                mode != RhythmStepMode::Accent && (s % 4 != 0) && voices.size() >= 3) {
                voices.erase(voices.begin());
            } else if (params_.voicing_split == RhythmVoicingSplit::GhostTopOnly &&
                       mode == RhythmStepMode::Ghost && voices.size() >= 3) {
                voices.erase(voices.begin(), voices.end() - 2);
            }

            // Strum ordering
            if (params_.strum_mode == RhythmStrumMode::Up ||
                (params_.strum_mode == RhythmStrumMode::Alternate && (abs_step % 2 == 1))) {
                std::reverse(voices.begin(), voices.end());
            }

            flushAllVoices(sw_t, out);

            Tick per_note_strum = 0;
            if (params_.strum_mode != RhythmStrumMode::Off &&
                params_.strum_ticks > 0 && voices.size() >= 2 && dur > static_cast<Tick>(voices.size()) + 12) {
                const Tick max_per_note = (dur - 12) / static_cast<Tick>(voices.size() - 1);
                per_note_strum = std::clamp<Tick>(params_.strum_ticks, 1, std::max<Tick>(1, max_per_note));
            }

            for (size_t i = 0; i < voices.size(); ++i) {
                const auto& vn = voices[i];
                int vel = static_cast<int>(vn.velocity);
                if (mode == RhythmStepMode::Ghost) {
                    vel = static_cast<int>(std::llround(vel * (static_cast<double>(params_.ghost_vel_pct) / 100.0)));
                } else if (mode == RhythmStepMode::Accent) {
                    vel += params_.accent_boost;
                }
                const uint8_t out_vel = static_cast<uint8_t>(std::clamp(vel, 1, 127));
                if (per_note_strum <= 0 || i == 0) {
                    out.push_back({sw_t, MidiMessage::noteOn(vn.channel, vn.pitch, out_vel)});
                    active_voices_.push_back({vn.channel, vn.pitch});
                    pending_offs_.push_back({off_tick, vn.channel, vn.pitch});
                } else {
                    const Tick on_t = sw_t + static_cast<Tick>(i) * per_note_strum;
                    pending_ons_.push_back({on_t, off_tick, vn.channel, vn.pitch, out_vel});
                }
            }
        }
    }

    flushDueStrums(to_tick - 1);
    flushDueOffs(to_tick - 1, out);
}

void RhythmCompProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    held_notes_.clear();
    last_held_snapshot_.clear();
    last_release_tick_ = -1;
    last_triggered_abs_step_ = -1;
    flushAllVoices(tick, out);
}

// ===========================================================================
// GrooveHumanizerProcessor (Causal Option 1: forward swing, pocket, accent, jitter)
// ===========================================================================
namespace {

uint32_t grooveHash(uint32_t seed, Tick tick, int key, uint32_t salt) noexcept {
    uint64_t x = static_cast<uint64_t>(seed) ^
                 (static_cast<uint64_t>(tick) * 0x9E3779B97F4A7C15ULL) ^
                 (static_cast<uint64_t>(key + 1) * 0xBF58476D1CE4E5B9ULL) ^
                 (static_cast<uint64_t>(salt + 41u) * 0x94D049BB133111EBULL);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    x = x ^ (x >> 31);
    return static_cast<uint32_t>(x & 0xFFFFFFFFu);
}

}  // namespace

GrooveHumanizerProcessor::GrooveHumanizerProcessor(GrooveHumanizerParams params) {
    setParams(params);
    pending_events_.reserve(64);
    for (auto& r : applied_delay_) r.fill(0);
    for (auto& r : last_on_due_) r.fill(-1);
    for (auto& r : sounding_count_) r.fill(0);
}

void GrooveHumanizerProcessor::setParams(const GrooveHumanizerParams& params) noexcept {
    params_ = params;
    params_.swing_pct = std::clamp(params_.swing_pct, 50, 75);
    params_.pocket_ticks = std::clamp(params_.pocket_ticks, 0, 40);
    params_.accent_depth = std::clamp(params_.accent_depth, 0, 100);
    params_.humanize_ticks = std::clamp(params_.humanize_ticks, 0, 30);
    params_.humanize_vel = std::clamp(params_.humanize_vel, 0, 25);
}

std::unique_ptr<IMidiProcessor> GrooveHumanizerProcessor::clone() const {
    auto copy = std::make_unique<GrooveHumanizerProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

std::vector<ProcessorParamSpec> GrooveHumanizerProcessor::modulatableParams() const {
    return {
        {"swing_grid", "Swing Grid", ParamControlKind::Combo, 0, 1, true, {"16th", "8th"}},
        {"swing_pct", "Swing (%)", ParamControlKind::Numeric, 50, 75, true, {}},
        {"pocket_ticks", "Pocket Lay-back", ParamControlKind::Numeric, 0, 40, true, {}},
        {"accent_preset", "Accent Curve", ParamControlKind::Combo, 0, 4, true, grooveAccentNamesVec()},
        {"accent_depth", "Accent Depth (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"humanize_ticks", "Humanize Timing", ParamControlKind::Numeric, 0, 30, true, {}},
        {"humanize_vel", "Humanize Velocity", ParamControlKind::Numeric, 0, 25, true, {}},
        {"preserve_chords", "Preserve Chords", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"random_seed", "Random Seed", ParamControlKind::Numeric, 0, 999999, true, {}},
    };
}

bool GrooveHumanizerProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "swing_grid") {
        params_.swing_grid = static_cast<GrooveSwingGrid>(std::clamp(iv, 0, 1));
        return true;
    }
    if (param_id == "swing_pct") {
        params_.swing_pct = std::clamp(iv, 50, 75);
        return true;
    }
    if (param_id == "pocket_ticks") {
        params_.pocket_ticks = std::clamp(iv, 0, 40);
        return true;
    }
    if (param_id == "accent_preset") {
        params_.accent_preset = static_cast<GrooveAccentPreset>(
            std::clamp(iv, 0, static_cast<int>(GrooveAccentPreset::JazzRide)));
        return true;
    }
    if (param_id == "accent_depth") {
        params_.accent_depth = std::clamp(iv, 0, 100);
        return true;
    }
    if (param_id == "humanize_ticks") {
        params_.humanize_ticks = std::clamp(iv, 0, 30);
        return true;
    }
    if (param_id == "humanize_vel") {
        params_.humanize_vel = std::clamp(iv, 0, 25);
        return true;
    }
    if (param_id == "preserve_chords") {
        params_.preserve_chords = (value >= 0.5);
        return true;
    }
    if (param_id == "random_seed") {
        params_.random_seed = static_cast<uint32_t>(std::clamp(iv, 0, 999999));
        return true;
    }
    return false;
}

Tick GrooveHumanizerProcessor::computeDelayTicks(Tick tick, uint8_t pitch) const noexcept {
    Tick delay = 0;
    if (params_.swing_pct > 50 && tick >= 0) {
        const Tick grid = (params_.swing_grid == GrooveSwingGrid::Eighth8) ? (kPPQ / 2) : (kPPQ / 4);
        const Tick pair = grid * 2;
        const Tick pos = tick % pair;
        const Tick dist = std::llabs(pos - grid);
        if (dist <= grid / 4) {
            const Tick sw = ((params_.swing_pct - 50) * grid) / 50;
            delay += std::clamp<Tick>(sw, 0, grid - 10);
        }
    }
    delay += static_cast<Tick>(std::clamp(params_.pocket_ticks, 0, 40));
    if (params_.humanize_ticks > 0) {
        const int key = params_.preserve_chords ? 0 : static_cast<int>(pitch);
        const uint32_t span = static_cast<uint32_t>(params_.humanize_ticks + 1);
        delay += static_cast<Tick>(grooveHash(params_.random_seed, tick, key, 11u) % span);
    }
    return std::max<Tick>(0, delay);
}

uint8_t GrooveHumanizerProcessor::shapeVelocity(Tick tick, uint8_t pitch, uint8_t in_vel) const noexcept {
    int vel = static_cast<int>(in_vel);
    if (params_.accent_preset != GrooveAccentPreset::Off && params_.accent_depth > 0 && tick >= 0) {
        constexpr Tick kBarTicks = kPPQ * 4;
        const int step16 = static_cast<int>((((tick % kBarTicks) + 120) / 240) % 16);
        int delta = 0;
        switch (params_.accent_preset) {
            case GrooveAccentPreset::Off:
                break;
            case GrooveAccentPreset::Downbeat13:
                if (step16 == 0 || step16 == 8) delta = 14;
                else if (step16 == 4 || step16 == 12) delta = 4;
                else delta = -8;
                break;
            case GrooveAccentPreset::Backbeat24:
                if (step16 == 4 || step16 == 12) delta = 16;
                else if (step16 == 0 || step16 == 8) delta = 4;
                else delta = -6;
                break;
            case GrooveAccentPreset::OffbeatSync:
                if (step16 == 0 || step16 == 3 || step16 == 6 || step16 == 10 || step16 == 14) delta = 12;
                else delta = -8;
                break;
            case GrooveAccentPreset::JazzRide:
                if (step16 == 0 || step16 == 4 || step16 == 8 || step16 == 12) delta = 10;
                else if (step16 == 6 || step16 == 14) delta = 6;
                else delta = -6;
                break;
        }
        vel += static_cast<int>(std::llround(delta * (static_cast<double>(params_.accent_depth) / 100.0)));
    }
    if (params_.humanize_vel > 0) {
        const uint32_t span = static_cast<uint32_t>(params_.humanize_vel * 2 + 1);
        const int jitter = static_cast<int>(grooveHash(params_.random_seed, tick, pitch, 23u) % span) -
                           params_.humanize_vel;
        vel += jitter;
    }
    return static_cast<uint8_t>(std::clamp(vel, 1, 127));
}

Tick GrooveHumanizerProcessor::nextEventTick(Tick after_tick, const ProcessorContext&) const noexcept {
    if (!enabled_ || pending_events_.empty()) {
        return -1;
    }
    Tick earliest = -1;
    for (const auto& ev : pending_events_) {
        if (ev.due_tick > after_tick && (earliest < 0 || ev.due_tick < earliest)) {
            earliest = ev.due_tick;
        }
    }
    return earliest;
}

void GrooveHumanizerProcessor::processInput(const MidiMessage& msg,
                                            Tick tick,
                                            const ProcessorContext&,
                                            std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }
    if (isNoteOnMsg(msg)) {
        const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(msg.data1 & 0x7F);
        const Tick delay = computeDelayTicks(tick, pitch);
        const uint8_t vel = shapeVelocity(tick, pitch, msg.data2);
        const Tick due = tick + delay;
        applied_delay_[ch][pitch] = delay;
        last_on_due_[ch][pitch] = due;
        if (delay == 0) {
            out.push_back({tick, MidiMessage::noteOn(ch, pitch, vel)});
            ++sounding_count_[ch][pitch];
        } else {
            pending_events_.push_back({due, false, ch, pitch, vel});
        }
        return;
    }
    if (isNoteOffMsg(msg)) {
        const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(msg.data1 & 0x7F);
        const Tick delay = applied_delay_[ch][pitch];
        Tick due = tick + delay;
        if (last_on_due_[ch][pitch] >= 0 && due <= last_on_due_[ch][pitch]) {
            due = last_on_due_[ch][pitch] + 1;
        }
        if (due <= tick && sounding_count_[ch][pitch] > 0) {
            out.push_back({tick, MidiMessage::noteOff(ch, pitch, msg.data2)});
            --sounding_count_[ch][pitch];
        } else {
            pending_events_.push_back({due, true, ch, pitch, msg.data2});
        }
        return;
    }
    out.push_back({tick, msg});
}

void GrooveHumanizerProcessor::advance(Tick from_tick,
                                       Tick to_tick,
                                       const ProcessorContext&,
                                       std::vector<TimedMidiMessage>& out) {
    if (!enabled_ || to_tick <= from_tick || pending_events_.empty()) {
        return;
    }
    std::stable_sort(pending_events_.begin(), pending_events_.end(),
                     [](const PendingEvent& a, const PendingEvent& b) {
                         if (a.due_tick != b.due_tick) return a.due_tick < b.due_tick;
                         return a.is_off && !b.is_off;
                     });
    size_t keep = 0;
    for (size_t i = 0; i < pending_events_.size(); ++i) {
        const auto& ev = pending_events_[i];
        if (ev.due_tick < to_tick) {
            const Tick emit_t = std::max(from_tick, ev.due_tick);
            if (ev.is_off) {
                if (sounding_count_[ev.channel][ev.pitch] > 0) {
                    out.push_back({emit_t, MidiMessage::noteOff(ev.channel, ev.pitch, ev.velocity)});
                    --sounding_count_[ev.channel][ev.pitch];
                }
            } else {
                out.push_back({emit_t, MidiMessage::noteOn(ev.channel, ev.pitch, ev.velocity)});
                ++sounding_count_[ev.channel][ev.pitch];
            }
        } else {
            pending_events_[keep++] = ev;
        }
    }
    pending_events_.resize(keep);
}

void GrooveHumanizerProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    pending_events_.clear();
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        for (uint8_t p = 0; p < kNumNotes; ++p) {
            while (sounding_count_[ch][p] > 0) {
                out.push_back({tick, MidiMessage::noteOff(ch, p, 0)});
                --sounding_count_[ch][p];
            }
            applied_delay_[ch][p] = 0;
            last_on_due_[ch][p] = -1;
        }
    }
}

// ===========================================================================
// MidiModulatorProcessor (CC LFO / Sidechain Pump / Auto-Wah / Step16)
// ===========================================================================
namespace {

uint32_t echoHash(uint32_t seed, Tick tick, int pitch, int repeat_idx) noexcept {
    uint64_t x = static_cast<uint64_t>(seed) ^
                 (static_cast<uint64_t>(tick) * 0x9E3779B97F4A7C15ULL) ^
                 (static_cast<uint64_t>(pitch + 1) * 0xBF58476D1CE4E5B9ULL) ^
                 (static_cast<uint64_t>(repeat_idx + 19) * 0x94D049BB133111EBULL);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    x = x ^ (x >> 31);
    return static_cast<uint32_t>(x & 0xFFFFFFFFu);
}

}  // namespace

MidiModulatorProcessor::MidiModulatorProcessor(MidiModulatorParams params) {
    setParams(params);
}

void MidiModulatorProcessor::setParams(const MidiModulatorParams& params) noexcept {
    params_ = params;
    params_.cc_number = static_cast<uint8_t>(std::min<int>(params_.cc_number, 127));
    params_.rate_ticks = std::clamp<Tick>(params_.rate_ticks, kPPQ / 4, kPPQ * 16);
    params_.min_val = static_cast<uint8_t>(std::min<int>(params_.min_val, 127));
    params_.max_val = static_cast<uint8_t>(std::min<int>(params_.max_val, 127));
    params_.curve_shape = std::clamp(params_.curve_shape, -100, 100);
    params_.phase_deg = ((params_.phase_deg % 360) + 360) % 360;
    params_.resolution_ticks = std::clamp<Tick>(params_.resolution_ticks, kPPQ / 16, kPPQ / 4);
    params_.min_delta = std::clamp(params_.min_delta, 1, 16);
    for (auto& sv : params_.step_values) {
        sv = static_cast<uint8_t>(std::min<int>(sv, 127));
    }
}

std::unique_ptr<IMidiProcessor> MidiModulatorProcessor::clone() const {
    auto copy = std::make_unique<MidiModulatorProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

std::vector<ProcessorParamSpec> MidiModulatorProcessor::modulatableParams() const {
    return {
        {"cc_number", "Target CC", ParamControlKind::Numeric, 0, 127, true, {}},
        {"waveform", "Waveform", ParamControlKind::Combo, 0, 6, true, modWaveformNamesVec()},
        {"trigger_mode", "Trigger", ParamControlKind::Combo, 0, 1, true, {"Always (Free-Run)", "While Notes Held"}},
        {"rate_ticks", "Rate", ParamControlKind::Combo, 0, 6, true,
         {"1/16", "1/8", "1/4", "1/2", "1 Bar", "2 Bars", "4 Bars"}},
        {"min_val", "Range Min", ParamControlKind::Numeric, 0, 127, true, {}},
        {"max_val", "Range Max", ParamControlKind::Numeric, 0, 127, true, {}},
        {"curve_shape", "Curve", ParamControlKind::Numeric, -100, 100, true, {}},
        {"phase_deg", "Phase (deg)", ParamControlKind::Numeric, 0, 359, true, {}},
        {"resolution_ticks", "Resolution", ParamControlKind::Combo, 0, 2, true, {"1/16", "1/32", "1/64"}},
        {"min_delta", "Thin (Min Delta)", ParamControlKind::Numeric, 1, 16, true, {}},
    };
}

bool MidiModulatorProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "cc_number") {
        params_.cc_number = static_cast<uint8_t>(std::clamp(iv, 0, 127));
        have_last_val_ = false;
        return true;
    }
    if (param_id == "waveform") {
        params_.waveform = static_cast<ModWaveform>(
            std::clamp(iv, 0, static_cast<int>(ModWaveform::Step16)));
        have_last_val_ = false;
        return true;
    }
    if (param_id == "trigger_mode") {
        params_.trigger_mode = static_cast<ModTriggerMode>(std::clamp(iv, 0, 1));
        return true;
    }
    if (param_id == "rate_ticks") {
        params_.rate_ticks = kModRateTicksTable[static_cast<size_t>(std::clamp(iv, 0, 6))];
        have_last_val_ = false;
        return true;
    }
    if (param_id == "min_val") {
        params_.min_val = static_cast<uint8_t>(std::clamp(iv, 0, 127));
        have_last_val_ = false;
        return true;
    }
    if (param_id == "max_val") {
        params_.max_val = static_cast<uint8_t>(std::clamp(iv, 0, 127));
        have_last_val_ = false;
        return true;
    }
    if (param_id == "curve_shape") {
        params_.curve_shape = std::clamp(iv, -100, 100);
        have_last_val_ = false;
        return true;
    }
    if (param_id == "phase_deg") {
        params_.phase_deg = ((iv % 360) + 360) % 360;
        have_last_val_ = false;
        return true;
    }
    if (param_id == "resolution_ticks") {
        params_.resolution_ticks = kModResTicksTable[static_cast<size_t>(std::clamp(iv, 0, 2))];
        return true;
    }
    if (param_id == "min_delta") {
        params_.min_delta = std::clamp(iv, 1, 16);
        return true;
    }
    return false;
}

uint8_t MidiModulatorProcessor::evaluateValueAtPhase(const MidiModulatorParams& params,
                                                     double phase01) noexcept {
    double ph = std::fmod(phase01, 1.0);
    if (ph < 0.0) ph += 1.0;

    if (params.waveform == ModWaveform::Step16) {
        const int idx = std::clamp(static_cast<int>(std::floor(ph * 16.0)), 0, 15);
        return static_cast<uint8_t>(std::min<int>(params.step_values[static_cast<size_t>(idx)], 127));
    }

    const double exp_k = std::exp(-static_cast<double>(std::clamp(params.curve_shape, -100, 100)) / 50.0);
    double shape = 0.0;
    switch (params.waveform) {
        case ModWaveform::SidechainPump:
        case ModWaveform::SawUp:
            shape = std::pow(std::clamp(ph, 0.0, 1.0), exp_k);
            break;
        case ModWaveform::Sine:
            shape = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * ph);
            break;
        case ModWaveform::Triangle:
            shape = (ph < 0.5) ? (2.0 * ph) : (2.0 * (1.0 - ph));
            break;
        case ModWaveform::SawDown:
            shape = std::pow(std::clamp(1.0 - ph, 0.0, 1.0), exp_k);
            break;
        case ModWaveform::Square:
            shape = (ph < 0.5) ? 1.0 : 0.0;
            break;
        case ModWaveform::Step16:
            break;
    }

    const double lo = static_cast<double>(params.min_val);
    const double hi = static_cast<double>(params.max_val);
    const int val = static_cast<int>(std::llround(lo + (hi - lo) * shape));
    return static_cast<uint8_t>(std::clamp(val, 0, 127));
}

uint8_t MidiModulatorProcessor::evaluateValueAtTick(const MidiModulatorParams& params,
                                                    Tick tick) noexcept {
    const Tick rate = std::max<Tick>(1, params.rate_ticks);
    const double base_ph = static_cast<double>(std::max<Tick>(0, tick)) / static_cast<double>(rate);
    const double ph_off = static_cast<double>(params.phase_deg) / 360.0;
    return evaluateValueAtPhase(params, base_ph + ph_off);
}

Tick MidiModulatorProcessor::nextEventTick(Tick after_tick, const ProcessorContext&) const noexcept {
    if (!enabled_) return -1;
    if (params_.trigger_mode == ModTriggerMode::WhileNotesHeld && held_note_count_ <= 0) {
        return -1;
    }
    const Tick res = std::max<Tick>(1, params_.resolution_ticks);
    if (after_tick < 0) return 0;
    return ((after_tick / res) + 1) * res;
}

void MidiModulatorProcessor::processInput(const MidiMessage& msg,
                                          Tick tick,
                                          const ProcessorContext&,
                                          std::vector<TimedMidiMessage>& out) {
    if (isNoteOnMsg(msg)) {
        ++held_note_count_;
        have_last_channel_ = true;
        last_channel_ = static_cast<uint8_t>(msg.channel & 0x0F);
    } else if (isNoteOffMsg(msg)) {
        if (held_note_count_ > 0) {
            --held_note_count_;
        }
    }
    out.push_back({tick, msg});
}

void MidiModulatorProcessor::advance(Tick from_tick,
                                     Tick to_tick,
                                     const ProcessorContext& ctx,
                                     std::vector<TimedMidiMessage>& out) {
    if (!enabled_ || to_tick <= from_tick) {
        return;
    }
    if (params_.trigger_mode == ModTriggerMode::WhileNotesHeld && held_note_count_ <= 0) {
        return;
    }
    const Tick res = std::max<Tick>(1, params_.resolution_ticks);
    const uint8_t out_ch = have_last_channel_ ? last_channel_ : static_cast<uint8_t>(ctx.default_channel & 0x0F);

    Tick t = (from_tick <= 0) ? 0 : (((from_tick + res - 1) / res) * res);
    for (; t < to_tick; t += res) {
        if (t <= last_emitted_tick_) {
            continue;
        }
        const uint8_t val = evaluateValueAtTick(params_, t);
        if (!have_last_val_ ||
            std::abs(static_cast<int>(val) - static_cast<int>(last_val_)) >= params_.min_delta) {
            out.push_back({t, MidiMessage::cc(out_ch, params_.cc_number, val)});
            have_last_val_ = true;
            last_val_ = val;
        }
        last_emitted_tick_ = t;
    }
}

void MidiModulatorProcessor::reset(Tick, std::vector<TimedMidiMessage>&) {
    held_note_count_ = 0;
    have_last_channel_ = false;
    have_last_val_ = false;
    last_val_ = 0;
    last_emitted_tick_ = -1;
}

// ===========================================================================
// MidiNoteEchoProcessor (Rhythmic MIDI Delay, Pitch Cascade, Probability)
// ===========================================================================
MidiNoteEchoProcessor::MidiNoteEchoProcessor(MidiNoteEchoParams params) {
    setParams(params);
    pending_events_.reserve(128);
    open_echoes_.reserve(64);
    for (auto& r : in_note_start_) r.fill(-1);
    for (auto& r : sounding_count_) r.fill(0);
}

void MidiNoteEchoProcessor::setParams(const MidiNoteEchoParams& params) noexcept {
    params_ = params;
    params_.delay_ticks = std::clamp<Tick>(params_.delay_ticks, 120, kPPQ * 4);
    params_.repeats = std::clamp(params_.repeats, 1, 8);
    params_.vel_decay_pct = std::clamp(params_.vel_decay_pct, 20, 95);
    params_.gate_scale_pct = std::clamp(params_.gate_scale_pct, 30, 120);
    params_.pitch_step = std::clamp(params_.pitch_step, -12, 12);
    params_.root_key = static_cast<uint8_t>(params_.root_key % 12);
    params_.probability_pct = std::clamp(params_.probability_pct, 10, 100);
    params_.swing_pct = std::clamp(params_.swing_pct, 50, 75);
}

std::unique_ptr<IMidiProcessor> MidiNoteEchoProcessor::clone() const {
    auto copy = std::make_unique<MidiNoteEchoProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

std::vector<ProcessorParamSpec> MidiNoteEchoProcessor::modulatableParams() const {
    return {
        {"delay_ticks", "Delay Time", ParamControlKind::Combo, 0, 8, true,
         {"1/32", "1/16T", "1/16", "1/8T", "1/8", "3/16 Dotted", "1/4", "3/8 Dotted", "1/2"}},
        {"repeats", "Repeats", ParamControlKind::Numeric, 1, 8, true, {}},
        {"vel_decay_pct", "Vel Decay (%)", ParamControlKind::Numeric, 20, 95, true, {}},
        {"gate_scale_pct", "Gate Scale (%)", ParamControlKind::Numeric, 30, 120, true, {}},
        {"pitch_step", "Pitch Step (st)", ParamControlKind::Numeric, -12, 12, true, {}},
        {"dry_through", "Dry Through", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"quantize_to_scale", "Quantize to Scale", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"follow_song_scale", "Follow Song Key/Scale", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"root_key", "Root Key", ParamControlKind::Combo, 0, 11, true, keyNamesVec()},
        {"scale", "Scale", ParamControlKind::Combo, 0, 8, true, scaleNamesVec()},
        {"probability_pct", "Probability (%)", ParamControlKind::Numeric, 10, 100, true, {}},
        {"swing_pct", "Swing (%)", ParamControlKind::Numeric, 50, 75, true, {}},
        {"random_seed", "Random Seed", ParamControlKind::Numeric, 0, 999999, true, {}},
    };
}

bool MidiNoteEchoProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "delay_ticks") {
        params_.delay_ticks = kEchoDelayTicksTable[static_cast<size_t>(std::clamp(iv, 0, 8))];
        return true;
    }
    if (param_id == "repeats") {
        params_.repeats = std::clamp(iv, 1, 8);
        return true;
    }
    if (param_id == "vel_decay_pct") {
        params_.vel_decay_pct = std::clamp(iv, 20, 95);
        return true;
    }
    if (param_id == "gate_scale_pct") {
        params_.gate_scale_pct = std::clamp(iv, 30, 120);
        return true;
    }
    if (param_id == "pitch_step") {
        params_.pitch_step = std::clamp(iv, -12, 12);
        return true;
    }
    if (param_id == "dry_through") {
        params_.dry_through = (value >= 0.5);
        return true;
    }
    if (param_id == "quantize_to_scale") {
        params_.quantize_to_scale = (value >= 0.5);
        return true;
    }
    if (param_id == "follow_song_scale") {
        params_.follow_song_scale = (value >= 0.5);
        return true;
    }
    if (param_id == "root_key") {
        params_.root_key = static_cast<uint8_t>(std::clamp(iv, 0, 11));
        return true;
    }
    if (param_id == "scale") {
        params_.scale = static_cast<ScaleType>(std::clamp(iv, 0, static_cast<int>(ScaleType::Blues)));
        return true;
    }
    if (param_id == "probability_pct") {
        params_.probability_pct = std::clamp(iv, 10, 100);
        return true;
    }
    if (param_id == "swing_pct") {
        params_.swing_pct = std::clamp(iv, 50, 75);
        return true;
    }
    if (param_id == "random_seed") {
        params_.random_seed = static_cast<uint32_t>(std::clamp(iv, 0, 999999));
        return true;
    }
    return false;
}

Tick MidiNoteEchoProcessor::nextEventTick(Tick after_tick, const ProcessorContext&) const noexcept {
    if (!enabled_ || pending_events_.empty()) {
        return -1;
    }
    Tick earliest = -1;
    for (const auto& ev : pending_events_) {
        if (ev.due_tick > after_tick && (earliest < 0 || ev.due_tick < earliest)) {
            earliest = ev.due_tick;
        }
    }
    return earliest;
}

void MidiNoteEchoProcessor::processInput(const MidiMessage& msg,
                                         Tick tick,
                                         const ProcessorContext& ctx,
                                         std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }
    if (isNoteOnMsg(msg)) {
        const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(msg.data1 & 0x7F);
        const uint8_t vel = msg.data2;
        if (params_.dry_through) {
            if (sounding_count_[ch][pitch] > 0) {
                out.push_back({tick, MidiMessage::noteOff(ch, pitch, 0)});
                --sounding_count_[ch][pitch];
            }
            out.push_back({tick, MidiMessage::noteOn(ch, pitch, vel)});
            ++sounding_count_[ch][pitch];
        }

        // Replace any stale open echo chain for this (ch, pitch).
        open_echoes_.erase(
            std::remove_if(open_echoes_.begin(), open_echoes_.end(),
                           [ch, pitch](const OpenEchoEntry& e) {
                               return e.channel == ch && e.src_pitch == pitch;
                           }),
            open_echoes_.end());
        in_note_start_[ch][pitch] = tick;

        const uint8_t key_pc = params_.follow_song_scale ? (ctx.root_key % 12) : (params_.root_key % 12);
        const ScaleType eff_scale = params_.follow_song_scale ? ctx.scale : params_.scale;
        const double decay = static_cast<double>(params_.vel_decay_pct) / 100.0;

        for (int r = 1; r <= params_.repeats; ++r) {
            if (params_.probability_pct < 100) {
                const int roll = static_cast<int>(echoHash(params_.random_seed, tick, pitch, r) % 100u);
                if (roll >= params_.probability_pct) {
                    continue;
                }
            }
            Tick offset = static_cast<Tick>(r) * params_.delay_ticks;
            if (params_.swing_pct > 50 && (r % 2 == 1)) {
                const Tick sw = ((params_.swing_pct - 50) * params_.delay_ticks) / 100;
                offset += std::clamp<Tick>(sw, 0, params_.delay_ticks / 2);
            }
            const Tick on_t = tick + offset;
            int rep_pitch = static_cast<int>(pitch) + r * params_.pitch_step;
            rep_pitch = std::clamp(rep_pitch, 0, 127);
            if (params_.quantize_to_scale && params_.pitch_step != 0) {
                rep_pitch = quantizePitchToScale(static_cast<uint8_t>(rep_pitch), key_pc, eff_scale);
            }
            const int rep_vel = std::clamp(
                static_cast<int>(std::llround(static_cast<double>(vel) * std::pow(decay, r))),
                1, 127);

            pending_events_.push_back({on_t, false, ch, static_cast<uint8_t>(rep_pitch), static_cast<uint8_t>(rep_vel)});
            open_echoes_.push_back({ch, pitch, static_cast<uint8_t>(r), on_t, static_cast<uint8_t>(rep_pitch)});
        }
        return;
    }
    if (isNoteOffMsg(msg)) {
        const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(msg.data1 & 0x7F);
        if (params_.dry_through && sounding_count_[ch][pitch] > 0) {
            out.push_back({tick, MidiMessage::noteOff(ch, pitch, msg.data2)});
            --sounding_count_[ch][pitch];
        }
        const Tick start_t = (in_note_start_[ch][pitch] >= 0) ? in_note_start_[ch][pitch] : tick;
        const Tick orig_dur = std::max<Tick>(1, tick - start_t);
        const double gscale = static_cast<double>(params_.gate_scale_pct) / 100.0;

        size_t keep = 0;
        for (size_t i = 0; i < open_echoes_.size(); ++i) {
            const auto e = open_echoes_[i];
            if (e.channel == ch && e.src_pitch == pitch) {
                const Tick rep_dur = std::max<Tick>(1, static_cast<Tick>(std::llround(
                    static_cast<double>(orig_dur) * std::pow(gscale, e.repeat_idx))));
                const Tick off_t = std::max(tick, e.on_tick + rep_dur);
                pending_events_.push_back({off_t, true, ch, e.rep_pitch, msg.data2});
            } else {
                open_echoes_[keep++] = e;
            }
        }
        open_echoes_.resize(keep);
        in_note_start_[ch][pitch] = -1;
        return;
    }
    out.push_back({tick, msg});
}

void MidiNoteEchoProcessor::advance(Tick from_tick,
                                    Tick to_tick,
                                    const ProcessorContext&,
                                    std::vector<TimedMidiMessage>& out) {
    if (!enabled_ || to_tick <= from_tick || pending_events_.empty()) {
        return;
    }
    std::stable_sort(pending_events_.begin(), pending_events_.end(),
                     [](const PendingEvent& a, const PendingEvent& b) {
                         if (a.due_tick != b.due_tick) return a.due_tick < b.due_tick;
                         return a.is_off && !b.is_off;
                     });
    size_t keep = 0;
    for (size_t i = 0; i < pending_events_.size(); ++i) {
        const auto& ev = pending_events_[i];
        if (ev.due_tick < to_tick) {
            const Tick emit_t = std::max(from_tick, ev.due_tick);
            if (ev.is_off) {
                if (sounding_count_[ev.channel][ev.pitch] > 0) {
                    out.push_back({emit_t, MidiMessage::noteOff(ev.channel, ev.pitch, ev.velocity)});
                    --sounding_count_[ev.channel][ev.pitch];
                }
            } else {
                if (sounding_count_[ev.channel][ev.pitch] > 0) {
                    out.push_back({emit_t, MidiMessage::noteOff(ev.channel, ev.pitch, 0)});
                    --sounding_count_[ev.channel][ev.pitch];
                }
                out.push_back({emit_t, MidiMessage::noteOn(ev.channel, ev.pitch, ev.velocity)});
                ++sounding_count_[ev.channel][ev.pitch];
            }
        } else {
            pending_events_[keep++] = ev;
        }
    }
    pending_events_.resize(keep);
}

void MidiNoteEchoProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    pending_events_.clear();
    open_echoes_.clear();
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        for (uint8_t p = 0; p < kNumNotes; ++p) {
            while (sounding_count_[ch][p] > 0) {
                out.push_back({tick, MidiMessage::noteOff(ch, p, 0)});
                --sounding_count_[ch][p];
            }
            in_note_start_[ch][p] = -1;
        }
    }
}

// ===========================================================================
// ChordVariationProcessor
// ===========================================================================
namespace {

uint32_t lcgStep(uint32_t& state) noexcept {
    state = state * 1664525u + 1013904223u;
    return state;
}

std::vector<int> fitChordToRange(std::vector<int> pitches, int min_p, int max_p) {
    if (pitches.empty()) {
        return pitches;
    }
    std::sort(pitches.begin(), pitches.end());
    const int target_center = (min_p + max_p) / 2;
    auto meanPitch = [](const std::vector<int>& v) -> double {
        double sum = 0.0;
        for (int p : v) sum += static_cast<double>(p);
        return sum / static_cast<double>(v.size());
    };

    // Shift whole chord by octaves to sit inside [min_p, max_p] (or centered if span exceeds range).
    for (int iter = 0; iter < 12; ++iter) {
        const int lo = pitches.front();
        const int hi = pitches.back();
        if (hi - lo > max_p - min_p) {
            const double m = meanPitch(pitches);
            if (m < target_center - 6.0) {
                for (int& p : pitches) p += 12;
            } else if (m > target_center + 6.0) {
                for (int& p : pitches) p -= 12;
            } else {
                break;
            }
        } else if (lo < min_p) {
            for (int& p : pitches) p += 12;
        } else if (hi > max_p) {
            for (int& p : pitches) p -= 12;
        } else {
            break;
        }
    }

    // Clamp individually only if absolutely outside MIDI 0..127.
    for (int& p : pitches) {
        p = std::clamp(p, 0, 127);
    }
    std::sort(pitches.begin(), pitches.end());
    return pitches;
}

std::vector<int> buildCloseRotated(const std::vector<int>& pcs, int base_octave_root, int inv) {
    std::vector<int> v;
    v.reserve(pcs.size());
    for (int pc : pcs) {
        int iv = (pc - pcs[0] + 12) % 12;
        v.push_back(base_octave_root + iv);
    }
    std::sort(v.begin(), v.end());
    const int n = static_cast<int>(v.size());
    if (n <= 1) return v;
    const int norm_inv = ((inv % n) + n) % n;
    for (int i = 0; i < norm_inv; ++i) {
        v[static_cast<size_t>(i)] += 12;
    }
    std::sort(v.begin(), v.end());
    return v;
}

std::vector<int> dedupSortedInts(std::vector<int> v) {
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

std::vector<int> buildStyleCandidate(const std::vector<int>& pcs,
                                     int bass_pitch,
                                     int bass_pc,
                                     VoicingStyle style,
                                     int eff_inv,
                                     int min_p,
                                     int max_p,
                                     int octave_offset) {
    const int base_root = (bass_pitch / 12 + octave_offset) * 12 + bass_pc;
    std::vector<int> v = buildCloseRotated(pcs, base_root, eff_inv);
    const int n = static_cast<int>(v.size());

    switch (style) {
        case VoicingStyle::Close:
            return fitChordToRange(v, min_p, max_p);

        case VoicingStyle::Open:
            if (n >= 5) {
                v[1] += 12;
                v[3] += 12;
            } else if (n >= 3) {
                v[1] += 12;
            }
            return fitChordToRange(dedupSortedInts(v), min_p, max_p);

        case VoicingStyle::Drop2:
            if (n >= 4) {
                v[n - 2] -= 12;
            } else if (n == 3) {
                v[1] -= 12;
            }
            return fitChordToRange(dedupSortedInts(v), min_p, max_p);

        case VoicingStyle::Drop3:
            if (n >= 4) {
                v[n - 3] -= 12;
            } else if (n == 3) {
                v[0] -= 12;
            }
            return fitChordToRange(dedupSortedInts(v), min_p, max_p);

        case VoicingStyle::Drop2And4:
            if (n >= 4) {
                v[n - 2] -= 12;
                v[n - 4] -= 12;
            } else if (n == 3) {
                v[0] -= 12;
                v[2] -= 12;
            }
            return fitChordToRange(dedupSortedInts(v), min_p, max_p);

        case VoicingStyle::Shell: {
            std::vector<int> shell_pcs;
            shell_pcs.push_back(bass_pc);
            auto hasInterval = [&](int iv) {
                for (int pc : pcs) {
                    if (((pc - bass_pc + 12) % 12) == iv) return true;
                }
                return false;
            };
            auto addIfPresent = [&](int iv) {
                const int target_pc = (bass_pc + iv) % 12;
                if (std::find(shell_pcs.begin(), shell_pcs.end(), target_pc) == shell_pcs.end()) {
                    shell_pcs.push_back(target_pc);
                }
            };
            // Keep 3rd (or sus2/sus4) and 7th (or 6th), omitting 5th when >= 2 color tones exist.
            if (hasInterval(3)) addIfPresent(3);
            else if (hasInterval(4)) addIfPresent(4);
            else if (hasInterval(2)) addIfPresent(2);
            else if (hasInterval(5)) addIfPresent(5);

            if (hasInterval(10)) addIfPresent(10);
            else if (hasInterval(11)) addIfPresent(11);
            else if (hasInterval(9)) addIfPresent(9);

            if (shell_pcs.size() < 2) {
                for (int pc : pcs) {
                    if (std::find(shell_pcs.begin(), shell_pcs.end(), pc) == shell_pcs.end()) {
                        shell_pcs.push_back(pc);
                    }
                }
            }

            std::vector<int> sv;
            sv.push_back(base_root);
            if (shell_pcs.size() == 3 && ((eff_inv % 2 + 2) % 2) == 1) {
                // 1-7-3 shell inversion
                const int iv1 = (shell_pcs[1] - bass_pc + 12) % 12;
                const int iv2 = (shell_pcs[2] - bass_pc + 12) % 12;
                sv.push_back(base_root + iv2);
                sv.push_back(base_root + iv1 + 12);
            } else {
                for (size_t i = 1; i < shell_pcs.size(); ++i) {
                    const int iv = (shell_pcs[i] - bass_pc + 12) % 12;
                    sv.push_back(base_root + iv);
                }
            }
            return fitChordToRange(dedupSortedInts(sv), min_p, max_p);
        }

        case VoicingStyle::PianoSplit: {
            const int lh_lo = std::max(24, min_p - 12);
            const int lh_hi = std::max(lh_lo, std::min(min_p + 11, 59));
            int lh_bass = bass_pitch - 12;
            while (lh_bass < lh_lo) lh_bass += 12;
            while (lh_bass > lh_hi) lh_bass -= 12;
            lh_bass = std::clamp(lh_bass, 0, 127);

            const int rh_lo = std::max(lh_bass + 6, min_p);
            const int rh_hi = std::max(rh_lo, max_p);
            const int rh_base = ((rh_lo / 12) + octave_offset) * 12 + bass_pc;
            std::vector<int> rh = buildCloseRotated(pcs, rh_base, eff_inv);
            rh = fitChordToRange(rh, rh_lo, rh_hi);
            for (int& p : rh) {
                while (p <= lh_bass + 5 && p + 12 <= 127) p += 12;
            }
            std::vector<int> combined;
            combined.push_back(lh_bass);
            combined.insert(combined.end(), rh.begin(), rh.end());
            return dedupSortedInts(combined);
        }

        case VoicingStyle::GuitarFretboard:
            return fitChordToRange(v, min_p, max_p);

        case VoicingStyle::RootlessA:
        case VoicingStyle::RootlessB: {
            std::vector<int> non_root_pcs;
            for (int pc : pcs) {
                if (pc != bass_pc) {
                    non_root_pcs.push_back(pc);
                }
            }
            if (non_root_pcs.size() < 3) {
                const int fallback_inv = eff_inv + (style == VoicingStyle::RootlessA ? 1 : 2);
                return fitChordToRange(buildCloseRotated(pcs, base_root, fallback_inv), min_p, max_p);
            }
            auto findFirst = [&](int iv_a, int iv_b, int iv_c) -> int {
                for (int pc : non_root_pcs) {
                    const int iv = (pc - bass_pc + 12) % 12;
                    if (iv == iv_a || iv == iv_b || iv == iv_c) return pc;
                }
                return -1;
            };
            std::vector<int> ordered;
            auto pushUnique = [&](int pc) {
                if (pc >= 0 && std::find(ordered.begin(), ordered.end(), pc) == ordered.end()) {
                    ordered.push_back(pc);
                }
            };
            const int third_pc = findFirst(3, 4, 5);
            const int fifth_pc = findFirst(7, 6, 8);
            const int seventh_pc = findFirst(10, 11, 9);
            const int ninth_pc = findFirst(2, 1, 3);
            if (style == VoicingStyle::RootlessA) {
                // Bill Evans Type A: 3 - 5 - 7 - 9 (+ any remaining tensions)
                pushUnique(third_pc);
                pushUnique(fifth_pc);
                pushUnique(seventh_pc);
                pushUnique(ninth_pc);
            } else {
                // Bill Evans Type B: 7 - 9 - 3 - 5 (+ any remaining tensions)
                pushUnique(seventh_pc);
                pushUnique(ninth_pc);
                pushUnique(third_pc);
                pushUnique(fifth_pc);
            }
            for (int pc : non_root_pcs) {
                pushUnique(pc);
            }
            if (ordered.size() > 1 && eff_inv != 0) {
                const int k = static_cast<int>(ordered.size());
                const int shift = ((eff_inv % k) + k) % k;
                std::rotate(ordered.begin(), ordered.begin() + shift, ordered.end());
            }
            std::vector<int> stacked;
            int prev_p = base_root + ((ordered.front() - bass_pc + 12) % 12);
            stacked.push_back(prev_p);
            for (size_t i = 1; i < ordered.size(); ++i) {
                int p = (prev_p / 12) * 12 + ordered[i];
                while (p <= prev_p) p += 12;
                stacked.push_back(p);
                prev_p = p;
            }
            return fitChordToRange(dedupSortedInts(stacked), min_p, max_p);
        }

        case VoicingStyle::Quartal: {
            if (pcs.size() < 2) {
                return fitChordToRange(v, min_p, max_p);
            }
            const int k = static_cast<int>(pcs.size());
            const int start_idx = ((eff_inv % k) + k) % k;
            std::vector<int> used(pcs.size(), 0);
            std::vector<int> qv;
            int cur_p = base_root + ((pcs[static_cast<size_t>(start_idx)] - bass_pc + 12) % 12);
            qv.push_back(cur_p);
            used[static_cast<size_t>(start_idx)] = 1;
            const size_t target_count = std::min<size_t>(pcs.size(), 5);
            while (qv.size() < target_count) {
                int best_idx = -1;
                int best_p = cur_p + 12;
                int best_score = 999;
                for (size_t i = 0; i < pcs.size(); ++i) {
                    if (used[i]) continue;
                    int cand = (cur_p / 12) * 12 + pcs[i];
                    while (cand <= cur_p) cand += 12;
                    const int iv = cand - cur_p;
                    // Prefer P4 (+5), then TT (+6), then P5 (+7), then M3 (+4), then higher.
                    int score = std::abs(iv - 5) * 10 + (iv < 4 ? 40 : 0);
                    if (iv == 6) score = 6;
                    if (iv == 7) score = 12;
                    if (score < best_score) {
                        best_score = score;
                        best_idx = static_cast<int>(i);
                        best_p = cand;
                    }
                }
                if (best_idx < 0) break;
                used[static_cast<size_t>(best_idx)] = 1;
                qv.push_back(best_p);
                cur_p = best_p;
            }
            return fitChordToRange(dedupSortedInts(qv), min_p, max_p);
        }
    }
    return fitChordToRange(v, min_p, max_p);
}

double symmetricVoiceLeadingCost(const std::vector<int>& cand,
                                 const std::vector<uint8_t>& prev,
                                 int min_p,
                                 int max_p) {
    if (cand.empty() || prev.empty()) {
        return 0.0;
    }
    double cost = 0.0;
    for (int p : cand) {
        int best_d = 999;
        for (uint8_t q : prev) {
            best_d = std::min(best_d, std::abs(p - static_cast<int>(q)));
        }
        cost += static_cast<double>(best_d);
    }
    for (uint8_t q : prev) {
        int best_d = 999;
        for (int p : cand) {
            best_d = std::min(best_d, std::abs(p - static_cast<int>(q)));
        }
        cost += static_cast<double>(best_d);
    }
    cost *= 0.5;

    // Gentle penalty for range violations & center drift.
    double sum = 0.0;
    for (int p : cand) {
        sum += static_cast<double>(p);
        if (p < min_p) cost += static_cast<double>(min_p - p) * 2.5;
        if (p > max_p) cost += static_cast<double>(p - max_p) * 2.5;
    }
    const double mean = sum / static_cast<double>(cand.size());
    const double center = 0.5 * static_cast<double>(min_p + max_p);
    cost += 0.15 * std::abs(mean - center);
    return cost;
}

std::vector<uint8_t> solveGuitarFretboard(const std::vector<int>& pcs,
                                          int bass_pc,
                                          const ChordVariationParams& params,
                                          const std::vector<uint8_t>* prev_voicing,
                                          int eff_inv) {
    static constexpr std::array<int, 6> kOpenStrings = {40, 45, 50, 55, 59, 64};  // E2 A2 D3 G3 B3 E4
    static constexpr int kMaxDfsNodes = 16384;
    const int lo_f = std::clamp(params.guitar_min_fret, 0, 15);
    const int hi_f = std::clamp(std::max(params.guitar_max_fret, lo_f + 3), 3, 20);
    const int min_strings = static_cast<int>(std::min<size_t>(pcs.size(), 3));

    uint16_t chord_mask = 0;
    for (int pc : pcs) chord_mask |= static_cast<uint16_t>(1u << (pc % 12));

    struct Candidate {
        std::array<uint8_t, 6> pitches{};
        uint8_t count = 0;
        uint64_t key = 0;
        double score = 1e9;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(64);
    std::vector<uint64_t> seen_keys;
    seen_keys.reserve(128);

    std::array<int, 6> choice{};
    choice.fill(-1);
    int dfs_nodes = 0;

    auto evalChoice = [&]() {
        int active = 0;
        int first_str = -1;
        int last_str = -1;
        int inner_mutes = 0;
        int min_fretted = 99;
        int max_fretted = -1;
        uint16_t covered = 0;
        std::array<uint8_t, 6> raw_pitches{};
        uint8_t raw_cnt = 0;

        for (int s = 0; s < 6; ++s) {
            const int f = choice[static_cast<size_t>(s)];
            if (f < 0) continue;
            ++active;
            if (first_str < 0) first_str = s;
            last_str = s;
            if (f > 0) {
                min_fretted = std::min(min_fretted, f);
                max_fretted = std::max(max_fretted, f);
            }
            const int p = std::clamp(kOpenStrings[static_cast<size_t>(s)] + f, 0, 127);
            covered |= static_cast<uint16_t>(1u << (p % 12));
            raw_pitches[raw_cnt++] = static_cast<uint8_t>(p);
        }

        if (active < min_strings) return;
        if (max_fretted >= 0 && (max_fretted - min_fretted) > 4) return;

        for (int s = first_str; s <= last_str; ++s) {
            if (choice[static_cast<size_t>(s)] < 0) ++inner_mutes;
        }

        // Insertion sort small fixed array (avoids GCC 15 spurious -Warray-bounds on std::sort)
        for (uint8_t i = 1; i < raw_cnt; ++i) {
            const uint8_t v = raw_pitches[i];
            uint8_t j = i;
            while (j > 0 && raw_pitches[j - 1] > v) {
                raw_pitches[j] = raw_pitches[j - 1];
                --j;
            }
            raw_pitches[j] = v;
        }
        uint8_t cnt = 0;
        std::array<uint8_t, 6> pitches{};
        uint64_t key = 0;
        for (uint8_t i = 0; i < raw_cnt; ++i) {
            if (cnt == 0 || pitches[cnt - 1] != raw_pitches[i]) {
                pitches[cnt] = raw_pitches[i];
                key = (key << 7) | static_cast<uint64_t>(raw_pitches[i] & 0x7F);
                ++cnt;
            }
        }
        key |= (static_cast<uint64_t>(cnt) << 48);
        if (cnt < static_cast<uint8_t>(min_strings)) return;

        int missing_pcs = 0;
        for (int pc : pcs) {
            if ((covered & static_cast<uint16_t>(1u << (pc % 12))) == 0) ++missing_pcs;
        }
        if (missing_pcs > 1 || (pcs.size() <= 3 && missing_pcs > 0)) return;
        if (std::find(seen_keys.begin(), seen_keys.end(), key) != seen_keys.end()) return;
        seen_keys.push_back(key);

        // Compute lowest_pc from the actual minimum pitch (handles open high string below fretted low string).
        const int lowest_pc = static_cast<int>(pitches[0]) % 12;

        double score = 0.0;
        score += static_cast<double>(missing_pcs) * 200.0;
        score += (lowest_pc == bass_pc) ? 0.0 : 40.0;
        score += static_cast<double>(inner_mutes) * 18.0;
        const int span = (max_fretted >= 0) ? (max_fretted - min_fretted) : 0;
        score += static_cast<double>(span) * 3.0;
        score += static_cast<double>(6 - active) * 2.0;

        if (params.voice_leading != VoiceLeadingMode::Off && prev_voicing && !prev_voicing->empty()) {
            double vl_cost = 0.0;
            for (uint8_t i = 0; i < cnt; ++i) {
                int best_d = 999;
                for (uint8_t q : *prev_voicing) {
                    best_d = std::min(best_d, std::abs(int(pitches[i]) - int(q)));
                }
                vl_cost += static_cast<double>(best_d);
            }
            for (uint8_t q : *prev_voicing) {
                int best_d = 999;
                for (uint8_t i = 0; i < cnt; ++i) {
                    best_d = std::min(best_d, std::abs(int(pitches[i]) - int(q)));
                }
                vl_cost += static_cast<double>(best_d);
            }
            score += vl_cost;
        }

        candidates.push_back({pitches, cnt, key, score});
    };

    // Build per-string valid fret lists (include open string 0 when lo_f == 0).
    std::array<std::array<int, 22>, 6> options{};
    std::array<uint8_t, 6> opt_cnt{};
    for (int s = 0; s < 6; ++s) {
        options[static_cast<size_t>(s)][opt_cnt[static_cast<size_t>(s)]++] = -1;
        for (int f = lo_f; f <= hi_f; ++f) {
            const int p = kOpenStrings[static_cast<size_t>(s)] + f;
            if ((chord_mask & static_cast<uint16_t>(1u << (p % 12))) != 0) {
                options[static_cast<size_t>(s)][opt_cnt[static_cast<size_t>(s)]++] = f;
            }
        }
    }

    auto dfs = [&](auto&& self, int s, int active, int min_f, int max_f) -> void {
        if (dfs_nodes >= kMaxDfsNodes) return;
        if (active + (6 - s) < min_strings) return;
        if (s == 6) {
            ++dfs_nodes;
            evalChoice();
            return;
        }
        const uint8_t nopts = opt_cnt[static_cast<size_t>(s)];
        for (uint8_t oi = 0; oi < nopts; ++oi) {
            if (dfs_nodes >= kMaxDfsNodes) return;
            const int f = options[static_cast<size_t>(s)][oi];
            int nmin = min_f;
            int nmax = max_f;
            if (f > 0) {
                nmin = std::min(nmin, f);
                nmax = std::max(nmax, f);
                if (nmax - nmin > 4) continue;
            }
            choice[static_cast<size_t>(s)] = f;
            self(self, s + 1, active + (f >= 0 ? 1 : 0), nmin, nmax);
        }
    };
    dfs(dfs, 0, 0, 99, -1);

    if (candidates.empty()) {
        return {};
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) {
                  if (std::abs(a.score - b.score) > 1e-6) return a.score < b.score;
                  return a.key < b.key;
              });

    const int top_k = static_cast<int>(std::min<size_t>(candidates.size(), 8));
    const int idx = ((eff_inv % top_k) + top_k) % top_k;
    const auto& best = candidates[static_cast<size_t>(idx)];
    return std::vector<uint8_t>(best.pitches.begin(), best.pitches.begin() + best.count);
}

}  // namespace

ChordVariationProcessor::ChordVariationProcessor(ChordVariationParams params) {
    setParams(params);
    active_groups_.reserve(32);
    pending_strums_.reserve(64);
}

Tick ChordVariationProcessor::nextEventTick(Tick after_tick, const ProcessorContext&) const noexcept {
    if (!enabled_) {
        return -1;
    }
    Tick earliest = -1;
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        const auto& cl = pending_clusters_[ch];
        if (cl.active && cl.due_tick > after_tick && (earliest < 0 || cl.due_tick < earliest)) {
            earliest = cl.due_tick;
        }
    }
    for (const auto& ps : pending_strums_) {
        if (ps.due_tick > after_tick && (earliest < 0 || ps.due_tick < earliest)) {
            earliest = ps.due_tick;
        }
    }
    return earliest;
}

std::unique_ptr<IMidiProcessor> ChordVariationProcessor::clone() const {
    auto copy = std::make_unique<ChordVariationProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

std::vector<ProcessorParamSpec> ChordVariationProcessor::modulatableParams() const {
    return {
        {"style", "Voicing Style", ParamControlKind::Combo, 0, 10, true, voicingStyleNamesVec()},
        {"voice_leading", "Voice Leading", ParamControlKind::Combo, 0, 2, true,
         {"Off", "Smooth (All)", "Smooth (Keep Bass)"}},
        {"variation_mode", "Variation", ParamControlKind::Combo, 0, 2, true,
         {"Fixed", "Cycle Inversions", "Seeded Random"}},
        {"inversion_offset", "Inversion Offset", ParamControlKind::Numeric, -3, 3, true, {}},
        {"min_pitch", "Pitch Range Min", ParamControlKind::Numeric, 0, 127, true, {}},
        {"max_pitch", "Pitch Range Max", ParamControlKind::Numeric, 0, 127, true, {}},
        {"guitar_min_fret", "Guitar Fret Min", ParamControlKind::Numeric, 0, 15, true, {}},
        {"guitar_max_fret", "Guitar Fret Max", ParamControlKind::Numeric, 3, 20, true, {}},
        {"cluster_window_ticks", "Cluster Window (t)", ParamControlKind::Numeric, 0, 60, true, {}},
        {"strum_ticks", "Strum (ticks)", ParamControlKind::Numeric, 0, 240, true, {}},
        {"strum_down", "Strum Down", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"random_seed", "Random Seed", ParamControlKind::Numeric, 0, 999999, true, {}},
    };
}

bool ChordVariationProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "style") {
        params_.style = static_cast<VoicingStyle>(std::clamp(iv, 0, static_cast<int>(VoicingStyle::Quartal)));
        return true;
    }
    if (param_id == "voice_leading") {
        params_.voice_leading = static_cast<VoiceLeadingMode>(std::clamp(iv, 0, 2));
        return true;
    }
    if (param_id == "variation_mode") {
        params_.variation_mode = static_cast<VariationMode>(std::clamp(iv, 0, 2));
        return true;
    }
    if (param_id == "inversion_offset") {
        params_.inversion_offset = std::clamp(iv, -3, 3);
        return true;
    }
    if (param_id == "min_pitch") {
        params_.min_pitch = static_cast<uint8_t>(std::clamp(iv, 0, 127));
        return true;
    }
    if (param_id == "max_pitch") {
        params_.max_pitch = static_cast<uint8_t>(std::clamp(iv, 0, 127));
        return true;
    }
    if (param_id == "guitar_min_fret") {
        params_.guitar_min_fret = std::clamp(iv, 0, 15);
        params_.guitar_max_fret = std::clamp(std::max(params_.guitar_max_fret, params_.guitar_min_fret + 3), 3, 20);
        return true;
    }
    if (param_id == "guitar_max_fret") {
        params_.guitar_max_fret = std::clamp(std::max(iv, params_.guitar_min_fret + 3), 3, 20);
        return true;
    }
    if (param_id == "cluster_window_ticks") {
        params_.cluster_window_ticks = std::clamp<Tick>(iv, 0, 60);
        return true;
    }
    if (param_id == "strum_ticks") {
        params_.strum_ticks = std::clamp<Tick>(iv, 0, 240);
        return true;
    }
    if (param_id == "strum_down") {
        params_.strum_down = (value >= 0.5);
        return true;
    }
    if (param_id == "random_seed") {
        params_.random_seed = static_cast<uint32_t>(std::clamp(iv, 0, 999999));
        rng_state_ = params_.random_seed ? params_.random_seed : 12345u;
        return true;
    }
    return false;
}

void ChordVariationProcessor::setParams(const ChordVariationParams& params) noexcept {
    params_ = params;
    params_.min_pitch = static_cast<uint8_t>(std::clamp<int>(params_.min_pitch, 0, 127));
    params_.max_pitch = static_cast<uint8_t>(std::clamp<int>(params_.max_pitch, 0, 127));
    params_.inversion_offset = std::clamp(params_.inversion_offset, -3, 3);
    params_.guitar_min_fret = std::clamp(params_.guitar_min_fret, 0, 15);
    params_.guitar_max_fret = std::clamp(std::max(params_.guitar_max_fret, params_.guitar_min_fret + 3), 3, 20);
    params_.cluster_window_ticks = std::clamp<Tick>(params_.cluster_window_ticks, 0, 60);
    params_.strum_ticks = std::clamp<Tick>(params_.strum_ticks, 0, 240);
    rng_state_ = params_.random_seed ? params_.random_seed : 12345u;
}

uint32_t ChordVariationProcessor::nextRandom() noexcept {
    return lcgStep(rng_state_);
}

std::vector<uint8_t> ChordVariationProcessor::computeVoicing(const std::vector<uint8_t>& input_pitches,
                                                             const ChordVariationParams& params,
                                                             const std::vector<uint8_t>* prev_voicing,
                                                             int dynamic_inv_delta,
                                                             uint32_t* rng_state) {
    std::vector<uint8_t> sorted_in = input_pitches;
    std::sort(sorted_in.begin(), sorted_in.end());
    sorted_in.erase(std::unique(sorted_in.begin(), sorted_in.end()), sorted_in.end());
    if (sorted_in.size() < 2) {
        return sorted_in;
    }

    const int bass_pitch = static_cast<int>(sorted_in.front());
    const int bass_pc = bass_pitch % 12;

    std::vector<int> pcs;
    pcs.reserve(sorted_in.size());
    for (uint8_t p : sorted_in) {
        const int pc = static_cast<int>(p) % 12;
        if (std::find(pcs.begin(), pcs.end(), pc) == pcs.end()) {
            pcs.push_back(pc);
        }
    }
    std::sort(pcs.begin(), pcs.end(), [bass_pc](int a, int b) {
        return ((a - bass_pc + 12) % 12) < ((b - bass_pc + 12) % 12);
    });

    const int min_p = static_cast<int>(std::min(params.min_pitch, params.max_pitch));
    const int max_p = static_cast<int>(std::max(params.min_pitch, params.max_pitch));

    int eff_inv = params.inversion_offset + dynamic_inv_delta;
    if (params.variation_mode == VariationMode::SeededRandom && rng_state != nullptr) {
        eff_inv += static_cast<int>(lcgStep(*rng_state) % 4u);
    }

    if (params.style == VoicingStyle::GuitarFretboard) {
        auto gf = solveGuitarFretboard(pcs, bass_pc, params, prev_voicing, eff_inv);
        if (!gf.empty()) {
            return gf;
        }
        // Fallback to Drop2 if no playable fingering exists in the configured fret window.
    }

    const VoicingStyle eff_style = (params.style == VoicingStyle::GuitarFretboard)
                                       ? VoicingStyle::Drop2
                                       : params.style;

    std::vector<int> chosen;
    if (params.voice_leading != VoiceLeadingMode::Off && prev_voicing && !prev_voicing->empty()) {
        const int max_invs = std::max(1, static_cast<int>(pcs.size()));
        double best_cost = 1e18;
        bool found_bass_kept = false;

        auto considerCandidate = [&](const std::vector<int>& cand) {
            if (cand.empty()) return;
            const bool keeps_bass = ((cand.front() % 12) == bass_pc);
            if (params.voice_leading == VoiceLeadingMode::SmoothKeepBass) {
                if (found_bass_kept && !keeps_bass) return;
                const double c = symmetricVoiceLeadingCost(cand, *prev_voicing, min_p, max_p);
                if ((!found_bass_kept && keeps_bass) || c < best_cost) {
                    found_bass_kept = keeps_bass;
                    best_cost = c;
                    chosen = cand;
                }
            } else {
                const double c = symmetricVoiceLeadingCost(cand, *prev_voicing, min_p, max_p);
                if (c < best_cost) {
                    best_cost = c;
                    chosen = cand;
                }
            }
        };

        for (int inv = 0; inv < max_invs; ++inv) {
            for (int oct = -2; oct <= 2; ++oct) {
                auto cand = buildStyleCandidate(pcs, bass_pitch, bass_pc, eff_style,
                                                inv + eff_inv, min_p, max_p, oct);
                considerCandidate(cand);
            }
        }
    } else {
        chosen = buildStyleCandidate(pcs, bass_pitch, bass_pc, eff_style,
                                     eff_inv, min_p, max_p, 0);
    }

    std::vector<uint8_t> out;
    out.reserve(chosen.size());
    for (int p : chosen) {
        const uint8_t cp = clampPitch(p);
        if (out.empty() || out.back() != cp) {
            out.push_back(cp);
        }
    }
    return out;
}

bool ChordVariationProcessor::isOutputPitchHeldByOther(uint8_t ch,
                                                       uint8_t out_pitch,
                                                       uint64_t exclude_group_id) const noexcept {
    for (const auto& g : active_groups_) {
        if (g.group_id == exclude_group_id || g.channel != ch) continue;
        for (uint8_t p : g.output_pitches) {
            if (p == out_pitch) return true;
        }
    }
    return false;
}

bool ChordVariationProcessor::isOutputPitchSounding(uint8_t ch, uint8_t out_pitch) const noexcept {
    for (const auto& g : active_groups_) {
        if (g.channel != ch) continue;
        for (uint8_t p : g.output_pitches) {
            if (p == out_pitch) return true;
        }
    }
    return false;
}

void ChordVariationProcessor::releaseSourcePitch(uint8_t ch,
                                                   uint8_t in_pitch,
                                                   Tick tick,
                                                   std::vector<TimedMidiMessage>& out) {
    for (auto it = active_groups_.begin(); it != active_groups_.end();) {
        if (it->channel != ch) {
            ++it;
            continue;
        }
        auto& srcs = it->source_pitches;
        srcs.erase(std::remove(srcs.begin(), srcs.end(), in_pitch), srcs.end());
        if (srcs.empty()) {
            const uint64_t gid = it->group_id;
            pending_strums_.erase(
                std::remove_if(pending_strums_.begin(), pending_strums_.end(),
                               [gid](const PendingStrum& ps) { return ps.group_id == gid; }),
                pending_strums_.end());
            for (uint8_t out_p : it->output_pitches) {
                if (!isOutputPitchHeldByOther(ch, out_p, gid)) {
                    out.push_back({tick, MidiMessage::noteOff(ch, out_p, 0)});
                }
            }
            it = active_groups_.erase(it);
        } else {
            ++it;
        }
    }
}

void ChordVariationProcessor::flushCluster(uint8_t ch, Tick emit_tick, std::vector<TimedMidiMessage>& out) {
    auto& cluster = pending_clusters_[ch];
    if (!cluster.active || cluster.notes.empty()) {
        cluster.active = false;
        cluster.notes.clear();
        return;
    }

    std::vector<uint8_t> in_pitches;
    in_pitches.reserve(cluster.notes.size());
    uint32_t vel_sum = 0;
    for (const auto& pn : cluster.notes) {
        in_pitches.push_back(pn.pitch);
        vel_sum += pn.velocity;
    }
    const uint8_t avg_vel = static_cast<uint8_t>(std::clamp<uint32_t>(
        vel_sum / static_cast<uint32_t>(cluster.notes.size()), 1, 127));

    cluster.active = false;
    cluster.notes.clear();

    std::vector<uint8_t> voiced;
    if (in_pitches.size() < 2) {
        voiced = in_pitches;
    } else {
        int dyn_inv = 0;
        if (params_.variation_mode == VariationMode::CycleInversions) {
            dyn_inv = static_cast<int>(chord_counter_);
        }
        const std::vector<uint8_t>* prev = prev_voicing_[ch].empty() ? nullptr : &prev_voicing_[ch];
        voiced = computeVoicing(in_pitches, params_, prev, dyn_inv, &rng_state_);
        prev_voicing_[ch] = voiced;
        ++chord_counter_;
    }

    if (voiced.empty()) {
        return;
    }

    std::vector<uint8_t> emit_order = voiced;
    if (params_.strum_down) {
        std::reverse(emit_order.begin(), emit_order.end());
    }

    ActiveGroup grp;
    grp.group_id = next_group_id_++;
    grp.channel = ch;
    grp.source_pitches = std::move(in_pitches);

    for (size_t i = 0; i < emit_order.size(); ++i) {
        const uint8_t p = emit_order[i];
        if (params_.strum_ticks <= 0 || i == 0) {
            if (isOutputPitchSounding(ch, p)) {
                out.push_back({emit_tick, MidiMessage::noteOff(ch, p, 0)});
            }
            out.push_back({emit_tick, MidiMessage::noteOn(ch, p, avg_vel)});
            grp.output_pitches.push_back(p);
        } else {
            pending_strums_.push_back({emit_tick + static_cast<Tick>(i) * params_.strum_ticks,
                                       grp.group_id, ch, p, avg_vel});
        }
    }

    active_groups_.push_back(std::move(grp));
}

void ChordVariationProcessor::processInput(const MidiMessage& msg,
                                           Tick tick,
                                           const ProcessorContext&,
                                           std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }

    const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
    const uint8_t in_pitch = static_cast<uint8_t>(msg.data1 & 0x7F);

    if (isNoteOnMsg(msg)) {
        auto& cluster = pending_clusters_[ch];
        if (cluster.active && tick > cluster.due_tick) {
            flushCluster(ch, cluster.due_tick, out);
        }
        releaseSourcePitch(ch, in_pitch, tick, out);

        if (!cluster.active) {
            cluster.active = true;
            cluster.start_tick = tick;
            cluster.due_tick = tick + params_.cluster_window_ticks;
        }
        bool updated = false;
        for (auto& pn : cluster.notes) {
            if (pn.pitch == in_pitch) {
                pn.velocity = msg.data2;
                updated = true;
                break;
            }
        }
        if (!updated) {
            cluster.notes.push_back({in_pitch, msg.data2});
        }
    } else if (isNoteOffMsg(msg)) {
        auto& cluster = pending_clusters_[ch];
        if (cluster.active) {
            bool in_cluster = false;
            for (const auto& pn : cluster.notes) {
                if (pn.pitch == in_pitch) {
                    in_cluster = true;
                    break;
                }
            }
            if (in_cluster) {
                flushCluster(ch, std::min(tick, cluster.due_tick), out);
            }
        }
        releaseSourcePitch(ch, in_pitch, tick, out);
    } else {
        out.push_back({tick, msg});
    }
}

void ChordVariationProcessor::advance(Tick from_tick,
                                      Tick to_tick,
                                      const ProcessorContext&,
                                      std::vector<TimedMidiMessage>& out) {
    if (!enabled_ || to_tick <= from_tick) {
        return;
    }

    // Flush any pending chord cluster whose aggregation window has elapsed.
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        auto& cluster = pending_clusters_[ch];
        if (cluster.active && cluster.due_tick < to_tick) {
            const Tick emit_tick = (params_.cluster_window_ticks == 0)
                                       ? std::max(from_tick, cluster.start_tick)
                                       : std::clamp(cluster.due_tick, from_tick, to_tick - 1);
            flushCluster(ch, emit_tick, out);
        }
    }

    if (pending_strums_.empty()) {
        return;
    }

    std::stable_sort(pending_strums_.begin(), pending_strums_.end(),
                     [](const PendingStrum& a, const PendingStrum& b) { return a.due_tick < b.due_tick; });

    size_t keep_idx = 0;
    for (size_t i = 0; i < pending_strums_.size(); ++i) {
        const auto& ps = pending_strums_[i];
        if (ps.due_tick < to_tick) {
            const Tick emit_tick = std::max(from_tick, ps.due_tick);
            for (auto& g : active_groups_) {
                if (g.group_id == ps.group_id) {
                    if (isOutputPitchSounding(ps.channel, ps.pitch)) {
                        out.push_back({emit_tick, MidiMessage::noteOff(ps.channel, ps.pitch, 0)});
                    }
                    out.push_back({emit_tick, MidiMessage::noteOn(ps.channel, ps.pitch, ps.velocity)});
                    g.output_pitches.push_back(ps.pitch);
                    break;
                }
            }
        } else {
            pending_strums_[keep_idx++] = ps;
        }
    }
    pending_strums_.resize(keep_idx);
}

void ChordVariationProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    for (auto& c : pending_clusters_) {
        c.active = false;
        c.notes.clear();
    }
    pending_strums_.clear();
    std::array<std::array<bool, kNumNotes>, kNumChannels> released{};
    for (const auto& g : active_groups_) {
        for (uint8_t p : g.output_pitches) {
            if (!released[g.channel][p]) {
                released[g.channel][p] = true;
                out.push_back({tick, MidiMessage::noteOff(g.channel, p, 0)});
            }
        }
    }
    active_groups_.clear();
    for (auto& pv : prev_voicing_) {
        pv.clear();
    }
    chord_counter_ = 0;
    rng_state_ = params_.random_seed ? params_.random_seed : 12345u;
}

// ===========================================================================
// ChordOptimizerProcessor (Whole-Block Viterbi / Cyclic-DP Voice Leading)
// ===========================================================================
namespace {

enum class CoStyleTag : uint8_t {
    Close = 0,
    Open,
    Drop2,
    Drop3,
    PianoSplit,
    Original
};

struct CoCandidate {
    std::vector<uint8_t> pitches;
    CoStyleTag style_tag = CoStyleTag::Close;
    double unary_cost = 0.0;
};

std::vector<std::string> chordOptPresetNamesVec() {
    return {"Balanced Pop", "Jazz Smooth", "Open Cinematic", "Tight Comp", "Piano Ballad", "Custom"};
}

std::vector<std::string> chordOptVoicingPoolNamesVec() {
    return {"Auto Mix", "Close Only", "Open & Spread", "Drop-2 / Drop-3", "Piano Split"};
}

std::vector<std::string> chordOptBassStrategyNamesVec() {
    return {"Keep Root Bass", "Smooth Slash", "Free Inversion"};
}

std::vector<std::string> chordOptTopContourNamesVec() {
    return {"Smooth", "Arch", "Ascending", "Descending"};
}

double coLowIntervalPenalty(const std::vector<uint8_t>& pitches) noexcept {
    if (pitches.size() < 2) return 0.0;
    double penalty = 0.0;
    for (size_t i = 0; i + 1 < pitches.size(); ++i) {
        const int low = static_cast<int>(pitches[i]);
        const int gap = static_cast<int>(pitches[i + 1]) - low;
        if (gap <= 0) continue;
        if (low < 48) {
            if (gap <= 2) penalty += 30.0;
            else if (gap <= 4) penalty += 22.0;
            else if (gap <= 6) penalty += 10.0;
        } else if (low <= 51) {
            if (gap <= 2) penalty += 18.0;
            else if (gap <= 4) penalty += 15.0;
        } else if (low <= 54) {
            if (gap <= 2) penalty += 18.0;
            else if (gap <= 4) penalty += 10.0;
        } else if (low <= 59) {
            if (gap <= 2) penalty += 6.0;
        }
    }
    return penalty;
}

bool coHasLowIntervalViolation(const std::vector<uint8_t>& pitches) noexcept {
    return coLowIntervalPenalty(pitches) >= 10.0;
}

std::vector<int> coStackCloseFromInversion(const std::vector<int>& pcs, int inv, int base_octave) {
    const int m = static_cast<int>(pcs.size());
    if (m <= 0) return {};
    const int start_idx = ((inv % m) + m) % m;
    std::vector<int> out;
    out.reserve(static_cast<size_t>(m));
    int prev = (base_octave * 12) + pcs[static_cast<size_t>(start_idx)];
    out.push_back(prev);
    for (int i = 1; i < m; ++i) {
        const int pc = pcs[static_cast<size_t>((start_idx + i) % m)];
        int next = prev + ((pc - (prev % 12) + 12) % 12);
        if (next <= prev) next += 12;
        out.push_back(next);
        prev = next;
    }
    return out;
}

std::vector<uint8_t> coFinalizeInts(std::vector<int> vals, int lo, int hi) {
    if (vals.empty()) return {};
    std::sort(vals.begin(), vals.end());
    vals.erase(std::unique(vals.begin(), vals.end()), vals.end());
    if (vals.front() < lo || vals.back() > hi) return {};
    std::vector<uint8_t> out;
    out.reserve(vals.size());
    for (int v : vals) {
        out.push_back(static_cast<uint8_t>(v));
    }
    return out;
}

int coMotionBetween(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) noexcept {
    if (a.empty() || b.empty()) return 0;
    if (a.size() == b.size()) {
        int total = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            total += std::abs(static_cast<int>(b[i]) - static_cast<int>(a[i]));
        }
        return total;
    }
    int total = 0;
    for (uint8_t pa : a) {
        int best = 999;
        for (uint8_t pb : b) {
            best = std::min(best, std::abs(static_cast<int>(pb) - static_cast<int>(pa)));
        }
        total += best;
    }
    for (uint8_t pb : b) {
        int best = 999;
        for (uint8_t pa : a) {
            best = std::min(best, std::abs(static_cast<int>(pb) - static_cast<int>(pa)));
        }
        total += best;
    }
    return total / 2;
}

int coCountCommonTones(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) noexcept {
    int common = 0;
    for (uint8_t pa : a) {
        if (std::find(b.begin(), b.end(), pa) != b.end()) {
            ++common;
        }
    }
    return common;
}

double coUnaryCost(const CoCandidate& cand,
                   int chord_idx,
                   int chord_count,
                   int bass_pc,
                   const ChordOptimizerParams& p) noexcept {
    const auto& v = cand.pitches;
    if (v.empty()) return 1e9;
    double cost = 0.0;

    // 1. Register center comfort (for PianoSplit, evaluate mean of upper voices so LH bass is free).
    double mean_p = 0.0;
    if (cand.style_tag == CoStyleTag::PianoSplit && v.size() >= 3) {
        for (size_t i = 1; i < v.size(); ++i) mean_p += static_cast<double>(v[i]);
        mean_p /= static_cast<double>(v.size() - 1);
    } else {
        for (uint8_t note : v) mean_p += static_cast<double>(note);
        mean_p /= static_cast<double>(v.size());
    }
    const double dc = mean_p - static_cast<double>(p.target_center);
    cost += 0.35 * std::abs(dc) + 0.015 * dc * dc;

    // 2. Spread vs openness target.
    const double spread = static_cast<double>(v.back()) - static_cast<double>(v.front());
    double ideal_spread = 7.0 + 14.0 * (static_cast<double>(p.openness_pct) / 100.0);
    if (cand.style_tag == CoStyleTag::PianoSplit || p.voicing_pool == ChordOptVoicingPool::PianoSplit) {
        ideal_spread += 5.0;
    }
    cost += 0.25 * std::abs(spread - ideal_spread);

    // 3. Low-Interval Limit anti-mud guard.
    if (p.low_interval_guard) {
        cost += coLowIntervalPenalty(v);
    }

    // 4. Bass strategy preference.
    const bool is_root_bass = ((static_cast<int>(v.front()) % 12) == bass_pc);
    if (p.bass_strategy == ChordOptBassStrategy::SmoothSlash && !is_root_bass) {
        cost += 3.5;
        const int bass_rel = (static_cast<int>(v.front()) % 12 - bass_pc + 12) % 12;
        if (bass_rel == 7) {
            cost += 1.5;  // Slight extra cost for second inversion (5th in bass).
        }
    }

    // 5. Optional top-note contour curve (disabled when top melody is locked).
    if (!p.keep_top_melody && chord_count >= 2 && p.top_contour != ChordOptTopContour::Smooth) {
        const double t = static_cast<double>(chord_idx) / static_cast<double>(chord_count - 1);
        const double base_top = static_cast<double>(p.target_center) + 0.5 * ideal_spread;
        double target_top = base_top;
        if (p.top_contour == ChordOptTopContour::Arch) {
            target_top = base_top + 6.0 * std::sin(3.14159265358979323846 * t) - 2.0;
        } else if (p.top_contour == ChordOptTopContour::Ascending) {
            target_top = base_top - 4.0 + 9.0 * t;
        } else if (p.top_contour == ChordOptTopContour::Descending) {
            target_top = base_top + 4.0 - 9.0 * t;
        }
        const double dt = static_cast<double>(v.back()) - target_top;
        cost += 0.45 * std::abs(dt);
    }

    return cost;
}

double coTransitionCost(const std::vector<uint8_t>& prev,
                        const std::vector<uint8_t>& curr,
                        const ChordOptimizerParams& p) noexcept {
    if (prev.empty() || curr.empty()) return 0.0;
    double cost = 0.0;
    const double vl_scale = 0.4 + 1.2 * (static_cast<double>(p.common_tone_weight_pct) / 100.0);

    // 1. Voice-leading distance.
    if (prev.size() == curr.size()) {
        for (size_t i = 0; i < prev.size(); ++i) {
            const int d = std::abs(static_cast<int>(curr[i]) - static_cast<int>(prev[i]));
            const double w = (i == 0 && p.bass_strategy == ChordOptBassStrategy::KeepRootBass) ? 0.6 : 1.0;
            if (d == 0) {
                cost -= 1.5 * vl_scale * w;
            } else if (d <= 2) {
                cost += static_cast<double>(d) * 0.9 * vl_scale * w;
            } else if (d <= 4) {
                cost += static_cast<double>(d) * 1.45 * vl_scale * w;
            } else {
                cost += (static_cast<double>(d) * 1.8 + 0.15 * static_cast<double>(d * d)) * vl_scale * w;
            }
        }
    } else {
        double sym = 0.0;
        for (uint8_t pa : prev) {
            int best = 999;
            for (uint8_t pb : curr) {
                best = std::min(best, std::abs(static_cast<int>(pb) - static_cast<int>(pa)));
            }
            sym += (best == 0) ? (-1.2) : (static_cast<double>(best) * 1.1);
        }
        for (uint8_t pb : curr) {
            int best = 999;
            for (uint8_t pa : prev) {
                best = std::min(best, std::abs(static_cast<int>(pb) - static_cast<int>(pa)));
            }
            sym += (best == 0) ? (-1.2) : (static_cast<double>(best) * 1.1);
        }
        cost += 0.5 * sym * vl_scale;
    }

    // 2. Outer-voice counterpoint & parallel fifths/octaves soft guard.
    const int d_bass = static_cast<int>(curr.front()) - static_cast<int>(prev.front());
    const int d_top = static_cast<int>(curr.back()) - static_cast<int>(prev.back());
    if ((d_bass > 0 && d_top < 0) || (d_bass < 0 && d_top > 0)) {
        cost -= 1.8;
    } else if ((d_bass == 0 && d_top != 0) || (d_bass != 0 && d_top == 0)) {
        cost -= 0.8;
    }
    if ((d_bass > 0 && d_top > 0) || (d_bass < 0 && d_top < 0)) {
        const int prev_iv = (static_cast<int>(prev.back()) - static_cast<int>(prev.front())) % 12;
        const int curr_iv = (static_cast<int>(curr.back()) - static_cast<int>(curr.front())) % 12;
        if ((prev_iv == 0 && curr_iv == 0) || (prev_iv == 7 && curr_iv == 7)) {
            cost += 5.5;
        }
    }

    // 3. SmoothSlash stepwise bass bonus.
    if (p.bass_strategy == ChordOptBassStrategy::SmoothSlash) {
        const int abs_db = std::abs(d_bass);
        if (abs_db == 1 || abs_db == 2) {
            cost -= 2.2;
        }
    }

    // 4. Soprano smoothness & contour direction when top melody isn't locked.
    if (!p.keep_top_melody) {
        const int abs_dt = std::abs(d_top);
        if (abs_dt >= 5) {
            cost += 0.35 * static_cast<double>(abs_dt - 4);
        }
        if (p.top_contour == ChordOptTopContour::Ascending && d_top < 0) {
            cost += 0.8 * static_cast<double>(-d_top);
        } else if (p.top_contour == ChordOptTopContour::Descending && d_top > 0) {
            cost += 0.8 * static_cast<double>(d_top);
        }
    }

    // 5. Spread continuity & voice crossing penalty.
    const int sp_prev = static_cast<int>(prev.back()) - static_cast<int>(prev.front());
    const int sp_curr = static_cast<int>(curr.back()) - static_cast<int>(curr.front());
    cost += 0.15 * std::abs(sp_curr - sp_prev);
    if (curr.front() >= prev.back() || curr.back() <= prev.front()) {
        cost += 2.0;
    }

    return cost;
}

std::vector<CoCandidate> coGenerateBaseVoicings(const std::vector<int>& pcs,
                                                int lo,
                                                int hi,
                                                ChordOptVoicingPool pool) {
    std::vector<CoCandidate> raw;
    if (pcs.empty() || lo > hi) return raw;
    const int m = static_cast<int>(pcs.size());
    const int min_oct = std::max(0, (lo / 12) - 1);
    const int max_oct = std::min(10, (hi / 12) + 1);

    const bool allow_close = (pool == ChordOptVoicingPool::AutoMix || pool == ChordOptVoicingPool::CloseOnly);
    const bool allow_open = (pool == ChordOptVoicingPool::AutoMix || pool == ChordOptVoicingPool::OpenSpread);
    const bool allow_drop = (pool == ChordOptVoicingPool::AutoMix || pool == ChordOptVoicingPool::Drop2Drop3);
    const bool allow_split = (pool == ChordOptVoicingPool::AutoMix || pool == ChordOptVoicingPool::PianoSplit);

    auto pushUnique = [&](std::vector<uint8_t> pitches, CoStyleTag tag) {
        if (pitches.empty()) return;
        for (const auto& existing : raw) {
            if (existing.pitches == pitches) return;
        }
        raw.push_back({std::move(pitches), tag, 0.0});
    };

    for (int inv = 0; inv < m; ++inv) {
        for (int oct = min_oct; oct <= max_oct; ++oct) {
            const auto close = coStackCloseFromInversion(pcs, inv, oct);
            if (close.empty()) continue;

            if (allow_close) {
                pushUnique(coFinalizeInts(close, lo, hi), CoStyleTag::Close);
            }
            if (allow_open) {
                if (m == 3) {
                    std::vector<int> open = {close[0], close[2], close[1] + 12};
                    pushUnique(coFinalizeInts(open, lo, hi), CoStyleTag::Open);
                } else if (m >= 4) {
                    std::vector<int> alt_open = close;
                    for (int i = 1; i < m; i += 2) {
                        alt_open[static_cast<size_t>(i)] += 12;
                    }
                    pushUnique(coFinalizeInts(alt_open, lo, hi), CoStyleTag::Open);

                    std::vector<int> wide_open = close;
                    for (int i = 2; i < m; ++i) {
                        wide_open[static_cast<size_t>(i)] += 12;
                    }
                    pushUnique(coFinalizeInts(wide_open, lo, hi), CoStyleTag::Open);
                }
            }
            if (allow_drop) {
                if (m >= 3) {
                    std::vector<int> d2 = close;
                    d2[static_cast<size_t>(m - 2)] -= 12;
                    pushUnique(coFinalizeInts(d2, lo, hi), CoStyleTag::Drop2);
                }
                if (m >= 4) {
                    std::vector<int> d3 = close;
                    d3[static_cast<size_t>(m - 3)] -= 12;
                    pushUnique(coFinalizeInts(d3, lo, hi), CoStyleTag::Drop3);
                }
            }
        }
    }

    if (allow_split && m >= 2) {
        const int bass_pc = pcs.front();
        std::vector<int> rh_pcs = (m >= 4)
                                      ? std::vector<int>(pcs.begin() + 1, pcs.end())
                                      : pcs;
        const int rh_m = static_cast<int>(rh_pcs.size());
        for (int lh_oct = min_oct; lh_oct <= max_oct; ++lh_oct) {
            const int lh = lh_oct * 12 + bass_pc;
            if (lh < lo || lh > hi - 5) continue;
            for (int inv = 0; inv < rh_m; ++inv) {
                for (int rh_oct = lh_oct; rh_oct <= max_oct; ++rh_oct) {
                    const auto rh = coStackCloseFromInversion(rh_pcs, inv, rh_oct);
                    if (rh.empty() || rh.front() < lh + 5 || rh.back() > hi) continue;
                    std::vector<int> combined;
                    combined.reserve(1 + rh.size());
                    combined.push_back(lh);
                    combined.insert(combined.end(), rh.begin(), rh.end());
                    pushUnique(coFinalizeInts(combined, lo, hi), CoStyleTag::PianoSplit);

                    if (rh_m >= 4) {
                        std::vector<int> rh_d2 = rh;
                        rh_d2[static_cast<size_t>(rh_m - 2)] -= 12;
                        std::sort(rh_d2.begin(), rh_d2.end());
                        if (rh_d2.front() >= lh + 5 && rh_d2.back() <= hi) {
                            std::vector<int> c2;
                            c2.reserve(1 + rh_d2.size());
                            c2.push_back(lh);
                            c2.insert(c2.end(), rh_d2.begin(), rh_d2.end());
                            pushUnique(coFinalizeInts(c2, lo, hi), CoStyleTag::PianoSplit);
                        }
                    }
                }
            }
        }
    }

    return raw;
}

std::vector<CoCandidate> coBuildCandidatesForChord(const std::vector<uint8_t>& orig_pitches,
                                                   int chord_idx,
                                                   int chord_count,
                                                   const ChordOptimizerParams& p) {
    const int lo = static_cast<int>(std::min(p.min_pitch, p.max_pitch));
    const int hi = static_cast<int>(std::max(p.min_pitch, p.max_pitch));
    const int bass_pc = static_cast<int>(orig_pitches.front()) % 12;

    std::vector<CoCandidate> cands;
    if (p.keep_top_melody && orig_pitches.size() >= 2) {
        const uint8_t fixed_top = orig_pitches.back();
        const int top_i = static_cast<int>(fixed_top);
        const int acc_hi = std::min(hi, top_i - 1);
        const int acc_lo = std::min(lo, acc_hi);
        const int acc_bass_pc = static_cast<int>(orig_pitches.front()) % 12;

        std::vector<int> acc_pcs;
        for (size_t i = 0; i + 1 < orig_pitches.size(); ++i) {
            const int pc = static_cast<int>(orig_pitches[i]) % 12;
            if (std::find(acc_pcs.begin(), acc_pcs.end(), pc) == acc_pcs.end()) {
                acc_pcs.push_back(pc);
            }
        }
        std::sort(acc_pcs.begin(), acc_pcs.end(), [acc_bass_pc](int a, int b) {
            return ((a - acc_bass_pc + 12) % 12) < ((b - acc_bass_pc + 12) % 12);
        });

        if (!acc_pcs.empty() && acc_lo <= acc_hi) {
            auto acc_cands = coGenerateBaseVoicings(acc_pcs, acc_lo, acc_hi, p.voicing_pool);
            for (auto& ac : acc_cands) {
                ac.pitches.push_back(fixed_top);
                std::sort(ac.pitches.begin(), ac.pitches.end());
                ac.pitches.erase(std::unique(ac.pitches.begin(), ac.pitches.end()), ac.pitches.end());
                if (ac.pitches.back() != fixed_top) continue;
                bool dup = false;
                for (const auto& ex : cands) {
                    if (ex.pitches == ac.pitches) { dup = true; break; }
                }
                if (!dup) cands.push_back(std::move(ac));
            }
        }
        // Always include the original voicing (guaranteed locked top melody).
        bool has_orig = false;
        for (const auto& ex : cands) {
            if (ex.pitches == orig_pitches) { has_orig = true; break; }
        }
        if (!has_orig) {
            cands.push_back({orig_pitches, CoStyleTag::Original, 0.0});
        }
    } else {
        std::vector<int> pcs;
        for (uint8_t note : orig_pitches) {
            const int pc = static_cast<int>(note) % 12;
            if (std::find(pcs.begin(), pcs.end(), pc) == pcs.end()) {
                pcs.push_back(pc);
            }
        }
        std::sort(pcs.begin(), pcs.end(), [bass_pc](int a, int b) {
            return ((a - bass_pc + 12) % 12) < ((b - bass_pc + 12) % 12);
        });
        cands = coGenerateBaseVoicings(pcs, lo, hi, p.voicing_pool);
    }

    if (p.bass_strategy == ChordOptBassStrategy::KeepRootBass) {
        std::vector<CoCandidate> filtered;
        filtered.reserve(cands.size());
        for (auto& c : cands) {
            if (!c.pitches.empty() && (static_cast<int>(c.pitches.front()) % 12) == bass_pc) {
                filtered.push_back(std::move(c));
            }
        }
        if (!filtered.empty()) {
            cands = std::move(filtered);
        }
    }

    // Fallback: clamp/octave-shift original chord into [lo, hi] so no chord is ever dropped.
    if (cands.empty()) {
        std::vector<uint8_t> fb;
        fb.reserve(orig_pitches.size());
        for (uint8_t note : orig_pitches) {
            int x = static_cast<int>(note);
            while (x < lo && x + 12 <= hi) x += 12;
            while (x > hi && x - 12 >= lo) x -= 12;
            x = std::clamp(x, lo, hi);
            fb.push_back(static_cast<uint8_t>(x));
        }
        std::sort(fb.begin(), fb.end());
        fb.erase(std::unique(fb.begin(), fb.end()), fb.end());
        cands.push_back({std::move(fb), CoStyleTag::Original, 0.0});
    }

    for (auto& c : cands) {
        c.unary_cost = coUnaryCost(c, chord_idx, chord_count, bass_pc, p);
    }

    std::sort(cands.begin(), cands.end(), [](const CoCandidate& a, const CoCandidate& b) {
        if (std::abs(a.unary_cost - b.unary_cost) > 1e-6) return a.unary_cost < b.unary_cost;
        return a.pitches < b.pitches;
    });

    constexpr size_t kMaxCandidates = 40;
    if (cands.size() > kMaxCandidates) {
        if (p.voicing_pool == ChordOptVoicingPool::AutoMix) {
            // Preserve style diversity across Close/Open/Drop2/Drop3/PianoSplit.
            std::vector<CoCandidate> diverse;
            diverse.reserve(kMaxCandidates);
            std::array<int, 6> counts{};
            constexpr int kQuotaPerStyle = 8;
            std::vector<size_t> leftover;
            leftover.reserve(cands.size());
            for (size_t i = 0; i < cands.size(); ++i) {
                const auto tag_idx = static_cast<size_t>(cands[i].style_tag);
                if (counts[tag_idx] < kQuotaPerStyle && diverse.size() < kMaxCandidates) {
                    ++counts[tag_idx];
                    diverse.push_back(std::move(cands[i]));
                } else {
                    leftover.push_back(i);
                }
            }
            for (size_t idx : leftover) {
                if (diverse.size() >= kMaxCandidates) break;
                diverse.push_back(std::move(cands[idx]));
            }
            std::sort(diverse.begin(), diverse.end(), [](const CoCandidate& a, const CoCandidate& b) {
                if (std::abs(a.unary_cost - b.unary_cost) > 1e-6) return a.unary_cost < b.unary_cost;
                return a.pitches < b.pitches;
            });
            cands = std::move(diverse);
        } else {
            cands.resize(kMaxCandidates);
        }
    }

    return cands;
}

}  // namespace

ChordOptimizerProcessor::ChordOptimizerProcessor(ChordOptimizerParams params) {
    setParams(params);
}

ChordOptimizerParams ChordOptimizerProcessor::presetParams(ChordOptPreset preset) noexcept {
    ChordOptimizerParams p;
    p.preset = preset;
    p.cluster_window_ticks = 20;
    p.keep_top_melody = false;
    p.loop_aware = true;
    p.low_interval_guard = true;
    switch (preset) {
        case ChordOptPreset::BalancedPop:
            p.voicing_pool = ChordOptVoicingPool::AutoMix;
            p.bass_strategy = ChordOptBassStrategy::KeepRootBass;
            p.min_pitch = 48;
            p.max_pitch = 79;
            p.target_center = 60;
            p.openness_pct = 50;
            p.common_tone_weight_pct = 70;
            p.top_contour = ChordOptTopContour::Smooth;
            break;
        case ChordOptPreset::JazzSmooth:
            p.voicing_pool = ChordOptVoicingPool::Drop2Drop3;
            p.bass_strategy = ChordOptBassStrategy::SmoothSlash;
            p.min_pitch = 48;
            p.max_pitch = 77;
            p.target_center = 60;
            p.openness_pct = 60;
            p.common_tone_weight_pct = 85;
            p.top_contour = ChordOptTopContour::Smooth;
            break;
        case ChordOptPreset::OpenCinematic:
            p.voicing_pool = ChordOptVoicingPool::OpenSpread;
            p.bass_strategy = ChordOptBassStrategy::KeepRootBass;
            p.min_pitch = 43;
            p.max_pitch = 84;
            p.target_center = 62;
            p.openness_pct = 85;
            p.common_tone_weight_pct = 75;
            p.top_contour = ChordOptTopContour::Arch;
            break;
        case ChordOptPreset::TightComp:
            p.voicing_pool = ChordOptVoicingPool::CloseOnly;
            p.bass_strategy = ChordOptBassStrategy::FreeInversion;
            p.min_pitch = 53;
            p.max_pitch = 76;
            p.target_center = 64;
            p.openness_pct = 20;
            p.common_tone_weight_pct = 85;
            p.top_contour = ChordOptTopContour::Smooth;
            break;
        case ChordOptPreset::PianoBallad:
            p.voicing_pool = ChordOptVoicingPool::PianoSplit;
            p.bass_strategy = ChordOptBassStrategy::KeepRootBass;
            p.min_pitch = 36;
            p.max_pitch = 81;
            p.target_center = 60;
            p.openness_pct = 70;
            p.common_tone_weight_pct = 75;
            p.top_contour = ChordOptTopContour::Arch;
            break;
        case ChordOptPreset::Custom:
            p = presetParams(ChordOptPreset::BalancedPop);
            p.preset = ChordOptPreset::Custom;
            break;
    }
    return p;
}

void ChordOptimizerProcessor::setParams(const ChordOptimizerParams& params) noexcept {
    params_ = params;
    params_.min_pitch = static_cast<uint8_t>(std::clamp<int>(params_.min_pitch, 0, 127));
    params_.max_pitch = static_cast<uint8_t>(std::clamp<int>(params_.max_pitch, 0, 127));
    params_.target_center = static_cast<uint8_t>(std::clamp<int>(params_.target_center, 24, 108));
    params_.openness_pct = std::clamp(params_.openness_pct, 0, 100);
    params_.common_tone_weight_pct = std::clamp(params_.common_tone_weight_pct, 0, 100);
    params_.cluster_window_ticks = std::clamp<Tick>(params_.cluster_window_ticks, 0, 60);
}

std::unique_ptr<IMidiProcessor> ChordOptimizerProcessor::clone() const {
    auto copy = std::make_unique<ChordOptimizerProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

std::vector<ProcessorParamSpec> ChordOptimizerProcessor::modulatableParams() const {
    return {
        {"preset", "Style Preset", ParamControlKind::Combo, 0, 5, true, chordOptPresetNamesVec()},
        {"voicing_pool", "Voicing Pool", ParamControlKind::Combo, 0, 4, true, chordOptVoicingPoolNamesVec()},
        {"bass_strategy", "Bass Strategy", ParamControlKind::Combo, 0, 2, true, chordOptBassStrategyNamesVec()},
        {"min_pitch", "Pitch Range Min", ParamControlKind::Numeric, 0, 127, true, {}},
        {"max_pitch", "Pitch Range Max", ParamControlKind::Numeric, 0, 127, true, {}},
        {"target_center", "Target Center", ParamControlKind::Numeric, 24, 108, true, {}},
        {"openness_pct", "Openness (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"common_tone_weight_pct", "Common-Tone Weight (%)", ParamControlKind::Numeric, 0, 100, true, {}},
        {"top_contour", "Top Contour", ParamControlKind::Combo, 0, 3, true, chordOptTopContourNamesVec()},
        {"loop_aware", "Loop-Aware Wrap", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"low_interval_guard", "Low-Interval Guard", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"keep_top_melody", "Keep Top Melody", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"cluster_window_ticks", "Cluster Window (t)", ParamControlKind::Numeric, 0, 60, true, {}},
    };
}

bool ChordOptimizerProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "preset") {
        const auto pr = static_cast<ChordOptPreset>(std::clamp(iv, 0, 5));
        if (pr != ChordOptPreset::Custom) {
            const bool keep_top = params_.keep_top_melody;
            const Tick cw = params_.cluster_window_ticks;
            params_ = presetParams(pr);
            params_.keep_top_melody = keep_top;
            params_.cluster_window_ticks = cw;
        } else {
            params_.preset = ChordOptPreset::Custom;
        }
        return true;
    }
    if (param_id == "voicing_pool") {
        params_.voicing_pool = static_cast<ChordOptVoicingPool>(std::clamp(iv, 0, 4));
        return true;
    }
    if (param_id == "bass_strategy") {
        params_.bass_strategy = static_cast<ChordOptBassStrategy>(std::clamp(iv, 0, 2));
        return true;
    }
    if (param_id == "min_pitch") {
        params_.min_pitch = static_cast<uint8_t>(std::clamp(iv, 0, 127));
        return true;
    }
    if (param_id == "max_pitch") {
        params_.max_pitch = static_cast<uint8_t>(std::clamp(iv, 0, 127));
        return true;
    }
    if (param_id == "target_center") {
        params_.target_center = static_cast<uint8_t>(std::clamp(iv, 24, 108));
        return true;
    }
    if (param_id == "openness_pct") {
        params_.openness_pct = std::clamp(iv, 0, 100);
        return true;
    }
    if (param_id == "common_tone_weight_pct") {
        params_.common_tone_weight_pct = std::clamp(iv, 0, 100);
        return true;
    }
    if (param_id == "top_contour") {
        params_.top_contour = static_cast<ChordOptTopContour>(std::clamp(iv, 0, 3));
        return true;
    }
    if (param_id == "loop_aware") {
        params_.loop_aware = (value >= 0.5);
        return true;
    }
    if (param_id == "low_interval_guard") {
        params_.low_interval_guard = (value >= 0.5);
        return true;
    }
    if (param_id == "keep_top_melody") {
        params_.keep_top_melody = (value >= 0.5);
        return true;
    }
    if (param_id == "cluster_window_ticks") {
        params_.cluster_window_ticks = std::clamp<Tick>(iv, 0, 60);
        return true;
    }
    return false;
}

std::vector<NoteEvent> ChordOptimizerProcessor::processBlockNotes(
    const std::vector<NoteEvent>& in_notes,
    const std::vector<TimedMidiMessage>& dummy_ccs,
    Tick length_ticks,
    const ProcessorContext&) const {
    return optimizeBlockNotes(in_notes, params_, dummy_ccs, cc_bindings_, length_ticks, nullptr);
}

void ChordOptimizerProcessor::processInput(const MidiMessage& msg,
                                           Tick tick,
                                           const ProcessorContext&,
                                           std::vector<TimedMidiMessage>& out) {
    out.push_back({tick, msg});
}

void ChordOptimizerProcessor::advance(Tick, Tick, const ProcessorContext&, std::vector<TimedMidiMessage>&) {}

void ChordOptimizerProcessor::reset(Tick, std::vector<TimedMidiMessage>&) {}

std::vector<NoteEvent> ChordOptimizerProcessor::optimizeBlockNotes(
    const std::vector<NoteEvent>& in_notes,
    const ChordOptimizerParams& base_params,
    const std::vector<TimedMidiMessage>& dummy_ccs,
    const std::vector<CcParamBinding>& bindings,
    Tick length_ticks,
    ChordOptStats* stats_out) {
    if (stats_out) {
        *stats_out = ChordOptStats{};
    }
    if (in_notes.empty()) {
        return {};
    }

    // Sort Dummy CCs chronologically for per-chord parameter snapshot evaluation.
    std::vector<TimedMidiMessage> sorted_ccs = dummy_ccs;
    std::stable_sort(sorted_ccs.begin(), sorted_ccs.end(),
                     [](const TimedMidiMessage& a, const TimedMidiMessage& b) {
                         return a.tick < b.tick;
                     });

    // Partition notes per MIDI channel.
    std::array<std::vector<NoteEvent>, kNumChannels> by_ch;
    for (const auto& n : in_notes) {
        if (n.velocity == 0) continue;
        by_ch[n.channel & 0x0F].push_back(n);
    }

    std::vector<NoteEvent> output;
    output.reserve(in_notes.size() + 32);

    double total_spread_sum = 0.0;
    int total_spread_cnt = 0;

    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        auto& notes = by_ch[ch];
        if (notes.empty()) continue;

        std::stable_sort(notes.begin(), notes.end(), [](const NoteEvent& a, const NoteEvent& b) {
            if (a.start_tick != b.start_tick) return a.start_tick < b.start_tick;
            return a.pitch < b.pitch;
        });

        struct Cluster {
            Tick anchor_tick = 0;
            std::vector<NoteEvent> notes;
            bool is_chord = false;
            std::vector<uint8_t> orig_pitches;
            ChordOptimizerParams params{};
            std::vector<CoCandidate> candidates;
            std::vector<uint8_t> chosen;
        };

        std::vector<Cluster> clusters;
        for (const auto& n : notes) {
            if (clusters.empty() ||
                (n.start_tick - clusters.back().anchor_tick) > base_params.cluster_window_ticks) {
                Cluster c;
                c.anchor_tick = n.start_tick;
                c.notes.push_back(n);
                clusters.push_back(std::move(c));
            } else {
                clusters.back().notes.push_back(n);
            }
        }

        // Identify chord clusters (>= 2 notes and >= 2 unique pitch classes).
        std::vector<size_t> chord_indices;
        for (size_t ci = 0; ci < clusters.size(); ++ci) {
            auto& cl = clusters[ci];
            std::sort(cl.notes.begin(), cl.notes.end(), [](const NoteEvent& a, const NoteEvent& b) {
                if (a.pitch != b.pitch) return a.pitch < b.pitch;
                return a.start_tick < b.start_tick;
            });
            std::vector<uint8_t> uniq_pitches;
            uint16_t pc_mask = 0;
            int pc_count = 0;
            for (const auto& n : cl.notes) {
                if (std::find(uniq_pitches.begin(), uniq_pitches.end(), n.pitch) == uniq_pitches.end()) {
                    uniq_pitches.push_back(n.pitch);
                }
                const uint16_t bit = static_cast<uint16_t>(1u << (n.pitch % 12));
                if ((pc_mask & bit) == 0) {
                    pc_mask |= bit;
                    ++pc_count;
                }
            }
            if (uniq_pitches.size() >= 2 && pc_count >= 2) {
                cl.is_chord = true;
                cl.orig_pitches = std::move(uniq_pitches);
                chord_indices.push_back(ci);
            }
        }

        const int M = static_cast<int>(chord_indices.size());
        if (M > 0) {
            // Evaluate per-chord Dummy CC parameter snapshots and build candidates.
            ChordOptimizerProcessor snap_proc(base_params);
            for (const auto& b : bindings) {
                snap_proc.setCcBinding(b);
            }
            const auto specs = snap_proc.modulatableParams();
            size_t cc_cursor = 0;

            for (int k = 0; k < M; ++k) {
                auto& cl = clusters[chord_indices[static_cast<size_t>(k)]];
                while (cc_cursor < sorted_ccs.size() && sorted_ccs[cc_cursor].tick <= cl.anchor_tick) {
                    const auto& cm = sorted_ccs[cc_cursor];
                    if (cm.msg.type == MidiEventType::ControlChange) {
                        const uint8_t cc_num = static_cast<uint8_t>(cm.msg.data1 & 0x7F);
                        const uint8_t cc_val = static_cast<uint8_t>(cm.msg.data2 & 0x7F);
                        for (const auto& b : bindings) {
                            if (b.cc_number != cc_num) continue;
                            for (const auto& sp : specs) {
                                if (sp.id == b.param_id) {
                                    const double mapped = evaluateCcBindingValue(sp, b, cc_val);
                                    snap_proc.applyModulatedParam(sp.id, mapped);
                                    break;
                                }
                            }
                        }
                    }
                    ++cc_cursor;
                }
                cl.params = snap_proc.params();
                cl.candidates = coBuildCandidatesForChord(cl.orig_pitches, k, M, cl.params);
            }

            // Viterbi / Cyclic-DP global solver.
            std::vector<int> best_path(static_cast<size_t>(M), 0);
            if (M == 1) {
                best_path[0] = 0;
            } else {
                const bool use_cyclic = base_params.loop_aware && M >= 2;
                const size_t K0 = clusters[chord_indices[0]].candidates.size();
                const size_t start_limit = use_cyclic ? std::min<size_t>(K0, 16) : 1;
                double global_best = 1e30;

                std::vector<std::vector<double>> dp(static_cast<size_t>(M));
                std::vector<std::vector<int>> back(static_cast<size_t>(M));
                for (int k = 0; k < M; ++k) {
                    const size_t Kk = clusters[chord_indices[static_cast<size_t>(k)]].candidates.size();
                    dp[static_cast<size_t>(k)].resize(Kk, 1e30);
                    back[static_cast<size_t>(k)].resize(Kk, 0);
                }

                for (size_t s0 = 0; s0 < start_limit; ++s0) {
                    const auto& c0_list = clusters[chord_indices[0]].candidates;
                    for (size_t j = 0; j < c0_list.size(); ++j) {
                        if (use_cyclic) {
                            dp[0][j] = (j == s0) ? c0_list[j].unary_cost : 1e30;
                        } else {
                            dp[0][j] = c0_list[j].unary_cost;
                        }
                    }

                    for (int k = 1; k < M; ++k) {
                        const auto& prev_cl = clusters[chord_indices[static_cast<size_t>(k - 1)]];
                        const auto& curr_cl = clusters[chord_indices[static_cast<size_t>(k)]];
                        for (size_t j = 0; j < curr_cl.candidates.size(); ++j) {
                            double best_val = 1e30;
                            int best_i = 0;
                            for (size_t i = 0; i < prev_cl.candidates.size(); ++i) {
                                const double prev_d = dp[static_cast<size_t>(k - 1)][i];
                                if (prev_d >= 1e29) continue;
                                const double cand_val =
                                    prev_d +
                                    coTransitionCost(prev_cl.candidates[i].pitches,
                                                     curr_cl.candidates[j].pitches,
                                                     curr_cl.params) +
                                    curr_cl.candidates[j].unary_cost;
                                if (cand_val < best_val) {
                                    best_val = cand_val;
                                    best_i = static_cast<int>(i);
                                }
                            }
                            dp[static_cast<size_t>(k)][j] = best_val;
                            back[static_cast<size_t>(k)][j] = best_i;
                        }
                    }

                    const auto& last_cl = clusters[chord_indices[static_cast<size_t>(M - 1)]];
                    double run_best = 1e30;
                    int run_end = 0;
                    for (size_t j = 0; j < last_cl.candidates.size(); ++j) {
                        double val = dp[static_cast<size_t>(M - 1)][j];
                        if (val >= 1e29) continue;
                        if (use_cyclic) {
                            val += 0.85 * coTransitionCost(last_cl.candidates[j].pitches,
                                                           c0_list[s0].pitches,
                                                           clusters[chord_indices[0]].params);
                        }
                        if (val < run_best) {
                            run_best = val;
                            run_end = static_cast<int>(j);
                        }
                    }

                    if (run_best < global_best) {
                        global_best = run_best;
                        best_path[static_cast<size_t>(M - 1)] = run_end;
                        for (int k = M - 2; k >= 0; --k) {
                            best_path[static_cast<size_t>(k)] =
                                back[static_cast<size_t>(k + 1)][static_cast<size_t>(best_path[static_cast<size_t>(k + 1)])];
                        }
                    }
                }
            }

            for (int k = 0; k < M; ++k) {
                auto& cl = clusters[chord_indices[static_cast<size_t>(k)]];
                cl.chosen = cl.candidates[static_cast<size_t>(best_path[static_cast<size_t>(k)])].pitches;
            }

            // Compute optimization statistics.
            if (stats_out) {
                stats_out->chord_count += M;
                for (int k = 0; k < M; ++k) {
                    const auto& cl = clusters[chord_indices[static_cast<size_t>(k)]];
                    if (cl.chosen.size() >= 2) {
                        total_spread_sum += static_cast<double>(cl.chosen.back()) - static_cast<double>(cl.chosen.front());
                        ++total_spread_cnt;
                    }
                    if (coHasLowIntervalViolation(cl.orig_pitches) && !coHasLowIntervalViolation(cl.chosen)) {
                        ++stats_out->low_interval_fixes;
                    }
                    if (k > 0) {
                        const auto& prev_cl = clusters[chord_indices[static_cast<size_t>(k - 1)]];
                        stats_out->input_motion_st += coMotionBetween(prev_cl.orig_pitches, cl.orig_pitches);
                        stats_out->output_motion_st += coMotionBetween(prev_cl.chosen, cl.chosen);
                        stats_out->common_tones_kept += coCountCommonTones(prev_cl.chosen, cl.chosen);
                    }
                }
                if (M >= 2) {
                    const auto& first_cl = clusters[chord_indices[0]];
                    const auto& last_cl = clusters[chord_indices[static_cast<size_t>(M - 1)]];
                    const int lin = coMotionBetween(last_cl.orig_pitches, first_cl.orig_pitches);
                    const int lout = coMotionBetween(last_cl.chosen, first_cl.chosen);
                    stats_out->loop_input_motion_st += lin;
                    stats_out->loop_output_motion_st += lout;
                    if (base_params.loop_aware) {
                        stats_out->input_motion_st += lin;
                        stats_out->output_motion_st += lout;
                        stats_out->common_tones_kept += coCountCommonTones(last_cl.chosen, first_cl.chosen);
                    }
                }
            }
        }

        // Write back all clusters (non-chord single notes pass through untouched).
        for (const auto& cl : clusters) {
            if (!cl.is_chord || cl.chosen.empty()) {
                for (const auto& n : cl.notes) {
                    output.push_back(n);
                }
                continue;
            }
            if (cl.chosen.size() == cl.notes.size()) {
                for (size_t i = 0; i < cl.notes.size(); ++i) {
                    NoteEvent ev = cl.notes[i];
                    ev.pitch = cl.chosen[i];
                    output.push_back(ev);
                }
            } else {
                std::vector<Tick> durs;
                durs.reserve(cl.notes.size());
                int vel_sum = 0;
                for (const auto& n : cl.notes) {
                    durs.push_back(n.duration_tick);
                    vel_sum += static_cast<int>(n.velocity);
                }
                std::sort(durs.begin(), durs.end());
                Tick med_dur = durs[durs.size() / 2];
                if (length_ticks > 0 && cl.anchor_tick + med_dur > length_ticks) {
                    med_dur = std::max<Tick>(1, length_ticks - cl.anchor_tick);
                }
                const uint8_t avg_vel = static_cast<uint8_t>(std::clamp(vel_sum / static_cast<int>(cl.notes.size()), 1, 127));
                for (size_t i = 0; i < cl.chosen.size(); ++i) {
                    uint8_t v = avg_vel;
                    if (i == 0) v = cl.notes.front().velocity;
                    else if (i + 1 == cl.chosen.size()) v = cl.notes.back().velocity;
                    output.push_back({0, cl.anchor_tick, med_dur, ch, cl.chosen[i], v, cl.notes.front().off_velocity});
                }
            }
        }
    }

    if (stats_out && total_spread_cnt > 0) {
        stats_out->avg_spread_st = total_spread_sum / static_cast<double>(total_spread_cnt);
    }

    std::stable_sort(output.begin(), output.end(), [](const NoteEvent& a, const NoteEvent& b) {
        if (a.start_tick != b.start_tick) return a.start_tick < b.start_tick;
        if (a.channel != b.channel) return a.channel < b.channel;
        return a.pitch < b.pitch;
    });
    uint64_t next_id = 1;
    for (auto& n : output) {
        n.id = next_id++;
    }
    return output;
}

// ===========================================================================
// ArpeggiatorProcessor
// ===========================================================================
ArpeggiatorProcessor::ArpeggiatorProcessor(ArpParams params) : params_(params) {
    params_.step_ticks = std::max<Tick>(1, params_.step_ticks);
    params_.octaves = std::clamp(params_.octaves, 1, 4);
    params_.gate = std::clamp(params_.gate, 0.05, 1.0);
    rng_state_ = (params_.random_seed != 0) ? params_.random_seed : 12345;
    held_notes_.reserve(32);
    latched_notes_.reserve(32);
    pending_offs_.reserve(64);
    active_voices_.reserve(64);
}

void ArpeggiatorProcessor::setParams(const ArpParams& params) noexcept {
    params_ = params;
    params_.step_ticks = std::max<Tick>(1, params_.step_ticks);
    params_.octaves = std::clamp(params_.octaves, 1, 4);
    params_.gate = std::clamp(params_.gate, 0.05, 1.0);
    rng_state_ = (params_.random_seed != 0) ? params_.random_seed : 12345u;
    if (!params_.latch) {
        latched_notes_.clear();
    }
}

Tick ArpeggiatorProcessor::nextEventTick(Tick after_tick, const ProcessorContext&) const noexcept {
    if (!enabled_) {
        return -1;
    }
    Tick earliest = -1;
    for (const auto& po : pending_offs_) {
        if (po.due_tick > after_tick && (earliest < 0 || po.due_tick < earliest)) {
            earliest = po.due_tick;
        }
    }
    const auto& src = activeSourceNotes();
    if (running_ && !src.empty() && next_step_tick_ > after_tick &&
        (earliest < 0 || next_step_tick_ < earliest)) {
        earliest = next_step_tick_;
    }
    return earliest;
}

std::unique_ptr<IMidiProcessor> ArpeggiatorProcessor::clone() const {
    auto copy = std::make_unique<ArpeggiatorProcessor>(params_);
    copyBaseTo(*copy);
    return copy;
}

std::vector<ProcessorParamSpec> ArpeggiatorProcessor::modulatableParams() const {
    return {
        {"mode", "Mode", ParamControlKind::Combo, 0, 6, true, arpModeNamesVec()},
        {"step_ticks", "Rate", ParamControlKind::Combo, 0, 5, true,
         {"1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"}},
        {"octaves", "Octaves", ParamControlKind::Numeric, 1, 4, true, {}},
        {"gate_pct", "Gate (%)", ParamControlKind::Numeric, 5, 100, true, {}},
        {"latch", "Latch Notes", ParamControlKind::CheckBox, 0, 1, true, {}},
        {"velocity_override", "Velocity", ParamControlKind::Numeric, 0, 127, true, {}},
        {"random_seed", "Random Seed", ParamControlKind::Numeric, 0, 999999, true, {}},
    };
}

bool ArpeggiatorProcessor::applyModulatedParam(const std::string& param_id, double value) {
    const int iv = static_cast<int>(std::llround(value));
    if (param_id == "mode") {
        params_.mode = static_cast<ArpMode>(std::clamp(iv, 0, static_cast<int>(ArpMode::ChordPulse)));
        return true;
    }
    if (param_id == "step_ticks") {
        const int idx = std::clamp(iv, 0, 5);
        params_.step_ticks = kArpRateTicksTable[static_cast<size_t>(idx)];
        return true;
    }
    if (param_id == "octaves") {
        params_.octaves = std::clamp(iv, 1, 4);
        return true;
    }
    if (param_id == "gate_pct") {
        params_.gate = std::clamp(static_cast<double>(iv) / 100.0, 0.05, 1.0);
        return true;
    }
    if (param_id == "latch") {
        params_.latch = (value >= 0.5);
        if (!params_.latch) {
            latched_notes_.clear();
        }
        return true;
    }
    if (param_id == "velocity_override") {
        params_.velocity_override = static_cast<uint8_t>(std::clamp(iv, 0, 127));
        return true;
    }
    if (param_id == "random_seed") {
        params_.random_seed = static_cast<uint32_t>(std::clamp(iv, 0, 999999));
        rng_state_ = (params_.random_seed != 0) ? params_.random_seed : 12345u;
        return true;
    }
    return false;
}

uint32_t ArpeggiatorProcessor::nextRandom() noexcept {
    uint32_t x = rng_state_;
    if (x == 0) {
        x = 0x6D2B79F5u;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state_ = x;
    return x;
}

const std::vector<ArpeggiatorProcessor::HeldNote>& ArpeggiatorProcessor::activeSourceNotes() const noexcept {
    if (!held_notes_.empty()) {
        return held_notes_;
    }
    return params_.latch ? latched_notes_ : held_notes_;
}

std::vector<ArpeggiatorProcessor::HeldNote> ArpeggiatorProcessor::buildArpPattern() const {
    const auto& src = activeSourceNotes();
    if (src.empty()) {
        return {};
    }

    std::vector<HeldNote> base = src;
    if (params_.mode != ArpMode::OrderPlayed) {
        std::sort(base.begin(), base.end(), [](const HeldNote& a, const HeldNote& b) {
            if (a.pitch != b.pitch) {
                return a.pitch < b.pitch;
            }
            return a.channel < b.channel;
        });
    }

    std::vector<HeldNote> expanded;
    expanded.reserve(base.size() * static_cast<size_t>(params_.octaves));
    for (int oct = 0; oct < params_.octaves; ++oct) {
        for (const auto& n : base) {
            const int p = static_cast<int>(n.pitch) + oct * 12;
            if (p >= 0 && p <= 127) {
                expanded.push_back({n.channel, static_cast<uint8_t>(p), n.velocity});
            }
        }
    }

    if (expanded.empty()) {
        return {};
    }

    switch (params_.mode) {
        case ArpMode::Up:
        case ArpMode::OrderPlayed:
        case ArpMode::Random:
        case ArpMode::ChordPulse:
            return expanded;
        case ArpMode::Down:
            std::reverse(expanded.begin(), expanded.end());
            return expanded;
        case ArpMode::UpDown: {
            if (expanded.size() <= 1) {
                return expanded;
            }
            std::vector<HeldNote> ud = expanded;
            for (int i = static_cast<int>(expanded.size()) - 2; i >= 1; --i) {
                ud.push_back(expanded[static_cast<size_t>(i)]);
            }
            return ud;
        }
        case ArpMode::DownUp: {
            if (expanded.size() <= 1) {
                return expanded;
            }
            std::reverse(expanded.begin(), expanded.end());
            std::vector<HeldNote> du = expanded;
            for (int i = static_cast<int>(expanded.size()) - 2; i >= 1; --i) {
                du.push_back(expanded[static_cast<size_t>(i)]);
            }
            return du;
        }
    }
    return expanded;
}

void ArpeggiatorProcessor::flushActive(Tick tick, std::vector<TimedMidiMessage>& out) {
    pending_offs_.clear();
    for (const auto& v : active_voices_) {
        out.push_back({tick, MidiMessage::noteOff(v.channel, v.pitch, 0)});
    }
    active_voices_.clear();
}

void ArpeggiatorProcessor::flushDueOffs(Tick before_tick, std::vector<TimedMidiMessage>& out) {
    if (pending_offs_.empty()) {
        return;
    }
    std::stable_sort(pending_offs_.begin(), pending_offs_.end(),
                     [](const PendingOff& a, const PendingOff& b) { return a.due_tick < b.due_tick; });

    size_t keep_idx = 0;
    for (size_t i = 0; i < pending_offs_.size(); ++i) {
        const auto& po = pending_offs_[i];
        if (po.due_tick < before_tick) {
            out.push_back({po.due_tick, MidiMessage::noteOff(po.channel, po.pitch, 0)});
            auto it = std::find_if(active_voices_.begin(), active_voices_.end(),
                                   [&](const ActiveVoice& v) {
                                       return v.channel == po.channel && v.pitch == po.pitch;
                                   });
            if (it != active_voices_.end()) {
                active_voices_.erase(it);
            }
        } else {
            pending_offs_[keep_idx++] = po;
        }
    }
    pending_offs_.resize(keep_idx);
}

void ArpeggiatorProcessor::processInput(const MidiMessage& msg,
                                        Tick tick,
                                        const ProcessorContext&,
                                        std::vector<TimedMidiMessage>& out) {
    if (!enabled_) {
        out.push_back({tick, msg});
        return;
    }

    const uint8_t ch = static_cast<uint8_t>(msg.channel & 0x0F);
    const uint8_t pitch = static_cast<uint8_t>(msg.data1 & 0x7F);

    if (isNoteOnMsg(msg)) {
        const bool was_held_empty = held_notes_.empty();
        // Replace existing entry of same (ch, pitch) if present
        auto it = std::find_if(held_notes_.begin(), held_notes_.end(),
                               [&](const HeldNote& n) { return n.channel == ch && n.pitch == pitch; });
        if (it != held_notes_.end()) {
            it->velocity = msg.data2;
        } else {
            held_notes_.push_back({ch, pitch, msg.data2});
        }

        if (params_.latch) {
            if (was_held_empty) {
                latched_notes_.clear();
                step_counter_ = 0;
                next_step_tick_ = tick;
            }
            auto lit = std::find_if(latched_notes_.begin(), latched_notes_.end(),
                                    [&](const HeldNote& n) { return n.channel == ch && n.pitch == pitch; });
            if (lit != latched_notes_.end()) {
                lit->velocity = msg.data2;
            } else {
                latched_notes_.push_back({ch, pitch, msg.data2});
            }
        } else if (was_held_empty) {
            step_counter_ = 0;
            next_step_tick_ = tick;
        }
        running_ = true;
    } else if (isNoteOffMsg(msg)) {
        held_notes_.erase(
            std::remove_if(held_notes_.begin(), held_notes_.end(),
                           [&](const HeldNote& n) { return n.channel == ch && n.pitch == pitch; }),
            held_notes_.end());

        if (held_notes_.empty() && !params_.latch) {
            running_ = false;
            flushActive(tick, out);
        }
    } else {
        out.push_back({tick, msg});
    }
}

void ArpeggiatorProcessor::advance(Tick from_tick,
                                   Tick to_tick,
                                   const ProcessorContext&,
                                   std::vector<TimedMidiMessage>& out) {
    if (!enabled_ || to_tick <= from_tick) {
        return;
    }

    const auto& src = activeSourceNotes();
    if (!running_ || src.empty()) {
        flushDueOffs(to_tick, out);
        return;
    }

    // Only flush note-offs already due at or before from_tick; later offs are flushed per-step and at end.
    flushDueOffs(from_tick + 1, out);

    const Tick step_len = std::max<Tick>(1, params_.step_ticks);
    const Tick gate_len = std::max<Tick>(1, static_cast<Tick>(std::llround(step_len * params_.gate)));

    if (next_step_tick_ < from_tick) {
        // Align forward cleanly without missing grid phase on jumps.
        const Tick delta = from_tick - next_step_tick_;
        const Tick skip = (delta + step_len - 1) / step_len;
        next_step_tick_ += skip * step_len;
    }

    while (next_step_tick_ < to_tick) {
        // Close any previously scheduled note-offs due on or before this step tick.
        flushDueOffs(next_step_tick_ + 1, out);

        const bool step_active = (params_.step_mask & (1u << (step_counter_ % 16))) != 0;
        if (step_active) {
            const auto pattern = buildArpPattern();
            if (!pattern.empty()) {
                auto triggerNote = [&](const HeldNote& n) {
                    const uint8_t vel = (params_.velocity_override > 0)
                                            ? params_.velocity_override
                                            : n.velocity;
                    // Avoid duplicate sounding pitch on same channel
                    auto vit = std::find_if(active_voices_.begin(), active_voices_.end(),
                                            [&](const ActiveVoice& v) {
                                                return v.channel == n.channel && v.pitch == n.pitch;
                                            });
                    if (vit != active_voices_.end()) {
                        out.push_back({next_step_tick_, MidiMessage::noteOff(n.channel, n.pitch, 0)});
                        active_voices_.erase(vit);
                        pending_offs_.erase(
                            std::remove_if(pending_offs_.begin(), pending_offs_.end(),
                                           [&](const PendingOff& po) {
                                               return po.channel == n.channel && po.pitch == n.pitch;
                                           }),
                            pending_offs_.end());
                    }
                    out.push_back({next_step_tick_, MidiMessage::noteOn(n.channel, n.pitch, vel)});
                    active_voices_.push_back({n.channel, n.pitch});
                    pending_offs_.push_back({next_step_tick_ + gate_len, n.channel, n.pitch});
                };

                if (params_.mode == ArpMode::ChordPulse) {
                    for (size_t pi = 0; pi < pattern.size(); ++pi) {
                        const auto& n = pattern[pi];
                        bool dup = false;
                        for (size_t pj = 0; pj < pi; ++pj) {
                            if (pattern[pj].channel == n.channel && pattern[pj].pitch == n.pitch) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) {
                            triggerNote(n);
                        }
                    }
                } else if (params_.mode == ArpMode::Random) {
                    const size_t idx = nextRandom() % pattern.size();
                    triggerNote(pattern[idx]);
                } else {
                    const size_t idx = step_counter_ % pattern.size();
                    triggerNote(pattern[idx]);
                }
            }
        }

        ++step_counter_;
        next_step_tick_ += step_len;
    }

    // Also flush any note-offs that fell inside [next_step_tick_ - step_len, to_tick).
    flushDueOffs(to_tick, out);
}

void ArpeggiatorProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    held_notes_.clear();
    latched_notes_.clear();
    running_ = false;
    step_counter_ = 0;
    flushActive(tick, out);
}

// ===========================================================================
// ProcessorChain
// ===========================================================================
ProcessorChain::ProcessorChain() {
    scratch_a_.reserve(64);
    scratch_b_.reserve(64);
}

ProcessorChain::ProcessorChain(const ProcessorChain& other) {
    scratch_a_.reserve(64);
    scratch_b_.reserve(64);
    stages_.reserve(other.stages_.size());
    for (const auto& s : other.stages_) {
        if (s) {
            stages_.push_back(s->clone());
        }
    }
}

ProcessorChain& ProcessorChain::operator=(const ProcessorChain& other) {
    if (this != &other) {
        stages_.clear();
        stages_.reserve(other.stages_.size());
        for (const auto& s : other.stages_) {
            if (s) {
                stages_.push_back(s->clone());
            }
        }
    }
    return *this;
}

void ProcessorChain::add(std::unique_ptr<IMidiProcessor> proc) {
    if (proc) {
        stages_.push_back(std::move(proc));
    }
}

bool ProcessorChain::insert(size_t index, std::unique_ptr<IMidiProcessor> proc) {
    if (!proc) {
        return false;
    }
    if (index >= stages_.size()) {
        stages_.push_back(std::move(proc));
    } else {
        stages_.insert(stages_.begin() + static_cast<std::ptrdiff_t>(index), std::move(proc));
    }
    return true;
}

bool ProcessorChain::remove(size_t index) {
    if (index >= stages_.size()) {
        return false;
    }
    stages_.erase(stages_.begin() + static_cast<std::ptrdiff_t>(index));
    return true;
}

bool ProcessorChain::move(size_t from_index, size_t to_index) {
    if (from_index >= stages_.size() || to_index >= stages_.size()) {
        return false;
    }
    if (from_index == to_index) {
        return true;
    }
    auto item = std::move(stages_[from_index]);
    stages_.erase(stages_.begin() + static_cast<std::ptrdiff_t>(from_index));
    stages_.insert(stages_.begin() + static_cast<std::ptrdiff_t>(to_index), std::move(item));
    return true;
}

bool ProcessorChain::duplicate(size_t index) {
    if (index >= stages_.size() || !stages_[index]) {
        return false;
    }
    auto copy = stages_[index]->clone();
    stages_.insert(stages_.begin() + static_cast<std::ptrdiff_t>(index + 1), std::move(copy));
    return true;
}

ProcessorChain ProcessorChain::clone() const {
    return ProcessorChain(*this);
}

void ProcessorChain::processInput(const MidiMessage& msg,
                                  Tick tick,
                                  const ProcessorContext& ctx,
                                  std::vector<TimedMidiMessage>& out) {
    if (stages_.empty()) {
        out.push_back({tick, msg});
        return;
    }

    scratch_a_.clear();
    scratch_a_.push_back({tick, msg});

    for (auto& stage : stages_) {
        scratch_b_.clear();
        for (const auto& item : scratch_a_) {
            stage->processInput(item.msg, item.tick, ctx, scratch_b_);
        }
        scratch_a_.swap(scratch_b_);
        if (scratch_a_.empty()) {
            break;
        }
    }

    out.insert(out.end(), scratch_a_.begin(), scratch_a_.end());
}

void ProcessorChain::advance(Tick from_tick,
                             Tick to_tick,
                             const ProcessorContext& ctx,
                             std::vector<TimedMidiMessage>& out) {
    if (stages_.empty() || to_tick <= from_tick) {
        return;
    }

    scratch_a_.clear();
    for (size_t i = 0; i < stages_.size(); ++i) {
        scratch_b_.clear();
        std::stable_sort(scratch_a_.begin(), scratch_a_.end(),
                         [](const TimedMidiMessage& a, const TimedMidiMessage& b) {
                             if (a.tick != b.tick) return a.tick < b.tick;
                             return eventOrderPriority(a.msg) < eventOrderPriority(b.msg);
                         });

        Tick sub_from = from_tick;
        for (const auto& item : scratch_a_) {
            const Tick ev_t = std::clamp(item.tick, from_tick, to_tick);
            if (ev_t > sub_from) {
                stages_[i]->advance(sub_from, ev_t, ctx, scratch_b_);
                sub_from = ev_t;
            }
            stages_[i]->processInput(item.msg, ev_t, ctx, scratch_b_);
        }
        if (to_tick > sub_from) {
            stages_[i]->advance(sub_from, to_tick, ctx, scratch_b_);
        }
        scratch_a_.swap(scratch_b_);
    }

    out.insert(out.end(), scratch_a_.begin(), scratch_a_.end());
}

void ProcessorChain::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    if (stages_.empty()) {
        return;
    }
    scratch_a_.clear();
    for (size_t i = 0; i + 1 < stages_.size(); ++i) {
        stages_[i]->reset(tick, scratch_a_);
        scratch_a_.clear();
    }
    stages_.back()->reset(tick, out);
}

uint64_t IMidiProcessor::computeStateHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixString(h, name());
    h = hashutil::mixBool(h, enabled_);
    h = hashutil::mixU64(h, computeParamsHash());
    h = hashutil::mixU64(h, static_cast<uint64_t>(cc_bindings_.size()));
    for (const auto& b : cc_bindings_) {
        h = hashutil::mixU64(h, b.cc_number);
        h = hashutil::mixString(h, b.param_id);
        h = hashutil::mixU64(h, static_cast<uint64_t>(b.mode));
        h = hashutil::mixDouble(h, b.out_min);
        h = hashutil::mixDouble(h, b.out_max);
        h = hashutil::mixBool(h, b.invert);
        h = hashutil::mixBool(h, b.enabled);
    }
    return h;
}

uint64_t ScaleQuantizerProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, params_.root_key);
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.scale));
    h = hashutil::mixBool(h, params_.follow_song_scale);
    return h;
}

uint64_t ChordGeneratorProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.quality));
    h = hashutil::mixU64(h, params_.root_key);
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.scale));
    h = hashutil::mixBool(h, params_.follow_song_scale);
    h = hashutil::mixI64(h, params_.inversion);
    h = hashutil::mixBool(h, params_.drop2);
    h = hashutil::mixI64(h, params_.octave_shift);
    h = hashutil::mixI64(h, params_.strum_ticks);
    h = hashutil::mixBool(h, params_.strum_down);
    return h;
}

uint64_t ChordProgressionProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.source));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.trigger_mode));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.preset));
    h = hashutil::mixU64(h, params_.root_key);
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.scale));
    h = hashutil::mixBool(h, params_.follow_song_scale);
    h = hashutil::mixI64(h, params_.chord_ticks);
    h = hashutil::mixDouble(h, params_.gate);
    h = hashutil::mixI64(h, params_.base_octave);
    h = hashutil::mixU64(h, params_.velocity);
    h = hashutil::mixI64(h, params_.markov_length);
    h = hashutil::mixI64(h, params_.markov_tension);
    h = hashutil::mixU64(h, params_.random_seed);
    h = hashutil::mixString(h, params_.custom_degrees);
    return h;
}

uint64_t ChordVariationProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.style));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.voice_leading));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.variation_mode));
    h = hashutil::mixI64(h, params_.inversion_offset);
    h = hashutil::mixU64(h, params_.min_pitch);
    h = hashutil::mixU64(h, params_.max_pitch);
    h = hashutil::mixI64(h, params_.guitar_min_fret);
    h = hashutil::mixI64(h, params_.guitar_max_fret);
    h = hashutil::mixI64(h, params_.cluster_window_ticks);
    h = hashutil::mixI64(h, params_.strum_ticks);
    h = hashutil::mixBool(h, params_.strum_down);
    h = hashutil::mixU64(h, params_.random_seed);
    return h;
}

uint64_t ChordOptimizerProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.preset));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.voicing_pool));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.bass_strategy));
    h = hashutil::mixU64(h, params_.min_pitch);
    h = hashutil::mixU64(h, params_.max_pitch);
    h = hashutil::mixU64(h, params_.target_center);
    h = hashutil::mixI64(h, params_.openness_pct);
    h = hashutil::mixI64(h, params_.common_tone_weight_pct);
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.top_contour));
    h = hashutil::mixBool(h, params_.loop_aware);
    h = hashutil::mixBool(h, params_.low_interval_guard);
    h = hashutil::mixBool(h, params_.keep_top_melody);
    h = hashutil::mixI64(h, params_.cluster_window_ticks);
    return h;
}

uint64_t ArpeggiatorProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.mode));
    h = hashutil::mixI64(h, params_.step_ticks);
    h = hashutil::mixI64(h, params_.octaves);
    h = hashutil::mixDouble(h, params_.gate);
    h = hashutil::mixBool(h, params_.latch);
    h = hashutil::mixU64(h, params_.velocity_override);
    h = hashutil::mixU64(h, params_.step_mask);
    h = hashutil::mixU64(h, params_.random_seed);
    return h;
}

uint64_t DrumPatternProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.source));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.preset));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.time_feel));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.input_mode));
    h = hashutil::mixBool(h, params_.force_channel_10);
    for (size_t v = 0; v < kNumDrumVoices; ++v) {
        h = hashutil::mixU64(h, params_.voice_pitches[v]);
        h = hashutil::mixBool(h, params_.voice_muted[v]);
        h = hashutil::mixI64(h, params_.euclidean[v].steps);
        h = hashutil::mixI64(h, params_.euclidean[v].pulses);
        h = hashutil::mixI64(h, params_.euclidean[v].rotation);
        for (size_t s = 0; s < 16; ++s) {
            h = hashutil::mixU64(h, params_.custom_grid[v][s]);
        }
    }
    h = hashutil::mixI64(h, params_.kick_density);
    h = hashutil::mixI64(h, params_.snare_density);
    h = hashutil::mixI64(h, params_.hat_density);
    h = hashutil::mixI64(h, params_.ghost_amount);
    h = hashutil::mixI64(h, params_.fill_every_bars);
    h = hashutil::mixI64(h, params_.fill_intensity);
    h = hashutil::mixBool(h, params_.crash_after_fill);
    h = hashutil::mixBool(h, params_.hihat_choke);
    h = hashutil::mixI64(h, params_.swing_pct);
    h = hashutil::mixI64(h, params_.humanize_ticks);
    h = hashutil::mixI64(h, params_.humanize_vel);
    h = hashutil::mixU64(h, params_.base_velocity);
    h = hashutil::mixU64(h, params_.random_seed);
    h = hashutil::mixU64(h, params_.crash_pitch);
    h = hashutil::mixU64(h, params_.tom_hi_pitch);
    h = hashutil::mixU64(h, params_.tom_mid_pitch);
    h = hashutil::mixU64(h, params_.tom_low_pitch);
    return h;
}

uint64_t BasslineProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.source));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.preset));
    h = hashutil::mixBool(h, params_.follow_song_scale);
    h = hashutil::mixU64(h, params_.root_key);
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.scale));
    h = hashutil::mixI64(h, params_.octave_shift);
    h = hashutil::mixU64(h, params_.min_pitch);
    h = hashutil::mixU64(h, params_.max_pitch);
    h = hashutil::mixI64(h, params_.density);
    h = hashutil::mixI64(h, params_.octave_jump_pct);
    h = hashutil::mixI64(h, params_.approach_pct);
    h = hashutil::mixI64(h, params_.ghost_pct);
    h = hashutil::mixI64(h, params_.slide_pct);
    h = hashutil::mixI64(h, params_.gate_pct);
    h = hashutil::mixI64(h, params_.swing_pct);
    h = hashutil::mixU64(h, params_.base_velocity);
    h = hashutil::mixI64(h, params_.accent_boost);
    h = hashutil::mixU64(h, params_.random_seed);
    for (size_t s = 0; s < 16; ++s) {
        h = hashutil::mixU64(h, params_.custom_modes[s]);
        h = hashutil::mixU64(h, params_.custom_roles[s]);
    }
    return h;
}

uint64_t RhythmCompProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.source));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.preset));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.time_feel));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.voicing_split));
    h = hashutil::mixI64(h, params_.density);
    h = hashutil::mixI64(h, params_.gate_pct);
    h = hashutil::mixI64(h, params_.ghost_vel_pct);
    h = hashutil::mixI64(h, params_.accent_boost);
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.strum_mode));
    h = hashutil::mixI64(h, params_.strum_ticks);
    h = hashutil::mixI64(h, params_.swing_pct);
    h = hashutil::mixU64(h, params_.random_seed);
    for (size_t s = 0; s < 16; ++s) {
        h = hashutil::mixU64(h, params_.custom_steps[s]);
    }
    return h;
}

uint64_t GrooveHumanizerProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.swing_grid));
    h = hashutil::mixI64(h, params_.swing_pct);
    h = hashutil::mixI64(h, params_.pocket_ticks);
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.accent_preset));
    h = hashutil::mixI64(h, params_.accent_depth);
    h = hashutil::mixI64(h, params_.humanize_ticks);
    h = hashutil::mixI64(h, params_.humanize_vel);
    h = hashutil::mixBool(h, params_.preserve_chords);
    h = hashutil::mixU64(h, params_.random_seed);
    return h;
}

uint64_t MidiModulatorProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, params_.cc_number);
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.waveform));
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.trigger_mode));
    h = hashutil::mixI64(h, params_.rate_ticks);
    h = hashutil::mixU64(h, params_.min_val);
    h = hashutil::mixU64(h, params_.max_val);
    h = hashutil::mixI64(h, params_.curve_shape);
    h = hashutil::mixI64(h, params_.phase_deg);
    h = hashutil::mixI64(h, params_.resolution_ticks);
    h = hashutil::mixI64(h, params_.min_delta);
    for (size_t s = 0; s < 16; ++s) {
        h = hashutil::mixU64(h, params_.step_values[s]);
    }
    return h;
}

uint64_t MidiNoteEchoProcessor::computeParamsHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixI64(h, params_.delay_ticks);
    h = hashutil::mixI64(h, params_.repeats);
    h = hashutil::mixI64(h, params_.vel_decay_pct);
    h = hashutil::mixI64(h, params_.gate_scale_pct);
    h = hashutil::mixI64(h, params_.pitch_step);
    h = hashutil::mixBool(h, params_.quantize_to_scale);
    h = hashutil::mixBool(h, params_.follow_song_scale);
    h = hashutil::mixU64(h, params_.root_key);
    h = hashutil::mixU64(h, static_cast<uint64_t>(params_.scale));
    h = hashutil::mixBool(h, params_.dry_through);
    h = hashutil::mixI64(h, params_.probability_pct);
    h = hashutil::mixI64(h, params_.swing_pct);
    h = hashutil::mixU64(h, params_.random_seed);
    return h;
}

bool ProcessorChain::dependsOnSongScale() const noexcept {
    for (const auto& stg : stages_) {
        if (stg && stg->dependsOnSongScale()) {
            return true;
        }
    }
    return false;
}

uint64_t ProcessorChain::computeStateHash() const noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = hashutil::mixU64(h, static_cast<uint64_t>(stages_.size()));
    for (const auto& stg : stages_) {
        if (!stg) {
            h = hashutil::mixU64(h, 0xDEADULL);
            continue;
        }
        h = hashutil::mixU64(h, stg->computeStateHash());
    }
    return h;
}

std::vector<MatrixBindingEntry> ProcessorChain::collectCcMatrix(bool enabled_only) const {
    std::vector<MatrixBindingEntry> rows;
    for (size_t i = 0; i < stages_.size(); ++i) {
        const IMidiProcessor* proc = stages_[i].get();
        if (!proc) continue;
        if (enabled_only && !proc->isEnabled()) continue;
        for (const auto& b : proc->ccBindings()) {
            if (enabled_only && !b.enabled) continue;
            const auto spec_opt = proc->findParamSpec(b.param_id);
            if (!spec_opt.has_value()) continue;
            rows.push_back(MatrixBindingEntry{i, proc->name(), b, *spec_opt});
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const MatrixBindingEntry& a, const MatrixBindingEntry& b) {
        if (a.binding.cc_number != b.binding.cc_number) {
            return a.binding.cc_number < b.binding.cc_number;
        }
        if (a.stage_index != b.stage_index) {
            return a.stage_index < b.stage_index;
        }
        return a.binding.param_id < b.binding.param_id;
    });
    return rows;
}

std::array<bool, 128> ProcessorChain::boundCcMask(bool enabled_only) const noexcept {
    std::array<bool, 128> mask{};
    mask.fill(false);
    for (const auto& stg : stages_) {
        if (!stg) continue;
        if (enabled_only && !stg->isEnabled()) continue;
        for (const auto& b : stg->ccBindings()) {
            if (enabled_only && !b.enabled) continue;
            if (b.cc_number < 128) {
                mask[b.cc_number] = true;
            }
        }
    }
    return mask;
}

size_t ProcessorChain::totalCcBindingCount(bool enabled_only) const noexcept {
    size_t count = 0;
    for (const auto& stg : stages_) {
        if (!stg) continue;
        if (enabled_only && !stg->isEnabled()) continue;
        for (const auto& b : stg->ccBindings()) {
            if (enabled_only && !b.enabled) continue;
            ++count;
        }
    }
    return count;
}

std::string ProcessorChain::describeCcBindings(uint8_t cc_num) const {
    const auto matrix = collectCcMatrix(false);
    std::vector<std::string> hits;
    for (const auto& e : matrix) {
        if (e.binding.cc_number == cc_num && e.binding.enabled) {
            hits.push_back(shortProcessorName(e.stage_name) + ": " + e.spec.label);
        }
    }
    if (hits.empty()) {
        return {};
    }
    if (hits.size() == 1) {
        return hits[0];
    }
    return hits[0] + " (+" + std::to_string(hits.size() - 1) + ")";
}

std::string ProcessorChain::describeCcValueEffect(uint8_t cc_num, uint8_t cc_val) const {
    const auto matrix = collectCcMatrix(true);
    std::string out;
    for (const auto& e : matrix) {
        if (e.binding.cc_number != cc_num) continue;
        const double eval = evaluateCcBindingValue(e.spec, e.binding, cc_val);
        if (!out.empty()) out += " | ";
        out += shortProcessorName(e.stage_name) + "." + e.spec.label + "=" +
               formatEvaluatedParamValue(e.spec, eval);
    }
    return out;
}

bool ProcessorChain::applyDummyCcToAllStages(uint8_t cc_num, uint8_t cc_val) {
    bool applied_any = false;
    for (auto& stg : stages_) {
        if (!stg || !stg->isEnabled()) continue;
        for (const auto& b : stg->ccBindings()) {
            if (!b.enabled || b.cc_number != cc_num) continue;
            const auto spec_opt = stg->findParamSpec(b.param_id);
            if (!spec_opt.has_value()) continue;
            const double val = evaluateCcBindingValue(*spec_opt, b, cc_val);
            if (stg->applyModulatedParam(b.param_id, val)) {
                applied_any = true;
            }
        }
    }
    return applied_any;
}

RenderedChainEvents ProcessorChain::renderEvents(const std::vector<NoteEvent>& input_notes,
                                                  const std::vector<TimedMidiMessage>& input_ccs,
                                                  Tick length_ticks,
                                                  const ProcessorContext& ctx) const {
    RenderedChainEvents out_data;
    if (stages_.empty()) {
        out_data.notes = input_notes;
        return out_data;
    }
    bool has_generator = false;
    for (const auto& s : stages_) {
        if (s && s->isEnabled() && s->isGenerator()) {
            has_generator = true;
            break;
        }
    }
    if (!has_generator && input_notes.empty()) {
        out_data.notes = input_notes;
        return out_data;
    }

    // Segmented Block-Pass execution: when any enabled stage requests whole-block lookahead
    // (e.g. ChordOptimizer), partition into contiguous streaming runs and block-pass stages.
    bool has_block_pass = false;
    for (const auto& s : stages_) {
        if (s && s->isEnabled() && s->isBlockPassProcessor()) {
            has_block_pass = true;
            break;
        }
    }
    if (has_block_pass) {
        std::vector<NoteEvent> cur_notes = input_notes;
        std::vector<TimedMidiMessage> all_ccs;
        size_t i = 0;
        while (i < stages_.size()) {
            if (!stages_[i] || !stages_[i]->isEnabled()) {
                ++i;
                continue;
            }
            if (stages_[i]->isBlockPassProcessor()) {
                std::array<bool, 128> stage_cc_mask{};
                for (const auto& b : stages_[i]->ccBindings()) {
                    stage_cc_mask[b.cc_number & 0x7F] = true;
                }
                std::vector<TimedMidiMessage> stage_ccs;
                for (const auto& cc : input_ccs) {
                    if (cc.msg.type != MidiEventType::ControlChange || cc.tick < 0) continue;
                    if (length_ticks > 0 && cc.tick >= length_ticks) continue;
                    if (stage_cc_mask[cc.msg.data1 & 0x7F]) {
                        stage_ccs.push_back(cc);
                    }
                }
                cur_notes = stages_[i]->processBlockNotes(cur_notes, stage_ccs, length_ticks, ctx);
                ++i;
            } else {
                ProcessorChain sub;
                while (i < stages_.size()) {
                    if (!stages_[i] || !stages_[i]->isEnabled()) {
                        ++i;
                        continue;
                    }
                    if (stages_[i]->isBlockPassProcessor()) {
                        break;
                    }
                    sub.add(stages_[i]->clone());
                    ++i;
                }
                if (!sub.empty()) {
                    auto seg = sub.renderEvents(cur_notes, input_ccs, length_ticks, ctx);
                    cur_notes = std::move(seg.notes);
                    all_ccs.insert(all_ccs.end(), seg.cc_messages.begin(), seg.cc_messages.end());
                }
            }
        }
        std::stable_sort(all_ccs.begin(), all_ccs.end(),
                         [](const TimedMidiMessage& a, const TimedMidiMessage& b) {
                             if (a.tick != b.tick) return a.tick < b.tick;
                             return eventOrderPriority(a.msg) < eventOrderPriority(b.msg);
                         });
        out_data.notes = std::move(cur_notes);
        out_data.cc_messages = std::move(all_ccs);
        return out_data;
    }

    ProcessorChain local = clone();
    const auto dummy_mask = local.boundCcMask(true);

    std::vector<TimedMidiMessage> triggers;
    triggers.reserve(input_notes.size() * 2 + input_ccs.size());
    for (const auto& cc : input_ccs) {
        if (cc.msg.type != MidiEventType::ControlChange || cc.tick < 0) {
            continue;
        }
        if (length_ticks > 0 && cc.tick >= length_ticks) {
            continue;
        }
        const uint8_t cc_num = static_cast<uint8_t>(cc.msg.data1 & 0x7F);
        if (!dummy_mask[cc_num]) {
            continue;
        }
        triggers.push_back(cc);
    }
    for (const auto& n : input_notes) {
        if (n.velocity == 0 || n.start_tick < 0) {
            continue;
        }
        if (length_ticks > 0 && n.start_tick >= length_ticks) {
            continue;
        }
        Tick off_tick = n.start_tick + std::max<Tick>(1, n.duration_tick);
        if (length_ticks > 0 && off_tick >= length_ticks) {
            off_tick = length_ticks - 1;
        }
        if (off_tick <= n.start_tick) {
            off_tick = n.start_tick + 1;
        }
        triggers.push_back({n.start_tick, MidiMessage::noteOn(n.channel, n.pitch, n.velocity)});
        triggers.push_back({off_tick, MidiMessage::noteOff(n.channel, n.pitch, n.off_velocity)});
    }

    std::stable_sort(triggers.begin(), triggers.end(),
                     [](const TimedMidiMessage& a, const TimedMidiMessage& b) {
                         if (a.tick != b.tick) {
                             return a.tick < b.tick;
                         }
                         return eventOrderPriority(a.msg) < eventOrderPriority(b.msg);
                     });

    std::vector<TimedMidiMessage> emitted;
    emitted.reserve(std::max<size_t>(triggers.size() * 4, 64));

    const Tick end_tick = (length_ticks > 0)
                              ? length_ticks
                              : (triggers.empty() ? (kPPQ * 4) : (triggers.back().tick + kPPQ));
    Tick cursor = 0;
    size_t idx = 0;
    while (cursor < end_tick || idx < triggers.size()) {
        // Process all NoteOff / Dummy-CC matrix updates / NoteOn triggers at tick == cursor first.
        // Ordering guaranteed by eventOrderPriority: NoteOff (1) < CC (5) < NoteOn (8).
        while (idx < triggers.size() && triggers[idx].tick <= cursor) {
            const auto& trig = triggers[idx];
            if (trig.msg.type == MidiEventType::ControlChange &&
                dummy_mask[trig.msg.data1 & 0x7F]) {
                // Flattened matrix interception: update bound FX params directly; never pass CC down chain.
                local.applyDummyCcToAllStages(static_cast<uint8_t>(trig.msg.data1 & 0x7F),
                                              static_cast<uint8_t>(trig.msg.data2 & 0x7F));
            } else {
                local.processInput(trig.msg, cursor, ctx, emitted);
            }
            ++idx;
        }

        Tick next_t = end_tick;
        if (idx < triggers.size()) {
            next_t = std::min(next_t, triggers[idx].tick);
        }
        for (const auto& stg : local.stages_) {
            if (!stg || !stg->isEnabled()) continue;
            const Tick st = stg->nextEventTick(cursor, ctx);
            if (st > cursor && st < next_t) {
                next_t = st;
            }
        }

        if (next_t > cursor) {
            local.advance(cursor, next_t, ctx, emitted);
            cursor = next_t;
        } else if (idx >= triggers.size()) {
            break;
        } else {
            break;
        }
    }

    const Tick flush_tick = (length_ticks > 0) ? (length_ticks - 1) : end_tick;
    local.reset(flush_tick, emitted);

    // Pair emitted NoteOn / NoteOff chronologically into clean NoteEvent list.
    std::stable_sort(emitted.begin(), emitted.end(),
                     [](const TimedMidiMessage& a, const TimedMidiMessage& b) {
                         if (a.tick != b.tick) {
                             return a.tick < b.tick;
                         }
                         return eventOrderPriority(a.msg) < eventOrderPriority(b.msg);
                     });

    struct OpenNote {
        uint8_t ch = 0;
        uint8_t pitch = 0;
        Tick start_tick = 0;
        uint8_t velocity = 100;
    };
    std::vector<OpenNote> open;
    open.reserve(32);

    std::vector<NoteEvent> result;
    result.reserve(emitted.size() / 2);
    uint64_t next_id = 1;

    for (const auto& ev : emitted) {
        const uint8_t ch = static_cast<uint8_t>(ev.msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(ev.msg.data1 & 0x7F);
        if (isNoteOnMsg(ev.msg)) {
            open.push_back({ch, pitch, ev.tick, ev.msg.data2});
        } else if (isNoteOffMsg(ev.msg)) {
            for (auto it = open.begin(); it != open.end(); ++it) {
                if (it->ch == ch && it->pitch == pitch) {
                    const OpenNote on = *it;
                    open.erase(it);
                    Tick start = on.start_tick;
                    if (length_ticks > 0 && start >= length_ticks) {
                        break;
                    }
                    Tick end = ev.tick;
                    if (length_ticks > 0 && end >= length_ticks) {
                        end = length_ticks - 1;
                    }
                    const Tick dur = std::max<Tick>(1, end - start);
                    result.push_back({next_id++, start, dur, ch, pitch, on.velocity, ev.msg.data2});
                    break;
                }
            }
        } else if (ev.msg.type == MidiEventType::ControlChange) {
            if (ev.tick >= 0 && (length_ticks <= 0 || ev.tick < length_ticks)) {
                out_data.cc_messages.push_back(ev);
            }
        }
    }

    // Close any remaining open notes at block end.
    for (const auto& on : open) {
        if (length_ticks > 0 && on.start_tick >= length_ticks) {
            continue;
        }
        const Tick end = (length_ticks > 0) ? (length_ticks - 1) : (on.start_tick + 1);
        const Tick dur = std::max<Tick>(1, end - on.start_tick);
        result.push_back({next_id++, on.start_tick, dur, on.ch, on.pitch, on.velocity, 0});
    }

    std::stable_sort(result.begin(), result.end(), [](const NoteEvent& a, const NoteEvent& b) {
        if (a.start_tick != b.start_tick) {
            return a.start_tick < b.start_tick;
        }
        if (a.channel != b.channel) {
            return a.channel < b.channel;
        }
        return a.pitch < b.pitch;
    });

    out_data.notes = std::move(result);
    return out_data;
}

RenderedChainEvents ProcessorChain::renderEvents(const std::vector<NoteEvent>& input_notes,
                                                  Tick length_ticks,
                                                  const ProcessorContext& ctx) const {
    const std::vector<TimedMidiMessage> empty_ccs;
    return renderEvents(input_notes, empty_ccs, length_ticks, ctx);
}

std::vector<NoteEvent> ProcessorChain::renderNotes(const std::vector<NoteEvent>& input_notes,
                                                   Tick length_ticks,
                                                   const ProcessorContext& ctx) const {
    return renderEvents(input_notes, length_ticks, ctx).notes;
}

const char* chordQualityName(ChordQuality quality) noexcept {
    switch (quality) {
        case ChordQuality::Major: return "Major";
        case ChordQuality::Minor: return "Minor";
        case ChordQuality::Maj7: return "Maj7";
        case ChordQuality::Min7: return "Min7";
        case ChordQuality::Dom7: return "Dom7";
        case ChordQuality::Sus2: return "Sus2";
        case ChordQuality::Sus4: return "Sus4";
        case ChordQuality::Dim: return "Dim";
        case ChordQuality::Aug: return "Aug";
        case ChordQuality::Power5: return "Power5";
        case ChordQuality::DiatonicTriad: return "Diatonic Triad";
        case ChordQuality::Diatonic7th: return "Diatonic 7th";
        case ChordQuality::Diatonic9th: return "Diatonic 9th";
        case ChordQuality::DiatonicAdd9: return "Diatonic Add9";
        case ChordQuality::Maj9: return "Maj9";
        case ChordQuality::Min9: return "Min9";
        case ChordQuality::Dom9: return "Dom9";
        case ChordQuality::Dom13: return "Dom13";
        case ChordQuality::Min11: return "Min11";
        case ChordQuality::SixNine: return "6/9";
        case ChordQuality::NineSus4: return "9sus4";
        case ChordQuality::HalfDim7: return "m7b5";
        case ChordQuality::Dim7: return "Dim7";
        case ChordQuality::Dom7b9: return "7b9";
        case ChordQuality::Dom7Sharp9: return "7#9";
    }
    return "Unknown";
}

const char* progressionSourceName(ProgressionSource src) noexcept {
    switch (src) {
        case ProgressionSource::Preset: return "Preset";
        case ProgressionSource::Markov: return "Markov";
        case ProgressionSource::Custom: return "Custom";
    }
    return "Preset";
}

const char* progressionPresetName(ProgressionPreset preset) noexcept {
    switch (preset) {
        case ProgressionPreset::PopAxis:         return "I-V-vi-IV (Pop)";
        case ProgressionPreset::PopSensitive:    return "vi-IV-I-V (Sensitive)";
        case ProgressionPreset::FiftiesDooWop:   return "I-vi-IV-V (50s)";
        case ProgressionPreset::RoyalRoad:       return "IV-V-iii-vi (Royal)";
        case ProgressionPreset::Canon:           return "Canon (8-bar)";
        case ProgressionPreset::Jazz2516:        return "ii-V-I-vi (Jazz)";
        case ProgressionPreset::Jazz1625:        return "I-vi-ii-V (Turnaround)";
        case ProgressionPreset::Jazz3625:        return "iii-vi-ii-V (Jazz)";
        case ProgressionPreset::RockMixolydian:  return "I-bVII-IV-I (Rock)";
        case ProgressionPreset::AndalusianMinor: return "i-bVII-bVI-V (Andal.)";
        case ProgressionPreset::EpicMinor:       return "i-bVI-bIII-bVII (Epic)";
        case ProgressionPreset::Blues12Bar:      return "12-Bar Blues";
        case ProgressionPreset::CityPopTwoOfUs:  return "Just the Two of Us (City Pop)";
        case ProgressionPreset::CityPopRoyal8:   return "City Pop Royal 8-Bar";
        case ProgressionPreset::JazzMinor251:    return "ii-V-i (Minor Jazz)";
        case ProgressionPreset::JazzBackdoor:    return "IV-bVII-I (Backdoor)";
        case ProgressionPreset::JazzColtraneCycle: return "Coltrane 3rds Cycle";
        case ProgressionPreset::FunkDorianVamp:  return "i-IV (Funk Dorian)";
        case ProgressionPreset::FunkSyncVamp:    return "i-i-IV-bVII (Funk)";
        case ProgressionPreset::ElectronicaHypnotic: return "i-bVII-bVI-bVII (Hypnotic)";
    }
    return "I-V-vi-IV (Pop)";
}

const char* voicingStyleName(VoicingStyle style) noexcept {
    switch (style) {
        case VoicingStyle::Close: return "Close";
        case VoicingStyle::Open: return "Open (Spread)";
        case VoicingStyle::Drop2: return "Drop-2";
        case VoicingStyle::Drop3: return "Drop-3";
        case VoicingStyle::Drop2And4: return "Drop-2&4";
        case VoicingStyle::Shell: return "Shell (1-3-7)";
        case VoicingStyle::PianoSplit: return "Piano Split (LH+RH)";
        case VoicingStyle::GuitarFretboard: return "Guitar (Fretboard)";
        case VoicingStyle::RootlessA: return "Rootless A (3-5-7-9)";
        case VoicingStyle::RootlessB: return "Rootless B (7-9-3-5)";
        case VoicingStyle::Quartal: return "Quartal (4ths)";
    }
    return "Unknown";
}

const char* voiceLeadingModeName(VoiceLeadingMode mode) noexcept {
    switch (mode) {
        case VoiceLeadingMode::Off: return "Off";
        case VoiceLeadingMode::SmoothAll: return "Smooth (All)";
        case VoiceLeadingMode::SmoothKeepBass: return "Smooth (Keep Bass)";
    }
    return "Off";
}

const char* variationModeName(VariationMode mode) noexcept {
    switch (mode) {
        case VariationMode::Fixed: return "Fixed";
        case VariationMode::CycleInversions: return "Cycle";
        case VariationMode::SeededRandom: return "Random";
    }
    return "Fixed";
}

const char* arpModeName(ArpMode mode) noexcept {
    switch (mode) {
        case ArpMode::Up: return "Up";
        case ArpMode::Down: return "Down";
        case ArpMode::UpDown: return "Up-Down";
        case ArpMode::DownUp: return "Down-Up";
        case ArpMode::OrderPlayed: return "Order";
        case ArpMode::Random: return "Random";
        case ArpMode::ChordPulse: return "ChordPulse";
    }
    return "Unknown";
}

const char* drumSourceName(DrumSource src) noexcept {
    switch (src) {
        case DrumSource::Preset:    return "Preset";
        case DrumSource::Euclidean: return "Euclidean";
        case DrumSource::Custom:    return "Custom";
    }
    return "Preset";
}

const char* drumPresetName(DrumPreset preset) noexcept {
    switch (preset) {
        case DrumPreset::Rock:             return "Rock";
        case DrumPreset::Pop8Beat:         return "Pop 8-Beat";
        case DrumPreset::Funk16Beat:       return "Funk 16-Beat";
        case DrumPreset::HipHopBoomBap:    return "Hip-Hop Boom-Bap";
        case DrumPreset::Trap:             return "Trap";
        case DrumPreset::HouseFourOnFloor: return "House 4-on-Floor";
        case DrumPreset::Disco:            return "Disco";
        case DrumPreset::JazzSwing:        return "Jazz Swing";
        case DrumPreset::BossaNova:        return "Bossa Nova";
        case DrumPreset::ReggaeOneDrop:    return "Reggae One-Drop";
        case DrumPreset::Ballad:           return "Ballad";
        case DrumPreset::MetalDoubleKick:  return "Metal Double-Kick";
    }
    return "Rock";
}

const char* drumTimeFeelName(DrumTimeFeel feel) noexcept {
    switch (feel) {
        case DrumTimeFeel::Normal:     return "16th";
        case DrumTimeFeel::HalfTime:   return "Half-Time";
        case DrumTimeFeel::DoubleTime: return "Double-Time";
        case DrumTimeFeel::Triplet12:  return "12-Triplet";
    }
    return "16th";
}

const char* drumVoiceName(DrumVoice voice) noexcept {
    switch (voice) {
        case DrumVoice::Kick:      return "Kick";
        case DrumVoice::Snare:     return "Snare";
        case DrumVoice::ClapRim:   return "Clap/Rim";
        case DrumVoice::ClosedHat: return "Closed HH";
        case DrumVoice::OpenHat:   return "Open HH";
        case DrumVoice::PercRide:  return "Ride/Perc";
    }
    return "Kick";
}

const char* bassSourceName(BassSource src) noexcept {
    return (src == BassSource::Custom) ? "Custom" : "Preset";
}

const char* bassPresetName(BassPreset preset) noexcept {
    switch (preset) {
        case BassPreset::JazzWalking:          return "Jazz Walking";
        case BassPreset::JazzTwoFeel:          return "Jazz 2-Feel";
        case BassPreset::CityPopOctave:        return "City Pop Octave";
        case BassPreset::CityPopDisco:         return "City Pop Disco";
        case BassPreset::Funk16thGhost:        return "Funk 16th Ghost";
        case BassPreset::FunkSlapPop:          return "Funk Slap & Pop";
        case BassPreset::ElectronicaRolling16: return "Electronica Rolling 16";
        case BassPreset::ElectronicaAcid303:   return "Electronica Acid 303";
    }
    return "Funk 16th Ghost";
}

const char* bassStepRoleName(BassStepRole role) noexcept {
    switch (role) {
        case BassStepRole::Root:     return "R";
        case BassStepRole::Octave:   return "8v";
        case BassStepRole::Fifth:    return "5";
        case BassStepRole::Third:    return "3";
        case BassStepRole::Seventh:  return "7";
        case BassStepRole::Approach: return "Ap";
    }
    return "R";
}

const char* rhythmSourceName(RhythmSource src) noexcept {
    return (src == RhythmSource::Custom) ? "Custom" : "Preset";
}

const char* rhythmPresetName(RhythmPreset preset) noexcept {
    switch (preset) {
        case RhythmPreset::JazzCharleston:        return "Jazz Charleston";
        case RhythmPreset::JazzSyncComp:          return "Jazz Sync Comp";
        case RhythmPreset::CityPopEP:             return "City Pop EP";
        case RhythmPreset::CityPopBrassStab:      return "City Pop Brass Stab";
        case RhythmPreset::FunkGuitar16th:        return "Funk Guitar 16th";
        case RhythmPreset::FunkClavinet:          return "Funk Clavinet";
        case RhythmPreset::ElectronicaTranceGate: return "Electronica Trance Gate";
        case RhythmPreset::ElectronicaHouseStab:  return "Electronica House Stab";
    }
    return "City Pop EP";
}

const char* rhythmTimeFeelName(RhythmTimeFeel feel) noexcept {
    switch (feel) {
        case RhythmTimeFeel::Sixteenth16: return "16th";
        case RhythmTimeFeel::Triplet12:   return "12-Triplet";
        case RhythmTimeFeel::Eighth8:     return "8th";
    }
    return "16th";
}

const char* rhythmVoicingSplitName(RhythmVoicingSplit split) noexcept {
    switch (split) {
        case RhythmVoicingSplit::FullChord:    return "Full Chord";
        case RhythmVoicingSplit::BassAltTop:   return "Bass-Alt-Top";
        case RhythmVoicingSplit::GhostTopOnly: return "Ghost Top Only";
    }
    return "Full Chord";
}

const char* rhythmStrumModeName(RhythmStrumMode mode) noexcept {
    switch (mode) {
        case RhythmStrumMode::Off:       return "Off";
        case RhythmStrumMode::Down:      return "Down";
        case RhythmStrumMode::Up:        return "Up";
        case RhythmStrumMode::Alternate: return "Alternate";
    }
    return "Off";
}

const char* grooveSwingGridName(GrooveSwingGrid grid) noexcept {
    return (grid == GrooveSwingGrid::Eighth8) ? "8th" : "16th";
}

const char* grooveAccentPresetName(GrooveAccentPreset preset) noexcept {
    switch (preset) {
        case GrooveAccentPreset::Off:         return "Off";
        case GrooveAccentPreset::Downbeat13:  return "Downbeat 1&3";
        case GrooveAccentPreset::Backbeat24:  return "Backbeat 2&4";
        case GrooveAccentPreset::OffbeatSync: return "Offbeat Sync";
        case GrooveAccentPreset::JazzRide:    return "Jazz Ride";
    }
    return "Off";
}

const char* modWaveformName(ModWaveform wf) noexcept {
    switch (wf) {
        case ModWaveform::SidechainPump: return "Sidechain Pump";
        case ModWaveform::Sine:          return "Sine";
        case ModWaveform::Triangle:      return "Triangle";
        case ModWaveform::SawUp:         return "Saw Up";
        case ModWaveform::SawDown:       return "Saw Down";
        case ModWaveform::Square:        return "Square";
        case ModWaveform::Step16:        return "Step 16";
    }
    return "Sidechain Pump";
}

const char* modTriggerModeName(ModTriggerMode mode) noexcept {
    return (mode == ModTriggerMode::WhileNotesHeld) ? "While Notes Held" : "Always";
}

const char* chordOptPresetName(ChordOptPreset preset) noexcept {
    switch (preset) {
        case ChordOptPreset::BalancedPop:   return "Balanced Pop";
        case ChordOptPreset::JazzSmooth:    return "Jazz Smooth";
        case ChordOptPreset::OpenCinematic: return "Open Cinematic";
        case ChordOptPreset::TightComp:     return "Tight Comp";
        case ChordOptPreset::PianoBallad:   return "Piano Ballad";
        case ChordOptPreset::Custom:        return "Custom";
    }
    return "Balanced Pop";
}

const char* chordOptVoicingPoolName(ChordOptVoicingPool pool) noexcept {
    switch (pool) {
        case ChordOptVoicingPool::AutoMix:    return "Auto Mix";
        case ChordOptVoicingPool::CloseOnly:  return "Close Only";
        case ChordOptVoicingPool::OpenSpread: return "Open & Spread";
        case ChordOptVoicingPool::Drop2Drop3: return "Drop-2 / Drop-3";
        case ChordOptVoicingPool::PianoSplit: return "Piano Split";
    }
    return "Auto Mix";
}

const char* chordOptBassStrategyName(ChordOptBassStrategy strategy) noexcept {
    switch (strategy) {
        case ChordOptBassStrategy::KeepRootBass:  return "Keep Root Bass";
        case ChordOptBassStrategy::SmoothSlash:   return "Smooth Slash";
        case ChordOptBassStrategy::FreeInversion: return "Free Inversion";
    }
    return "Keep Root Bass";
}

const char* chordOptTopContourName(ChordOptTopContour contour) noexcept {
    switch (contour) {
        case ChordOptTopContour::Smooth:     return "Smooth";
        case ChordOptTopContour::Arch:       return "Arch";
        case ChordOptTopContour::Ascending:  return "Ascending";
        case ChordOptTopContour::Descending: return "Descending";
    }
    return "Smooth";
}

std::string summarizeProcessor(const IMidiProcessor& proc) {
    static constexpr const char* kKeys[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    if (const auto* sq = dynamic_cast<const ScaleQuantizerProcessor*>(&proc)) {
        const auto& p = sq->params();
        if (p.follow_song_scale) {
            return "Follow Song Scale";
        }
        return std::string(kKeys[p.root_key % 12]) + " " + scaleName(p.scale);
    }
    if (const auto* cg = dynamic_cast<const ChordGeneratorProcessor*>(&proc)) {
        const auto& p = cg->params();
        std::string s = chordQualityName(p.quality);
        if (p.inversion != 0) {
            s += ", Inv " + std::to_string(p.inversion);
        }
        if (p.drop2) {
            s += ", Drop2";
        }
        if (p.strum_ticks > 0) {
            s += ", Strum " + std::to_string(p.strum_ticks) + "t";
        }
        return s;
    }
    if (const auto* cp = dynamic_cast<const ChordProgressionProcessor*>(&proc)) {
        const auto& p = cp->params();
        std::string s;
        if (p.source == ProgressionSource::Preset) {
            s = progressionPresetName(p.preset);
        } else if (p.source == ProgressionSource::Markov) {
            s = "Markov (" + std::to_string(p.markov_length) + ")";
        } else {
            s = "Custom (" + p.custom_degrees + ")";
        }
        if (p.chord_ticks == kPPQ * 8) s += ", 2 Bars";
        else if (p.chord_ticks == kPPQ * 4) s += ", 1 Bar";
        else if (p.chord_ticks == kPPQ * 2) s += ", 1/2 Bar";
        else if (p.chord_ticks == kPPQ) s += ", 1/4 Bar";
        else s += ", " + std::to_string(p.chord_ticks) + "t";
        s += (p.trigger_mode == ProgressionTriggerMode::AutoGrid) ? ", Auto" : ", Step";
        return s;
    }
    if (const auto* dp = dynamic_cast<const DrumPatternProcessor*>(&proc)) {
        const auto& p = dp->params();
        std::string s = (p.source == DrumSource::Preset)
                            ? drumPresetName(p.preset)
                            : drumSourceName(p.source);
        s += ", ";
        s += drumTimeFeelName(p.time_feel);
        if (p.time_feel != DrumTimeFeel::Triplet12 && p.swing_pct > 50) {
            s += ", Sw " + std::to_string(p.swing_pct) + "%";
        }
        if (p.fill_every_bars > 0 && p.fill_intensity > 0) {
            s += ", Fill " + std::to_string(p.fill_every_bars) + "b";
        }
        s += p.force_channel_10 ? ", Ch10" : ", BlkCh";
        return s;
    }
    if (const auto* bp = dynamic_cast<const BasslineProcessor*>(&proc)) {
        const auto& p = bp->params();
        std::string s = (p.source == BassSource::Preset)
                            ? bassPresetName(p.preset)
                            : "Custom";
        if (p.octave_shift != 0) {
            s += ", Oct " + std::string(p.octave_shift > 0 ? "+" : "") + std::to_string(p.octave_shift);
        }
        if (p.swing_pct > 50) {
            s += ", Sw " + std::to_string(p.swing_pct) + "%";
        }
        return s;
    }
    if (const auto* rc = dynamic_cast<const RhythmCompProcessor*>(&proc)) {
        const auto& p = rc->params();
        std::string s = (p.source == RhythmSource::Preset)
                            ? rhythmPresetName(p.preset)
                            : "Custom";
        s += ", ";
        s += rhythmTimeFeelName(p.time_feel);
        if (p.strum_mode != RhythmStrumMode::Off && p.strum_ticks > 0) {
            s += ", Strum";
        }
        return s;
    }
    if (const auto* gh = dynamic_cast<const GrooveHumanizerProcessor*>(&proc)) {
        const auto& p = gh->params();
        std::string s = grooveSwingGridName(p.swing_grid);
        s += " Sw " + std::to_string(p.swing_pct) + "%";
        if (p.pocket_ticks > 0) {
            s += ", +" + std::to_string(p.pocket_ticks) + "t";
        }
        if (p.accent_preset != GrooveAccentPreset::Off) {
            s += ", ";
            s += grooveAccentPresetName(p.accent_preset);
        }
        return s;
    }
    if (const auto* mm = dynamic_cast<const MidiModulatorProcessor*>(&proc)) {
        const auto& p = mm->params();
        std::string s = "CC" + std::to_string(p.cc_number) + " ";
        s += modWaveformName(p.waveform);
        if (p.trigger_mode == ModTriggerMode::WhileNotesHeld) {
            s += " (Held)";
        }
        return s;
    }
    if (const auto* me = dynamic_cast<const MidiNoteEchoProcessor*>(&proc)) {
        const auto& p = me->params();
        std::string s = std::to_string(p.repeats) + "x ";
        if (p.delay_ticks == (kPPQ * 3) / 4) s += "3/16";
        else if (p.delay_ticks == kPPQ / 2) s += "1/8";
        else if (p.delay_ticks == kPPQ / 4) s += "1/16";
        else if (p.delay_ticks == kPPQ) s += "1/4";
        else s += std::to_string(p.delay_ticks) + "t";
        if (p.pitch_step != 0) {
            s += ", " + std::string(p.pitch_step > 0 ? "+" : "") + std::to_string(p.pitch_step) + "st";
        }
        if (p.probability_pct < 100) {
            s += ", " + std::to_string(p.probability_pct) + "%";
        }
        return s;
    }
    if (const auto* cv = dynamic_cast<const ChordVariationProcessor*>(&proc)) {
        const auto& p = cv->params();
        auto pitchToLabel = [&](uint8_t pitch) {
            return std::string(kKeys[pitch % 12]) + std::to_string((static_cast<int>(pitch) / 12) - 1);
        };
        std::string s = voicingStyleName(p.style);
        if (p.style == VoicingStyle::GuitarFretboard) {
            s += " (" + std::to_string(p.guitar_min_fret) + "-" +
                 std::to_string(p.guitar_max_fret) + "f)";
        } else {
            s += ", " + pitchToLabel(p.min_pitch) + "-" + pitchToLabel(p.max_pitch);
        }
        if (p.voice_leading == VoiceLeadingMode::SmoothAll) {
            s += ", Smooth VL";
        } else if (p.voice_leading == VoiceLeadingMode::SmoothKeepBass) {
            s += ", KeepBass VL";
        }
        if (p.variation_mode == VariationMode::CycleInversions) {
            s += ", Cycle";
        } else if (p.variation_mode == VariationMode::SeededRandom) {
            s += ", Rand";
        }
        if (p.strum_ticks > 0) {
            s += ", Strum " + std::to_string(p.strum_ticks) + "t";
        }
        return s;
    }
    if (const auto* co = dynamic_cast<const ChordOptimizerProcessor*>(&proc)) {
        const auto& p = co->params();
        std::string s = chordOptVoicingPoolName(p.voicing_pool);
        s += ", ";
        if (p.bass_strategy == ChordOptBassStrategy::KeepRootBass) s += "KeepRoot";
        else if (p.bass_strategy == ChordOptBassStrategy::SmoothSlash) s += "Slash";
        else s += "FreeBass";
        if (p.keep_top_melody) s += ", KeepTop";
        if (p.loop_aware) s += ", Loop";
        return s;
    }
    if (const auto* ap = dynamic_cast<const ArpeggiatorProcessor*>(&proc)) {
        const auto& p = ap->params();
        std::string rate = std::to_string(p.step_ticks) + "t";
        if (p.step_ticks == kPPQ) rate = "1/4";
        else if (p.step_ticks == kPPQ / 2) rate = "1/8";
        else if (p.step_ticks == kPPQ / 3) rate = "1/8T";
        else if (p.step_ticks == kPPQ / 4) rate = "1/16";
        else if (p.step_ticks == kPPQ / 6) rate = "1/16T";
        else if (p.step_ticks == kPPQ / 8) rate = "1/32";
        char buf[128];
        if (p.step_mask != 0xFFFF) {
            std::snprintf(buf, sizeof(buf), "%s, %s, %d oct, %04X",
                          arpModeName(p.mode), rate.c_str(), p.octaves, p.step_mask);
        } else {
            std::snprintf(buf, sizeof(buf), "%s, %s, %d oct",
                          arpModeName(p.mode), rate.c_str(), p.octaves);
        }
        return buf;
    }
    return proc.name();
}

}  // namespace midiseq
