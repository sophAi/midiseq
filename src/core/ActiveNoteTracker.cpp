#include "midiseq/ActiveNoteTracker.hpp"

#include <limits>

namespace midiseq {

void ActiveNoteTracker::onNoteOn(uint8_t ch, uint8_t pitch) noexcept {
    if (ch >= kNumChannels || pitch >= kNumNotes) {
        return;
    }
    auto& cell = counts_[ch][pitch];
    if (cell == 0) {
        ++channel_active_sum_[ch];
        ++total_active_;
        channel_mask_ |= static_cast<uint16_t>(1u << ch);
    }
    if (cell < std::numeric_limits<uint8_t>::max()) {
        ++cell;
    }
}

bool ActiveNoteTracker::onNoteOff(uint8_t ch, uint8_t pitch) noexcept {
    if (ch >= kNumChannels || pitch >= kNumNotes) {
        return false;
    }
    auto& cell = counts_[ch][pitch];
    if (cell == 0) {
        return false;
    }
    --cell;
    if (cell == 0) {
        if (channel_active_sum_[ch] > 0) {
            --channel_active_sum_[ch];
        }
        if (total_active_ > 0) {
            --total_active_;
        }
        if (channel_active_sum_[ch] == 0) {
            channel_mask_ &= static_cast<uint16_t>(~(1u << ch));
        }
        return true;
    }
    return false;
}

bool ActiveNoteTracker::isActive(uint8_t ch, uint8_t pitch) const noexcept {
    return count(ch, pitch) > 0;
}

uint8_t ActiveNoteTracker::count(uint8_t ch, uint8_t pitch) const noexcept {
    if (ch >= kNumChannels || pitch >= kNumNotes) {
        return 0;
    }
    return counts_[ch][pitch];
}

size_t ActiveNoteTracker::totalActive() const noexcept {
    return total_active_;
}

uint16_t ActiveNoteTracker::activeChannelMask() const noexcept {
    return channel_mask_;
}

void ActiveNoteTracker::clear() noexcept {
    for (auto& row : counts_) {
        row.fill(0);
    }
    channel_active_sum_.fill(0);
    total_active_ = 0;
    channel_mask_ = 0;
}

void ActiveNoteTracker::recomputeChannelStats(uint8_t ch) noexcept {
    if (ch >= kNumChannels) {
        return;
    }
    uint16_t new_sum = 0;
    for (uint8_t c : counts_[ch]) {
        if (c > 0) {
            ++new_sum;
        }
    }
    const uint16_t old_sum = channel_active_sum_[ch];
    channel_active_sum_[ch] = new_sum;
    total_active_ = (total_active_ >= old_sum) ? (total_active_ - old_sum + new_sum) : new_sum;
    if (new_sum > 0) {
        channel_mask_ |= static_cast<uint16_t>(1u << ch);
    } else {
        channel_mask_ &= static_cast<uint16_t>(~(1u << ch));
    }
}

}  // namespace midiseq
