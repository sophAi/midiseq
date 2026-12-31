#include "midiseq/AudioMetronome.hpp"

#include <alsa/asoundlib.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace midiseq {

namespace {

constexpr double kTwoPi = 6.28318530717958647692;

std::vector<float> synthesizeClick(unsigned int sample_rate,
                                   size_t frames,
                                   double f0_hz,
                                   double h2_ratio,
                                   double decay_sec,
                                   double peak) {
    std::vector<float> wave(frames, 0.0f);
    constexpr double kAttackSec = 0.0008;
    for (size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sample_rate);
        double env = 1.0;
        if (t < kAttackSec) {
            env = t / kAttackSec;
        } else {
            env = std::exp(-(t - kAttackSec) / decay_sec);
        }
        const double sig = std::sin(kTwoPi * f0_hz * t) +
                           h2_ratio * std::sin(kTwoPi * (2.0 * f0_hz) * t);
        const double norm = 1.0 + h2_ratio;
        wave[i] = static_cast<float>((sig / norm) * env * peak);
    }
    return wave;
}

bool shouldDisableAudioByEnv() {
    if (const char* qpa = std::getenv("QT_QPA_PLATFORM")) {
        if (std::strcmp(qpa, "offscreen") == 0) {
            return true;
        }
    }
    if (const char* dis = std::getenv("MIDISEQ_DISABLE_AUDIO_METRONOME")) {
        if (std::strcmp(dis, "1") == 0) {
            return true;
        }
    }
    return false;
}

struct ActiveVoice {
    bool active = false;
    bool accent = false;
    size_t pos = 0;
    float gain = 0.0f;
};

void closePcm(snd_pcm_t*& pcm) noexcept {
    if (pcm) {
        snd_pcm_drop(pcm);
        snd_pcm_close(pcm);
        pcm = nullptr;
    }
}

}  // namespace

AudioMetronome::AudioMetronome()
    : accent_wave_(synthesizeClick(kSampleRate, kClickFrames, 1568.0, 0.22, 0.0045, 0.85)),
      normal_wave_(synthesizeClick(kSampleRate, kClickFrames, 1047.0, 0.18, 0.0038, 0.72)),
      audio_output_enabled_(!shouldDisableAudioByEnv()) {
    event_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
}

AudioMetronome::~AudioMetronome() {
    stop();
    if (event_fd_ >= 0) {
        ::close(event_fd_);
        event_fd_ = -1;
    }
}

void AudioMetronome::start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    stop_requested_.store(false, std::memory_order_release);
    worker_ = std::thread([this] { workerLoop(); });
}

void AudioMetronome::stop() {
    if (!running_.load(std::memory_order_acquire)) {
        return;
    }
    stop_requested_.store(true, std::memory_order_release);
    wakeWorker();
    if (worker_.joinable()) {
        worker_.join();
    }
    running_.store(false, std::memory_order_release);
}

void AudioMetronome::wakeWorker() noexcept {
    if (event_fd_ < 0) {
        return;
    }
    const uint64_t one = 1;
    const ssize_t ignored = ::write(event_fd_, &one, sizeof(one));
    (void)ignored;
}

void AudioMetronome::trigger(bool accent, int volume_pct) noexcept {
    const int clamped = std::clamp(volume_pct, 0, 100);
    if (clamped <= 0) {
        return;
    }
    click_count_.fetch_add(1, std::memory_order_relaxed);
    if (accent) {
        accent_count_.fetch_add(1, std::memory_order_relaxed);
    }
    last_volume_pct_.store(clamped, std::memory_order_relaxed);

    if (!audio_output_enabled_.load(std::memory_order_relaxed)) {
        return;
    }
    event_queue_.push(ClickEvent{accent, static_cast<uint8_t>(clamped)});
    wakeWorker();
}

void AudioMetronome::workerLoop() {
    snd_pcm_t* pcm = nullptr;
    std::array<ActiveVoice, 4> voices{};
    std::array<int16_t, kChunkFrames * 2> mix_buf{};
    std::chrono::steady_clock::time_point retry_after = std::chrono::steady_clock::time_point::min();

    auto drainQueueIntoVoices = [&]() {
        ClickEvent ev;
        while (event_queue_.pop(ev)) {
            if (!audio_output_enabled_.load(std::memory_order_relaxed)) {
                continue;
            }
            const float gain = std::pow(static_cast<float>(ev.volume_pct) / 100.0f, 1.4f);
            size_t slot = 0;
            bool found_free = false;
            for (size_t i = 0; i < voices.size(); ++i) {
                if (!voices[i].active) {
                    slot = i;
                    found_free = true;
                    break;
                }
            }
            if (!found_free) {
                // Steal the oldest voice (largest playback position).
                for (size_t i = 1; i < voices.size(); ++i) {
                    if (voices[i].pos > voices[slot].pos) {
                        slot = i;
                    }
                }
            }
            voices[slot] = ActiveVoice{true, ev.accent, 0, gain};
        }
    };

    auto anyVoiceActive = [&]() -> bool {
        for (const auto& v : voices) {
            if (v.active) return true;
        }
        return false;
    };

    auto writeChunk = [&](const int16_t* data, size_t frames) -> bool {
        if (!pcm) {
            return false;
        }
        size_t offset = 0;
        while (offset < frames && !stop_requested_.load(std::memory_order_acquire)) {
            snd_pcm_sframes_t written = snd_pcm_writei(
                pcm, data + offset * 2, static_cast<snd_pcm_uframes_t>(frames - offset));
            if (written < 0) {
                const int err = snd_pcm_recover(pcm, static_cast<int>(written), 1);
                if (err < 0) {
                    closePcm(pcm);
                    retry_after = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    return false;
                }
            } else {
                offset += static_cast<size_t>(written);
            }
        }
        return true;
    };

    while (!stop_requested_.load(std::memory_order_acquire)) {
        if (event_fd_ < 0) {
            break;
        }
        pollfd pfd{};
        pfd.fd = event_fd_;
        pfd.events = POLLIN;
        const bool keep = keep_alive_.load(std::memory_order_acquire);
        const int timeout_ms = (pcm != nullptr) ? (keep ? -1 : kIdleCloseTimeoutMs) : -1;
        const int pr = ::poll(&pfd, 1, timeout_ms);
        if (stop_requested_.load(std::memory_order_acquire)) {
            break;
        }
        if (pr == 0) {
            // Idle timeout with PCM open -> release device cleanly if not kept alive.
            if (!keep_alive_.load(std::memory_order_acquire)) {
                closePcm(pcm);
            }
            continue;
        }
        if (pr < 0) {
            continue;
        }
        uint64_t val = 0;
        while (::read(event_fd_, &val, sizeof(val)) > 0) {
        }

        drainQueueIntoVoices();
        if (!audio_output_enabled_.load(std::memory_order_relaxed)) {
            for (auto& v : voices) v.active = false;
            if (pcm != nullptr) {
                closePcm(pcm);
            }
            continue;
        }
        if (!anyVoiceActive()) {
            for (auto& v : voices) v.active = false;
            continue;
        }

        if (!pcm) {
            const auto now = std::chrono::steady_clock::now();
            if (now < retry_after) {
                for (auto& v : voices) v.active = false;
                continue;
            }
            if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0) {
                pcm = nullptr;
                retry_after = now + std::chrono::seconds(2);
                for (auto& v : voices) v.active = false;
                continue;
            }
            if (snd_pcm_set_params(pcm,
                                   SND_PCM_FORMAT_S16_LE,
                                   SND_PCM_ACCESS_RW_INTERLEAVED,
                                   2,
                                   kSampleRate,
                                   1,
                                   20000) < 0) {
                closePcm(pcm);
                retry_after = now + std::chrono::seconds(2);
                for (auto& v : voices) v.active = false;
                continue;
            }
        }

        int silent_tail_chunks = 2;
        while (!stop_requested_.load(std::memory_order_acquire) && pcm != nullptr) {
            drainQueueIntoVoices();
            if (!audio_output_enabled_.load(std::memory_order_relaxed)) {
                for (auto& v : voices) v.active = false;
                break;
            }

            if (anyVoiceActive()) {
                silent_tail_chunks = 2;
                for (size_t i = 0; i < kChunkFrames; ++i) {
                    float sample = 0.0f;
                    for (auto& v : voices) {
                        if (!v.active) continue;
                        const auto& wave = v.accent ? accent_wave_ : normal_wave_;
                        if (v.pos < wave.size()) {
                            sample += wave[v.pos++] * v.gain;
                        }
                        if (v.pos >= wave.size()) {
                            v.active = false;
                        }
                    }
                    const float clamped = std::clamp(sample, -1.0f, 1.0f);
                    const auto s16 = static_cast<int16_t>(std::lround(clamped * 32767.0f));
                    mix_buf[i * 2] = s16;
                    mix_buf[i * 2 + 1] = s16;
                }
                if (!writeChunk(mix_buf.data(), kChunkFrames)) {
                    for (auto& v : voices) v.active = false;
                    break;
                }
            } else if (silent_tail_chunks > 0) {
                mix_buf.fill(0);
                if (!writeChunk(mix_buf.data(), kChunkFrames)) {
                    break;
                }
                --silent_tail_chunks;
            } else {
                break;
            }
        }
    }

    closePcm(pcm);
}

}  // namespace midiseq
