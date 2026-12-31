#pragma once

#include "midiseq/ActiveNoteTracker.hpp"
#include "midiseq/AlsaMidiBackend.hpp"
#include "midiseq/AudioMetronome.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/Pattern.hpp"
#include "midiseq/SpscRingBuffer.hpp"
#include "midiseq/Types.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace midiseq {

enum class MetronomeMode : uint8_t {
    Off = 0,
    Audio = 1,
    MidiCh10HiHat = 2
};

class SequencerEngine {
public:
    static constexpr int kDefaultMetronomeVolumePct = 75;
    static constexpr int kDefaultCountInBars = 1;
    static constexpr uint8_t kMetronomeMidiChannel = 9;   // MIDI Ch 10 (0-based)
    static constexpr uint8_t kMetronomeHiHatPitch = 42;   // GM Closed Hi-Hat (Option 1)
    static constexpr uint8_t kMetronomeAccentBaseVel = 120;
    static constexpr uint8_t kMetronomeNormalBaseVel = 80;
    static constexpr Tick kMetronomeGateTicks = 60;

    explicit SequencerEngine(IMidiBackend& backend);
    ~SequencerEngine();

    SequencerEngine(const SequencerEngine&) = delete;
    SequencerEngine& operator=(const SequencerEngine&) = delete;

    bool startThread();
    void stopThread();
    bool isRunning() const noexcept { return thread_running_.load(std::memory_order_acquire); }

    // Route UI preview / audition MIDI messages to the RT thread via lock-free SPSC queue.
    bool enqueueImmediateMidi(const MidiMessage& msg) noexcept {
        return immediate_midi_queue_.push(msg);
    }

    // Thread-safe compilation and atomic snapshot swap (no RT mutex).
    void setSequence(const SequenceData& seq);

    // Live MIDI-In processor chain (Chord/Arp/ScaleQuantizer, etc.).
    // Safe to call from UI/CLI thread; swapped atomically to RT thread.
    void setLiveProcessorChain(std::unique_ptr<ProcessorChain> chain);
    void setLiveInputEnabled(bool enabled) noexcept {
        live_input_enabled_.store(enabled, std::memory_order_relaxed);
    }
    bool liveInputEnabled() const noexcept {
        return live_input_enabled_.load(std::memory_order_relaxed);
    }

    void setSongKeyScale(uint8_t root_key, ScaleType scale) noexcept {
        song_root_key_.store(static_cast<uint8_t>(root_key % 12), std::memory_order_relaxed);
        song_scale_.store(static_cast<uint8_t>(scale), std::memory_order_relaxed);
    }

    // Lock-free transport commands.
    void play();
    void stop();
    void panic();
    void setPosition(Tick tick);

    void setBpm(double bpm);
    double bpm() const noexcept { return bpm_.load(std::memory_order_relaxed); }
    double effectiveBpm() const noexcept { return effective_bpm_.load(std::memory_order_relaxed); }

    void setSendMidiClock(bool enabled) noexcept {
        send_midi_clock_.store(enabled, std::memory_order_relaxed);
    }
    bool sendMidiClock() const noexcept {
        return send_midi_clock_.load(std::memory_order_relaxed);
    }

    void setMidiThru(bool enabled) noexcept {
        midi_thru_.store(enabled, std::memory_order_relaxed);
    }
    bool midiThru() const noexcept {
        return midi_thru_.load(std::memory_order_relaxed);
    }

    // Rec-Live-gated Metronome controls (Off / Audio / MIDI Ch10 Closed Hi-Hat)
    void setMetronomeMode(MetronomeMode mode) noexcept {
        metronome_mode_.store(static_cast<uint8_t>(mode), std::memory_order_relaxed);
        audio_metronome_.setKeepAlive(
            metronome_live_rec_active_.load(std::memory_order_relaxed) &&
            mode == MetronomeMode::Audio);
    }
    MetronomeMode metronomeMode() const noexcept {
        return static_cast<MetronomeMode>(metronome_mode_.load(std::memory_order_relaxed));
    }

    void setMetronomeVolumePercent(int pct) noexcept;
    int metronomeVolumePercent() const noexcept {
        return metronome_volume_pct_.load(std::memory_order_relaxed);
    }

    void setLiveRecordingActive(bool active) noexcept {
        metronome_live_rec_active_.store(active, std::memory_order_relaxed);
        audio_metronome_.setKeepAlive(
            active && metronomeMode() == MetronomeMode::Audio);
    }
    bool isLiveRecordingActive() const noexcept {
        return metronome_live_rec_active_.load(std::memory_order_relaxed);
    }
    bool metronomeKeepAlive() const noexcept {
        return audio_metronome_.keepAlive();
    }

    // Rec (Live) pre-roll Count-In (0 = Off, 1 = 1 Bar, 2 = 2 Bars; requires Metronome != Off)
    void setCountInBars(int bars) noexcept {
        count_in_bars_.store(std::clamp(bars, 0, 2), std::memory_order_relaxed);
    }
    int countInBars() const noexcept {
        return count_in_bars_.load(std::memory_order_relaxed);
    }
    bool isCountingIn() const noexcept {
        return is_counting_in_.load(std::memory_order_acquire);
    }
    Tick countInElapsedTicks() const noexcept {
        return count_in_elapsed_ticks_.load(std::memory_order_acquire);
    }
    Tick countInTotalTicks() const noexcept {
        return count_in_total_ticks_.load(std::memory_order_acquire);
    }

    void setAudioMetronomeOutputEnabled(bool enabled) noexcept {
        audio_metronome_.setAudioOutputEnabled(enabled);
    }
    uint64_t metronomeAudioClickCount() const noexcept {
        return audio_metronome_.clickCount();
    }
    uint64_t metronomeAudioAccentCount() const noexcept {
        return audio_metronome_.accentCount();
    }
    int metronomeLastAudioVolumePct() const noexcept {
        return audio_metronome_.lastVolumePercent();
    }
    void resetMetronomeTelemetry() noexcept {
        audio_metronome_.resetTelemetry();
    }

    // RT loop range [start_tick, end_tick) when looping playback.
    void setLoopRange(bool enabled, Tick start_tick, Tick end_tick) noexcept;
    bool loopRangeEnabled() const noexcept {
        return loop_range_enabled_.load(std::memory_order_relaxed);
    }

    // Optional live monitoring channel for incoming MIDI keyboard (-1 = off, 0..15).
    void setRecordMonitorChannel(int channel) noexcept {
        record_monitor_channel_.store((channel >= 0 && channel < kNumChannels) ? channel : -1,
                                      std::memory_order_relaxed);
    }
    int recordMonitorChannel() const noexcept {
        return record_monitor_channel_.load(std::memory_order_relaxed);
    }

    bool popRecordedMidiIn(TimedMidiMessage& out) noexcept {
        return midi_in_record_queue_.pop(out);
    }

    void setChannelMute(uint8_t ch, bool muted) noexcept;
    bool isChannelMuted(uint8_t ch) const noexcept;

    void setChannelSolo(uint8_t ch, bool soloed) noexcept;
    bool isChannelSoloed(uint8_t ch) const noexcept;

    bool isPlaying() const noexcept { return is_playing_.load(std::memory_order_acquire); }
    Tick currentTick() const noexcept { return current_tick_.load(std::memory_order_acquire); }
    uint16_t activeChannelMask() const noexcept {
        return active_channel_mask_.load(std::memory_order_relaxed);
    }
    size_t activeNoteCount() const noexcept {
        return active_note_count_.load(std::memory_order_relaxed);
    }
    bool rtPriorityAcquired() const noexcept {
        return rt_priority_acquired_.load(std::memory_order_relaxed);
    }

    bool popMidiInMessage(MidiMessage& out) noexcept {
        return midi_in_monitor_queue_.pop(out);
    }

private:
    enum class CommandType : uint8_t { Play, Stop, Panic, SetTick, SetLoopRange };

    struct EngineCommand {
        CommandType type = CommandType::Stop;
        Tick tick = 0;
        Tick end_tick = 0;
        bool flag = false;
    };

    void threadLoop();
    void tryEnableRealtimePriority();
    ProcessorContext buildProcessorContext(Tick tick) const noexcept;
    void processCommands(bool& playing,
                         Tick& tick,
                         double& tick_frac,
                         Tick& next_clock_tick,
                         size_t& event_cursor,
                         const CompiledPlaybackBuffer* snapshot,
                         ProcessorChain* live_chain,
                         Tick live_tick,
                         std::vector<TimedMidiMessage>& live_out_buf,
                         bool& rt_loop_enabled,
                         Tick& rt_loop_start,
                         Tick& rt_loop_end);
    void drainImmediateMidi();
    void retryFailedOffs();
    void pollMidiIn(ProcessorChain* live_chain,
                    Tick live_tick,
                    Tick song_tick,
                    const ProcessorContext& ctx,
                    std::vector<TimedMidiMessage>& live_out_buf);
    void handleMuteTransitions(uint16_t effective_mute_mask);
    void dispatchRange(const CompiledPlaybackBuffer* snapshot,
                       Tick from_tick,
                       Tick to_tick,
                       size_t& event_cursor,
                       uint16_t effective_mute_mask);
    void emitMessage(const MidiMessage& msg, bool bypass_mute = false, bool is_live = false);
    void chaseControllersAtTick(const CompiledPlaybackBuffer* snapshot,
                                Tick target_tick,
                                bool inclusive);
    void flushAllActiveNotes();
    void flushAllLiveNotes();
    void triggerMetronomeBeat(bool accent, Tick clock_elapsed_ticks);
    void dispatchMetronomeRange(Tick from_tick, Tick to_tick, Tick clock_elapsed_ticks);
    void flushPendingMetronomeNoteOff();
    void updateTelemetry() noexcept;
    size_t findCursor(const CompiledPlaybackBuffer* snapshot, Tick tick) const noexcept;
    uint16_t computeEffectiveMuteMask() const noexcept;

    IMidiBackend& backend_;

    std::thread thread_;
    std::atomic<bool> thread_running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> rt_priority_acquired_{false};

    // Transport / parameters
    std::atomic<double> bpm_{120.0};
    std::atomic<double> effective_bpm_{120.0};
    std::atomic<bool> send_midi_clock_{false};
    std::atomic<bool> midi_thru_{true};
    std::atomic<bool> live_input_enabled_{true};
    std::atomic<uint8_t> metronome_mode_{static_cast<uint8_t>(MetronomeMode::Audio)};
    std::atomic<int> metronome_volume_pct_{kDefaultMetronomeVolumePct};
    std::atomic<bool> metronome_live_rec_active_{false};
    std::atomic<int> count_in_bars_{kDefaultCountInBars};
    std::atomic<bool> loop_range_enabled_{false};
    std::atomic<Tick> loop_start_tick_{0};
    std::atomic<Tick> loop_end_tick_{0};
    std::atomic<int> record_monitor_channel_{-1};
    std::atomic<uint8_t> song_root_key_{0};
    std::atomic<uint8_t> song_scale_{static_cast<uint8_t>(ScaleType::Major)};
    std::atomic<uint16_t> mute_mask_{0};
    std::atomic<uint16_t> solo_mask_{0};

    // Telemetry
    std::atomic<bool> is_playing_{false};
    std::atomic<bool> is_counting_in_{false};
    std::atomic<Tick> count_in_elapsed_ticks_{0};
    std::atomic<Tick> count_in_total_ticks_{0};
    std::atomic<Tick> current_tick_{0};
    std::atomic<uint16_t> active_channel_mask_{0};
    std::atomic<size_t> active_note_count_{0};

    // Lock-free queues
    SpscRingBuffer<EngineCommand, 128> cmd_queue_;
    SpscRingBuffer<MidiMessage, 256> immediate_midi_queue_;
    SpscRingBuffer<MidiMessage, 256> midi_in_monitor_queue_;
    SpscRingBuffer<TimedMidiMessage, 512> midi_in_record_queue_;

    // Snapshot ownership (writer mutex never touched by RT thread)
    std::mutex snapshot_mutex_;
    std::deque<std::unique_ptr<CompiledPlaybackBuffer>> owned_snapshots_;
    std::atomic<const CompiledPlaybackBuffer*> latest_snapshot_{nullptr};
    std::atomic<const CompiledPlaybackBuffer*> active_snapshot_in_rt_{nullptr};

    // Live MIDI-In ProcessorChain ownership (writer mutex never touched by RT thread)
    std::mutex live_chain_mutex_;
    std::deque<std::unique_ptr<ProcessorChain>> owned_live_chains_;
    std::atomic<ProcessorChain*> latest_live_chain_{nullptr};
    std::atomic<ProcessorChain*> active_live_chain_in_rt_{nullptr};

    // RT-only state
    ActiveNoteTracker tracker_;       // Sequenced playback notes (flushed on Stop/Swap/Loop)
    ActiveNoteTracker live_tracker_;  // Live MIDI IN / Thru notes (only flushed on Panic/Shutdown)
    std::array<std::array<int8_t, kNumNotes>, kNumChannels> live_in_ch_map_{};
    std::vector<MidiMessage> failed_offs_;
    uint16_t last_effective_mute_mask_ = 0;
    uint16_t pitch_bend_dirty_mask_ = 0;
    uint16_t sustain_dirty_mask_ = 0;
    bool output_dirty_ = false;
    bool last_live_input_enabled_ = true;
    bool last_midi_thru_ = true;
    bool met_just_started_ = false;
    bool met_note_pending_ = false;
    Tick met_note_off_elapsed_ = 0;
    bool counting_in_ = false;
    Tick count_in_elapsed_ = 0;
    Tick count_in_total_ = 0;

    AudioMetronome audio_metronome_;
};

}  // namespace midiseq
