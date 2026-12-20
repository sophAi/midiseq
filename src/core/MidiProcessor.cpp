#include "midiseq/MidiProcessor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <set>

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
        case ChordQuality::DiatonicTriad:
        case ChordQuality::Diatonic7th:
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
// ScaleQuantizerProcessor
// ===========================================================================
ScaleQuantizerProcessor::ScaleQuantizerProcessor(ScaleQuantizerParams params) : params_(params) {
    for (auto& row : mapped_pitch_) {
        row.fill(-1);
    }
}

std::unique_ptr<IMidiProcessor> ScaleQuantizerProcessor::clone() const {
    auto copy = std::make_unique<ScaleQuantizerProcessor>(params_);
    copy->setEnabled(enabled_);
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
        const uint8_t root = params_.follow_song_scale ? ctx.root_key : params_.root_key;
        const ScaleType sc = params_.follow_song_scale ? ctx.scale : params_.scale;
        const uint8_t q = quantizePitchToScale(in_pitch, root, sc);
        mapped_pitch_[ch][in_pitch] = static_cast<int8_t>(q);
        out.push_back({tick, MidiMessage::noteOn(ch, q, msg.data2)});
    } else if (isNoteOffMsg(msg)) {
        const int8_t mapped = mapped_pitch_[ch][in_pitch];
        const uint8_t off_pitch = (mapped >= 0) ? static_cast<uint8_t>(mapped) : in_pitch;
        mapped_pitch_[ch][in_pitch] = -1;
        out.push_back({tick, MidiMessage::noteOff(ch, off_pitch, msg.data2)});
    } else {
        out.push_back({tick, msg});
    }
}

void ScaleQuantizerProcessor::advance(Tick, Tick, const ProcessorContext&, std::vector<TimedMidiMessage>&) {}

void ScaleQuantizerProcessor::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        for (uint8_t p = 0; p < kNumNotes; ++p) {
            const int8_t mapped = mapped_pitch_[ch][p];
            if (mapped >= 0) {
                out.push_back({tick, MidiMessage::noteOff(ch, static_cast<uint8_t>(mapped), 0)});
                mapped_pitch_[ch][p] = -1;
            }
        }
    }
}

// ===========================================================================
// ChordGeneratorProcessor
// ===========================================================================
ChordGeneratorProcessor::ChordGeneratorProcessor(ChordParams params) : params_(params) {
    active_tones_.reserve(64);
    pending_tones_.reserve(64);
}

std::unique_ptr<IMidiProcessor> ChordGeneratorProcessor::clone() const {
    auto copy = std::make_unique<ChordGeneratorProcessor>(params_);
    copy->setEnabled(enabled_);
    return copy;
}

std::vector<uint8_t> ChordGeneratorProcessor::buildChordPitches(uint8_t root_pitch,
                                                                const ProcessorContext& ctx) const {
    std::vector<int> pitches;
    const int base_root = static_cast<int>(root_pitch) + params_.octave_shift * 12;

    if (params_.quality == ChordQuality::DiatonicTriad ||
        params_.quality == ChordQuality::Diatonic7th) {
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
            const int tone_count = (params_.quality == ChordQuality::Diatonic7th) ? 4 : 3;
            for (int i = 0; i < tone_count; ++i) {
                const size_t idx = root_idx + static_cast<size_t>(i * 2);
                if (idx < scale_notes.size()) {
                    pitches.push_back(scale_notes[idx]);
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
        // Release any stale tones for the same trigger before re-triggering.
        for (auto it = active_tones_.begin(); it != active_tones_.end();) {
            if (it->trigger_ch == ch && it->trigger_pitch == in_pitch) {
                out.push_back({tick, MidiMessage::noteOff(ch, it->out_pitch, 0)});
                it = active_tones_.erase(it);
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
        // Release all sounding chord tones belonging to this trigger
        for (auto it = active_tones_.begin(); it != active_tones_.end();) {
            if (it->trigger_ch == ch && it->trigger_pitch == in_pitch) {
                out.push_back({tick, MidiMessage::noteOff(ch, it->out_pitch, msg.data2)});
                it = active_tones_.erase(it);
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
    if (!params_.latch) {
        latched_notes_.clear();
    }
}

std::unique_ptr<IMidiProcessor> ArpeggiatorProcessor::clone() const {
    auto copy = std::make_unique<ArpeggiatorProcessor>(params_);
    copy->setEnabled(enabled_);
    return copy;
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

    // Flush note-offs falling strictly before to_tick.
    flushDueOffs(to_tick, out);

    const auto& src = activeSourceNotes();
    if (!running_ || src.empty()) {
        return;
    }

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
                    for (const auto& n : pattern) {
                        triggerNote(n);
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
ProcessorChain::ProcessorChain(const ProcessorChain& other) {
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
        // First feed upstream events accumulated so far into this stage.
        for (const auto& item : scratch_a_) {
            stages_[i]->processInput(item.msg, item.tick, ctx, scratch_b_);
        }
        // Then advance this stage across the clock slice.
        stages_[i]->advance(from_tick, to_tick, ctx, scratch_b_);
        scratch_a_.swap(scratch_b_);
    }

    out.insert(out.end(), scratch_a_.begin(), scratch_a_.end());
}

void ProcessorChain::reset(Tick tick, std::vector<TimedMidiMessage>& out) {
    for (auto& stage : stages_) {
        stage->reset(tick, out);
    }
}

std::vector<NoteEvent> ProcessorChain::renderNotes(const std::vector<NoteEvent>& input_notes,
                                                   Tick length_ticks,
                                                   const ProcessorContext& ctx) const {
    if (stages_.empty() || input_notes.empty()) {
        return input_notes;
    }

    ProcessorChain local = clone();

    std::vector<TimedMidiMessage> triggers;
    triggers.reserve(input_notes.size() * 2);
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
                         return eventOrderPriority(a.msg.type) < eventOrderPriority(b.msg.type);
                     });

    std::vector<TimedMidiMessage> emitted;
    emitted.reserve(triggers.size() * 4);

    Tick cursor = 0;
    size_t idx = 0;
    while (idx < triggers.size()) {
        const Tick t = triggers[idx].tick;
        if (t > cursor) {
            local.advance(cursor, t, ctx, emitted);
            cursor = t;
        }
        // Process all NoteOff triggers at tick t first, then NoteOn triggers.
        while (idx < triggers.size() && triggers[idx].tick == t) {
            local.processInput(triggers[idx].msg, t, ctx, emitted);
            ++idx;
        }
    }

    const Tick end_tick = (length_ticks > 0) ? length_ticks : (cursor + kPPQ);
    if (end_tick > cursor) {
        local.advance(cursor, end_tick, ctx, emitted);
    }
    const Tick flush_tick = (length_ticks > 0) ? (length_ticks - 1) : end_tick;
    local.reset(flush_tick, emitted);

    // Pair emitted NoteOn / NoteOff chronologically into clean NoteEvent list.
    std::stable_sort(emitted.begin(), emitted.end(),
                     [](const TimedMidiMessage& a, const TimedMidiMessage& b) {
                         if (a.tick != b.tick) {
                             return a.tick < b.tick;
                         }
                         return eventOrderPriority(a.msg.type) < eventOrderPriority(b.msg.type);
                     });

    struct OpenNote {
        Tick start_tick = 0;
        uint8_t velocity = 100;
    };
    std::array<std::array<std::deque<OpenNote>, kNumNotes>, kNumChannels> open{};

    std::vector<NoteEvent> result;
    result.reserve(emitted.size() / 2);
    uint64_t next_id = 1;

    for (const auto& ev : emitted) {
        const uint8_t ch = static_cast<uint8_t>(ev.msg.channel & 0x0F);
        const uint8_t pitch = static_cast<uint8_t>(ev.msg.data1 & 0x7F);
        if (isNoteOnMsg(ev.msg)) {
            open[ch][pitch].push_back({ev.tick, ev.msg.data2});
        } else if (isNoteOffMsg(ev.msg)) {
            auto& q = open[ch][pitch];
            if (!q.empty()) {
                const auto on = q.front();
                q.pop_front();
                Tick start = on.start_tick;
                if (length_ticks > 0 && start >= length_ticks) {
                    continue;
                }
                Tick end = ev.tick;
                if (length_ticks > 0 && end >= length_ticks) {
                    end = length_ticks - 1;
                }
                const Tick dur = std::max<Tick>(1, end - start);
                result.push_back({next_id++, start, dur, ch, pitch, on.velocity, ev.msg.data2});
            }
        }
    }

    // Close any remaining open notes at block end.
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        for (uint8_t p = 0; p < kNumNotes; ++p) {
            auto& q = open[ch][p];
            while (!q.empty()) {
                const auto on = q.front();
                q.pop_front();
                if (length_ticks > 0 && on.start_tick >= length_ticks) {
                    continue;
                }
                const Tick end = (length_ticks > 0) ? (length_ticks - 1) : (on.start_tick + 1);
                const Tick dur = std::max<Tick>(1, end - on.start_tick);
                result.push_back({next_id++, on.start_tick, dur, ch, p, on.velocity, 0});
            }
        }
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

    return result;
}

}  // namespace midiseq
