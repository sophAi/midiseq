#pragma once

#include "midiseq/SpscRingBuffer.hpp"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace midiseq {

// Lock-free ALSA PCM synthesized metronome click generator.
// The RT sequencer thread only calls trigger(), which increments telemetry atomics,
// pushes a tiny event into an SPSC ring buffer, and writes to a non-blocking eventfd.
// All ALSA PCM opening, mixing, and writing happen on a dedicated worker thread.
class AudioMetronome {
public:
    AudioMetronome();
    ~AudioMetronome();

    AudioMetronome(const AudioMetronome&) = delete;
    AudioMetronome& operator=(const AudioMetronome&) = delete;

    void start();
    void stop();

    // Disable/enable actual ALSA PCM output (telemetry still updates on trigger).
    void setAudioOutputEnabled(bool enabled) noexcept {
        audio_output_enabled_.store(enabled, std::memory_order_relaxed);
    }
    bool audioOutputEnabled() const noexcept {
        return audio_output_enabled_.load(std::memory_order_relaxed);
    }

    // Keep ALSA PCM open while armed for live recording so intermittent takes
    // do not repeatedly open/close the device and churn the PipeWire graph.
    void setKeepAlive(bool keep_alive) noexcept {
        if (keep_alive_.exchange(keep_alive, std::memory_order_acq_rel) != keep_alive) {
            wakeWorker();
        }
    }
    bool keepAlive() const noexcept {
        return keep_alive_.load(std::memory_order_acquire);
    }

    // Safe to call from the RT sequencer thread (strictly lock-free, non-blocking).
    void trigger(bool accent, int volume_pct) noexcept;

    // Telemetry for tests & diagnostics.
    uint64_t clickCount() const noexcept { return click_count_.load(std::memory_order_relaxed); }
    uint64_t accentCount() const noexcept { return accent_count_.load(std::memory_order_relaxed); }
    int lastVolumePercent() const noexcept { return last_volume_pct_.load(std::memory_order_relaxed); }
    void resetTelemetry() noexcept {
        click_count_.store(0, std::memory_order_relaxed);
        accent_count_.store(0, std::memory_order_relaxed);
        last_volume_pct_.store(0, std::memory_order_relaxed);
    }

private:
    struct ClickEvent {
        bool accent = false;
        uint8_t volume_pct = 0;
    };

    void workerLoop();
    void wakeWorker() noexcept;

    static constexpr unsigned int kSampleRate = 48000;
    static constexpr size_t kClickFrames = 1056;  // 22 ms @ 48 kHz
    static constexpr size_t kChunkFrames = 256;
    static constexpr int kIdleCloseTimeoutMs = 15000;

    std::vector<float> accent_wave_;
    std::vector<float> normal_wave_;

    int event_fd_ = -1;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> audio_output_enabled_{true};
    std::atomic<bool> keep_alive_{false};

    SpscRingBuffer<ClickEvent, 32> event_queue_;

    std::atomic<uint64_t> click_count_{0};
    std::atomic<uint64_t> accent_count_{0};
    std::atomic<int> last_volume_pct_{0};
};

}  // namespace midiseq
