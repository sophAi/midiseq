#pragma once

#include "midiseq/Types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace midiseq {

// Zero-allocation 16x128 active note reference counter to prevent hanging notes.
class ActiveNoteTracker {
public:
    ActiveNoteTracker() { clear(); }

    void onNoteOn(uint8_t ch, uint8_t pitch) noexcept;

    // Decrements refcount if > 0. Returns true iff refcount reached 0.
    bool onNoteOff(uint8_t ch, uint8_t pitch) noexcept;

    bool isActive(uint8_t ch, uint8_t pitch) const noexcept;
    uint8_t count(uint8_t ch, uint8_t pitch) const noexcept;
    size_t totalActive() const noexcept;
    uint16_t activeChannelMask() const noexcept;

    void clear() noexcept;

    template <typename EmitFn>
    void flushChannel(uint8_t ch, EmitFn&& emit_fn) {
        if (ch >= kNumChannels) {
            return;
        }
        auto& row = counts_[ch];
        for (size_t pitch = 0; pitch < kNumNotes; ++pitch) {
            if (row[pitch] > 0) {
                row[pitch] = 0;
                emit_fn(MidiMessage::noteOff(ch, static_cast<uint8_t>(pitch), 0));
            }
        }
        recomputeChannelStats(ch);
    }

    template <typename EmitFn>
    void flushAll(EmitFn&& emit_fn) {
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            flushChannel(ch, emit_fn);
        }
    }

    template <typename EmitFn>
    static void sendAllNotesOffCC(EmitFn&& emit_fn) {
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            emit_fn(MidiMessage::cc(ch, 64, 0));   // Sustain Pedal off
            emit_fn(MidiMessage::cc(ch, 123, 0));  // All Notes Off
            emit_fn(MidiMessage::pitchBend(ch, 0)); // Pitch Bend center reset
        }
    }

private:
    void recomputeChannelStats(uint8_t ch) noexcept;

    std::array<std::array<uint8_t, kNumNotes>, kNumChannels> counts_{};
    std::array<uint16_t, kNumChannels> channel_active_sum_{};
    size_t total_active_ = 0;
    uint16_t channel_mask_ = 0;
};

}  // namespace midiseq
