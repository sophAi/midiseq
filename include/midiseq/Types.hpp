#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace midiseq {

inline constexpr int kPPQ = 960;
inline constexpr int kNumChannels = 16;
inline constexpr int kNumNotes = 128;
inline constexpr int kTicksPerMidiClock = kPPQ / 24;  // 40 ticks per 0xF8 clock

using Tick = int64_t;

enum class MidiEventType : uint8_t {
    NoteOn,
    NoteOff,
    ControlChange,
    ProgramChange,
    PitchBend,
    ChannelPressure,
    Clock,
    Start,
    Continue,
    Stop
};

struct MidiMessage {
    MidiEventType type = MidiEventType::NoteOff;
    uint8_t channel = 0;      // 0..15
    uint8_t data1 = 0;        // pitch / cc number / program
    uint8_t data2 = 0;        // velocity / cc value
    int16_t pitch_bend = 0;   // -8192..8191

    static constexpr MidiMessage noteOn(uint8_t ch, uint8_t pitch, uint8_t velocity) {
        return {MidiEventType::NoteOn, static_cast<uint8_t>(ch & 0x0F),
                static_cast<uint8_t>(pitch & 0x7F), static_cast<uint8_t>(velocity & 0x7F), 0};
    }

    static constexpr MidiMessage noteOff(uint8_t ch, uint8_t pitch, uint8_t velocity = 0) {
        return {MidiEventType::NoteOff, static_cast<uint8_t>(ch & 0x0F),
                static_cast<uint8_t>(pitch & 0x7F), static_cast<uint8_t>(velocity & 0x7F), 0};
    }

    static constexpr MidiMessage cc(uint8_t ch, uint8_t cc_number, uint8_t value) {
        return {MidiEventType::ControlChange, static_cast<uint8_t>(ch & 0x0F),
                static_cast<uint8_t>(cc_number & 0x7F), static_cast<uint8_t>(value & 0x7F), 0};
    }

    static constexpr MidiMessage programChange(uint8_t ch, uint8_t program) {
        return {MidiEventType::ProgramChange, static_cast<uint8_t>(ch & 0x0F),
                static_cast<uint8_t>(program & 0x7F), 0, 0};
    }

    static constexpr MidiMessage pitchBend(uint8_t ch, int16_t value) {
        const int16_t clamped = std::clamp<int16_t>(value, -8192, 8191);
        return {MidiEventType::PitchBend, static_cast<uint8_t>(ch & 0x0F), 0, 0, clamped};
    }

    static constexpr MidiMessage channelPressure(uint8_t ch, uint8_t pressure) {
        return {MidiEventType::ChannelPressure, static_cast<uint8_t>(ch & 0x0F),
                static_cast<uint8_t>(pressure & 0x7F), 0, 0};
    }

    static constexpr MidiMessage clock() {
        return {MidiEventType::Clock, 0, 0, 0, 0};
    }

    static constexpr MidiMessage start() {
        return {MidiEventType::Start, 0, 0, 0, 0};
    }

    static constexpr MidiMessage cont() {
        return {MidiEventType::Continue, 0, 0, 0, 0};
    }

    static constexpr MidiMessage stop() {
        return {MidiEventType::Stop, 0, 0, 0, 0};
    }
};

struct NoteEvent {
    uint64_t id = 0;
    Tick start_tick = 0;
    Tick duration_tick = 240;
    uint8_t channel = 0;       // 0..15
    uint8_t pitch = 60;        // 0..127
    uint8_t velocity = 100;    // 1..127
    uint8_t off_velocity = 0;  // 0..127
};

struct ScheduledEvent {
    Tick tick = 0;
    MidiMessage msg{};
};

struct TempoEvent {
    Tick tick = 0;
    double bpm = 120.0;      // 20.0..400.0
};

// SVG-style vector Tempo automation node.
// When out_bpm >= 20.0, this node is a split/jump point arriving at `bpm`
// and instantaneously stepping to `out_bpm` at the exact same tick.
// `curve_tension` in [-1.0 .. +1.0] controls curvature toward the next node:
//   0.0 = linear, >0.0 = convex (fast initial change), <0.0 = concave (slow start).
struct TempoNode {
    Tick tick = 0;
    double bpm = 120.0;
    double out_bpm = -1.0;       // < 0 continuous; >= 20.0 split jump exit BPM
    double curve_tension = 0.0;  // [-1.0 .. +1.0]
    bool step_hold = false;      // true = hold flat until next node tick
};

struct GlobalVolumeEvent {
    Tick tick = 0;
    uint8_t percent = 100;   // 0..100
};

enum class GlobalVolumeMode : uint8_t {
    CC11Expression = 0,
    CC7Volume = 1,
};

struct TimelineMarker {
    uint64_t id = 0;
    Tick tick = 0;
    std::string name;             // Empty = pure vertical divider line; non-empty = named Marker (also jumpable)
    uint32_t color_rgb = 0;       // 0xRRGGBB (0 = default color)
    bool show_vertical_line = true;
};

constexpr int eventOrderPriority(MidiEventType type) {
    switch (type) {
        case MidiEventType::Stop:            return 0;
        case MidiEventType::NoteOff:         return 1;
        case MidiEventType::ProgramChange:   return 4;
        case MidiEventType::ControlChange:   return 5;
        case MidiEventType::PitchBend:       return 6;
        case MidiEventType::ChannelPressure: return 7;
        case MidiEventType::NoteOn:          return 8;
        case MidiEventType::Start:           return 9;
        case MidiEventType::Continue:        return 10;
        case MidiEventType::Clock:           return 11;
    }
    return 12;
}

// Strict same-tick ordering ensuring Bank Select precedes Program Change:
// Stop -> NoteOff -> CC0 (Bank MSB) -> CC32 (Bank LSB) -> PC -> other CC -> PB -> CP -> NoteOn.
constexpr int eventOrderPriority(const MidiMessage& msg) {
    if (msg.type == MidiEventType::ControlChange) {
        if (msg.data1 == 0)  return 2;  // Bank Select MSB (CC0)
        if (msg.data1 == 32) return 3;  // Bank Select LSB (CC32)
        return 5;
    }
    return eventOrderPriority(msg.type);
}

inline double ticksPerSecond(double bpm) {
    const double finite_bpm = std::isfinite(bpm) ? bpm : 120.0;
    const double safe_bpm = std::clamp(finite_bpm, 20.0, 400.0);
    return (safe_bpm / 60.0) * static_cast<double>(kPPQ);
}

inline int64_t ticksToNanoseconds(Tick ticks, double bpm) {
    const double tps = ticksPerSecond(bpm);
    return static_cast<int64_t>((static_cast<double>(ticks) / tps) * 1'000'000'000.0);
}

inline double nanosecondsToTicks(int64_t ns, double bpm) {
    const double tps = ticksPerSecond(bpm);
    return (static_cast<double>(ns) * tps) / 1'000'000'000.0;
}

inline std::string formatBarBeatTick(Tick tick, int beats_per_bar = 4) {
    const Tick safe_tick = std::max<Tick>(0, tick);
    const int64_t ticks_per_bar = static_cast<int64_t>(beats_per_bar) * kPPQ;
    const int64_t bar = (safe_tick / ticks_per_bar) + 1;
    const int64_t rem = safe_tick % ticks_per_bar;
    const int64_t beat = (rem / kPPQ) + 1;
    const int64_t t = rem % kPPQ;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%03lld:%02lld:%03lld",
                  static_cast<long long>(bar),
                  static_cast<long long>(beat),
                  static_cast<long long>(t));
    return std::string(buf);
}

}  // namespace midiseq
