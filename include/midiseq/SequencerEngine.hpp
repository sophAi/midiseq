#pragma once

#include "midiseq/ActiveNoteTracker.hpp"
#include "midiseq/AlsaMidiBackend.hpp"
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

class SequencerEngine {
public:
    explicit SequencerEngine(IMidiBackend& backend);
    ~SequencerEngine();

    SequencerEngine(const SequencerEngine&) = delete;
    SequencerEngine& operator=(const SequencerEngine&) = delete;

    bool startThread();
    void stopThread();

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
    enum class CommandType : uint8_t { Play, Stop, Panic, SetTick };

    struct EngineCommand {
        CommandType type = CommandType::Stop;
        Tick tick = 0;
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
                         std::vector<TimedMidiMessage>& live_out_buf);
    void pollMidiIn(ProcessorChain* live_chain,
                    Tick live_tick,
                    const ProcessorContext& ctx,
                    std::vector<TimedMidiMessage>& live_out_buf);
    void handleMuteTransitions(uint16_t effective_mute_mask);
    void dispatchRange(const CompiledPlaybackBuffer* snapshot,
                       Tick from_tick,
                       Tick to_tick,
                       size_t& event_cursor,
                       uint16_t effective_mute_mask);
    void emitMessage(const MidiMessage& msg, bool bypass_mute = false);
    void flushAllActiveNotes();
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
    std::atomic<bool> send_midi_clock_{true};
    std::atomic<bool> midi_thru_{false};
    std::atomic<bool> live_input_enabled_{true};
    std::atomic<uint8_t> song_root_key_{0};
    std::atomic<uint8_t> song_scale_{static_cast<uint8_t>(ScaleType::Major)};
    std::atomic<uint16_t> mute_mask_{0};
    std::atomic<uint16_t> solo_mask_{0};

    // Telemetry
    std::atomic<bool> is_playing_{false};
    std::atomic<Tick> current_tick_{0};
    std::atomic<uint16_t> active_channel_mask_{0};
    std::atomic<size_t> active_note_count_{0};

    // Lock-free queues
    SpscRingBuffer<EngineCommand, 128> cmd_queue_;
    SpscRingBuffer<MidiMessage, 256> midi_in_monitor_queue_;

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
    ActiveNoteTracker tracker_;
    uint16_t last_effective_mute_mask_ = 0;
    bool output_dirty_ = false;
};

}  // namespace midiseq
