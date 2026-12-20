#include "midiseq/SequencerEngine.hpp"

#include <pthread.h>
#include <sched.h>
#include <time.h>

#include <algorithm>
#include <cerrno>
#include <cmath>

namespace midiseq {

namespace {

constexpr int64_t kNsPerSec = 1'000'000'000LL;
constexpr int64_t kLoopPeriodNs = 1'000'000LL;  // 1 ms RT tick slice

void addNanoseconds(timespec& ts, int64_t ns) noexcept {
    ts.tv_nsec += ns;
    while (ts.tv_nsec >= kNsPerSec) {
        ts.tv_nsec -= kNsPerSec;
        ts.tv_sec += 1;
    }
    while (ts.tv_nsec < 0) {
        ts.tv_nsec += kNsPerSec;
        ts.tv_sec -= 1;
    }
}

int64_t diffNanoseconds(const timespec& a, const timespec& b) noexcept {
    return (static_cast<int64_t>(a.tv_sec) - static_cast<int64_t>(b.tv_sec)) * kNsPerSec +
           (static_cast<int64_t>(a.tv_nsec) - static_cast<int64_t>(b.tv_nsec));
}

}  // namespace

SequencerEngine::SequencerEngine(IMidiBackend& backend) : backend_(backend) {}

SequencerEngine::~SequencerEngine() {
    stopThread();
}

bool SequencerEngine::startThread() {
    bool expected = false;
    if (!thread_running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return true;  // Already running
    }
    stop_requested_.store(false, std::memory_order_release);
    rt_priority_acquired_.store(false, std::memory_order_release);
    thread_ = std::thread([this] { threadLoop(); });
    return true;
}

void SequencerEngine::stopThread() {
    if (!thread_running_.load(std::memory_order_acquire)) {
        return;
    }
    stop_requested_.store(true, std::memory_order_release);
    if (thread_.joinable()) {
        thread_.join();
    }
    thread_running_.store(false, std::memory_order_release);
    is_playing_.store(false, std::memory_order_release);
    updateTelemetry();
}

void SequencerEngine::setSequence(const SequenceData& seq) {
    auto compiled = std::make_unique<CompiledPlaybackBuffer>(CompiledPlaybackBuffer::compile(seq));
    const CompiledPlaybackBuffer* raw_ptr = compiled.get();

    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    if (!thread_running_.load(std::memory_order_acquire)) {
        owned_snapshots_.clear();
    } else {
        while (owned_snapshots_.size() > 3) {
            const auto* candidate = owned_snapshots_.front().get();
            if (candidate != active_snapshot_in_rt_.load(std::memory_order_acquire) &&
                candidate != latest_snapshot_.load(std::memory_order_acquire)) {
                owned_snapshots_.pop_front();
            } else {
                break;
            }
        }
    }

    owned_snapshots_.push_back(std::move(compiled));
    latest_snapshot_.store(raw_ptr, std::memory_order_release);
}

void SequencerEngine::setLiveProcessorChain(std::unique_ptr<ProcessorChain> chain) {
    ProcessorChain* raw_ptr = chain.get();

    std::lock_guard<std::mutex> lock(live_chain_mutex_);
    if (!thread_running_.load(std::memory_order_acquire)) {
        owned_live_chains_.clear();
    } else {
        while (owned_live_chains_.size() > 3) {
            const auto* candidate = owned_live_chains_.front().get();
            if (candidate != active_live_chain_in_rt_.load(std::memory_order_acquire) &&
                candidate != latest_live_chain_.load(std::memory_order_acquire)) {
                owned_live_chains_.pop_front();
            } else {
                break;
            }
        }
    }

    if (chain) {
        owned_live_chains_.push_back(std::move(chain));
    }
    latest_live_chain_.store(raw_ptr, std::memory_order_release);
}

ProcessorContext SequencerEngine::buildProcessorContext(Tick tick) const noexcept {
    ProcessorContext ctx;
    ctx.bpm = bpm_.load(std::memory_order_relaxed);
    ctx.current_tick = tick;
    ctx.root_key = song_root_key_.load(std::memory_order_relaxed);
    ctx.scale = static_cast<ScaleType>(song_scale_.load(std::memory_order_relaxed));
    return ctx;
}

void SequencerEngine::play() {
    cmd_queue_.push({CommandType::Play, 0});
}

void SequencerEngine::stop() {
    cmd_queue_.push({CommandType::Stop, 0});
}

void SequencerEngine::panic() {
    cmd_queue_.push({CommandType::Panic, 0});
}

void SequencerEngine::setPosition(Tick tick) {
    cmd_queue_.push({CommandType::SetTick, std::max<Tick>(0, tick)});
}

void SequencerEngine::setBpm(double bpm) {
    bpm_.store(std::clamp(bpm, 20.0, 400.0), std::memory_order_relaxed);
}

void SequencerEngine::setChannelMute(uint8_t ch, bool muted) noexcept {
    if (ch >= kNumChannels) {
        return;
    }
    const uint16_t bit = static_cast<uint16_t>(1u << ch);
    if (muted) {
        mute_mask_.fetch_or(bit, std::memory_order_release);
    } else {
        mute_mask_.fetch_and(static_cast<uint16_t>(~bit), std::memory_order_release);
    }
}

bool SequencerEngine::isChannelMuted(uint8_t ch) const noexcept {
    if (ch >= kNumChannels) {
        return false;
    }
    return (mute_mask_.load(std::memory_order_acquire) & (1u << ch)) != 0;
}

void SequencerEngine::setChannelSolo(uint8_t ch, bool soloed) noexcept {
    if (ch >= kNumChannels) {
        return;
    }
    const uint16_t bit = static_cast<uint16_t>(1u << ch);
    if (soloed) {
        solo_mask_.fetch_or(bit, std::memory_order_release);
    } else {
        solo_mask_.fetch_and(static_cast<uint16_t>(~bit), std::memory_order_release);
    }
}

bool SequencerEngine::isChannelSoloed(uint8_t ch) const noexcept {
    if (ch >= kNumChannels) {
        return false;
    }
    return (solo_mask_.load(std::memory_order_acquire) & (1u << ch)) != 0;
}

void SequencerEngine::tryEnableRealtimePriority() {
    sched_param param{};
    param.sched_priority = 50;
    const int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
    rt_priority_acquired_.store(rc == 0, std::memory_order_relaxed);
}

uint16_t SequencerEngine::computeEffectiveMuteMask() const noexcept {
    const uint16_t mute = mute_mask_.load(std::memory_order_acquire);
    const uint16_t solo = solo_mask_.load(std::memory_order_acquire);
    if (solo == 0) {
        return mute;
    }
    // Any channel not soloed is effectively muted; explicit mute also wins.
    return static_cast<uint16_t>(mute | static_cast<uint16_t>(~solo));
}

size_t SequencerEngine::findCursor(const CompiledPlaybackBuffer* snapshot, Tick tick) const noexcept {
    if (!snapshot) {
        return 0;
    }
    const auto& evs = snapshot->events;
    auto it = std::lower_bound(
        evs.begin(), evs.end(), tick,
        [](const ScheduledEvent& ev, Tick t) { return ev.tick < t; });
    return static_cast<size_t>(it - evs.begin());
}

void SequencerEngine::emitMessage(const MidiMessage& msg, bool bypass_mute) {
    if (!bypass_mute) {
        const uint16_t eff_mute = computeEffectiveMuteMask();
        if (msg.type == MidiEventType::NoteOn && ((eff_mute & (1u << msg.channel)) != 0)) {
            return;
        }
    }

    if (msg.type == MidiEventType::NoteOn && msg.data2 > 0) {
        tracker_.onNoteOn(msg.channel, msg.data1);
    } else if (msg.type == MidiEventType::NoteOff ||
               (msg.type == MidiEventType::NoteOn && msg.data2 == 0)) {
        tracker_.onNoteOff(msg.channel, msg.data1);
    }

    if (backend_.sendDirect(msg, false)) {
        output_dirty_ = true;
    }
}

void SequencerEngine::flushAllActiveNotes() {
    tracker_.flushAll([this](const MidiMessage& off) {
        if (backend_.sendDirect(off, false)) {
            output_dirty_ = true;
        }
    });
}

void SequencerEngine::handleMuteTransitions(uint16_t effective_mute_mask) {
    const uint16_t newly_muted = static_cast<uint16_t>(effective_mute_mask & ~last_effective_mute_mask_);
    if (newly_muted != 0) {
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            if ((newly_muted & (1u << ch)) != 0) {
                tracker_.flushChannel(ch, [this](const MidiMessage& off) {
                    if (backend_.sendDirect(off, false)) {
                        output_dirty_ = true;
                    }
                });
            }
        }
    }
    last_effective_mute_mask_ = effective_mute_mask;
}

void SequencerEngine::pollMidiIn(ProcessorChain* live_chain,
                                 Tick live_tick,
                                 const ProcessorContext& ctx,
                                 std::vector<TimedMidiMessage>& live_out_buf) {
    MidiMessage msg;
    const bool thru = midi_thru_.load(std::memory_order_relaxed);
    const bool live_enabled = live_input_enabled_.load(std::memory_order_relaxed);
    while (backend_.pollInput(msg)) {
        midi_in_monitor_queue_.push(msg);
        if (live_chain && live_enabled) {
            live_out_buf.clear();
            live_chain->processInput(msg, live_tick, ctx, live_out_buf);
            for (const auto& tm : live_out_buf) {
                emitMessage(tm.msg, true);
            }
        } else if (thru) {
            emitMessage(msg, true);
        }
    }
}

void SequencerEngine::dispatchRange(const CompiledPlaybackBuffer* snapshot,
                                    Tick from_tick,
                                    Tick to_tick,
                                    size_t& event_cursor,
                                    uint16_t effective_mute_mask) {
    if (!snapshot || to_tick <= from_tick) {
        return;
    }
    const auto& evs = snapshot->events;
    while (event_cursor < evs.size() && evs[event_cursor].tick < to_tick) {
        const auto& se = evs[event_cursor];
        if (se.tick >= from_tick) {
            const bool is_muted = ((effective_mute_mask & (1u << se.msg.channel)) != 0);
            if (se.msg.type == MidiEventType::NoteOff) {
                // Always send NoteOff if tracked active so muting/unmuting stays balanced.
                if (tracker_.isActive(se.msg.channel, se.msg.data1)) {
                    emitMessage(se.msg, true);
                }
            } else if (!is_muted || se.msg.type == MidiEventType::ProgramChange) {
                emitMessage(se.msg, true);
            }
        }
        ++event_cursor;
    }
}

void SequencerEngine::processCommands(bool& playing,
                                      Tick& tick,
                                      double& tick_frac,
                                      Tick& next_clock_tick,
                                      size_t& event_cursor,
                                      const CompiledPlaybackBuffer* snapshot,
                                      ProcessorChain* live_chain,
                                      Tick live_tick,
                                      std::vector<TimedMidiMessage>& live_out_buf) {
    EngineCommand cmd;
    while (cmd_queue_.pop(cmd)) {
        switch (cmd.type) {
            case CommandType::Play: {
                if (!playing) {
                    playing = true;
                    tick_frac = 0.0;
                    next_clock_tick = 0;
                    event_cursor = findCursor(snapshot, tick);
                    if (send_midi_clock_.load(std::memory_order_relaxed)) {
                        emitMessage(MidiMessage::start(), true);
                    }
                    // Immediately dispatch events due at the starting tick on play.
                    const uint16_t eff_mute = computeEffectiveMuteMask();
                    if (snapshot) {
                        dispatchRange(snapshot, tick, tick + 1, event_cursor, eff_mute);
                    }
                    is_playing_.store(true, std::memory_order_release);
                }
                break;
            }
            case CommandType::Stop: {
                if (playing) {
                    playing = false;
                    flushAllActiveNotes();
                    if (send_midi_clock_.load(std::memory_order_relaxed)) {
                        emitMessage(MidiMessage::stop(), true);
                    }
                    is_playing_.store(false, std::memory_order_release);
                } else {
                    flushAllActiveNotes();
                }
                break;
            }
            case CommandType::Panic: {
                playing = false;
                if (live_chain) {
                    live_out_buf.clear();
                    live_chain->reset(live_tick, live_out_buf);
                    for (const auto& tm : live_out_buf) {
                        emitMessage(tm.msg, true);
                    }
                }
                flushAllActiveNotes();
                ActiveNoteTracker::sendAllNotesOffCC([this](const MidiMessage& cc) {
                    if (backend_.sendDirect(cc, false)) {
                        output_dirty_ = true;
                    }
                });
                if (send_midi_clock_.load(std::memory_order_relaxed)) {
                    emitMessage(MidiMessage::stop(), true);
                }
                is_playing_.store(false, std::memory_order_release);
                break;
            }
            case CommandType::SetTick: {
                flushAllActiveNotes();
                tick = std::max<Tick>(0, cmd.tick);
                if (snapshot && snapshot->length_ticks > 0 && snapshot->looping) {
                    tick %= snapshot->length_ticks;
                }
                tick_frac = 0.0;
                event_cursor = findCursor(snapshot, tick);
                current_tick_.store(tick, std::memory_order_release);
                break;
            }
        }
    }
}

void SequencerEngine::updateTelemetry() noexcept {
    active_channel_mask_.store(tracker_.activeChannelMask(), std::memory_order_relaxed);
    active_note_count_.store(tracker_.totalActive(), std::memory_order_relaxed);
}

void SequencerEngine::threadLoop() {
    tryEnableRealtimePriority();

    timespec next_wakeup{};
    clock_gettime(CLOCK_MONOTONIC, &next_wakeup);
    timespec last_time = next_wakeup;

    bool playing = false;
    Tick tick = 0;
    double tick_frac = 0.0;
    Tick live_tick = 0;
    double live_tick_frac = 0.0;
    Tick clock_elapsed_ticks = 0;
    Tick next_clock_tick = 0;
    size_t event_cursor = 0;
    const CompiledPlaybackBuffer* prev_snapshot = nullptr;
    ProcessorChain* prev_live_chain = nullptr;
    std::vector<TimedMidiMessage> live_out_buf;
    live_out_buf.reserve(128);
    last_effective_mute_mask_ = computeEffectiveMuteMask();

    while (!stop_requested_.load(std::memory_order_acquire)) {
        output_dirty_ = false;

        // Publish currently held snapshot before processing.
        const CompiledPlaybackBuffer* snapshot = latest_snapshot_.load(std::memory_order_acquire);
        active_snapshot_in_rt_.store(snapshot, std::memory_order_release);
        if (snapshot != prev_snapshot) {
            if (prev_snapshot != nullptr) {
                flushAllActiveNotes();
            }
            if (snapshot && snapshot->looping && snapshot->length_ticks > 0 && tick >= snapshot->length_ticks) {
                tick %= snapshot->length_ticks;
            }
            event_cursor = findCursor(snapshot, tick);
            prev_snapshot = snapshot;
        }

        // Publish currently held live processor chain before processing.
        ProcessorChain* live_chain = latest_live_chain_.load(std::memory_order_acquire);
        if (live_chain != prev_live_chain) {
            if (prev_live_chain != nullptr) {
                live_out_buf.clear();
                prev_live_chain->reset(live_tick, live_out_buf);
                for (const auto& tm : live_out_buf) {
                    emitMessage(tm.msg, true);
                }
            }
            prev_live_chain = live_chain;
            active_live_chain_in_rt_.store(live_chain, std::memory_order_release);
        }

        const ProcessorContext live_ctx = buildProcessorContext(live_tick);

        // Handle commands, MIDI In, and mute/solo transitions.
        processCommands(playing, tick, tick_frac, next_clock_tick, event_cursor,
                        snapshot, live_chain, live_tick, live_out_buf);
        if (next_clock_tick == 0 && playing && clock_elapsed_ticks > 0) {
            clock_elapsed_ticks = 0;
        }
        pollMidiIn(live_chain, live_tick, live_ctx, live_out_buf);

        const uint16_t effective_mute_mask = computeEffectiveMuteMask();
        handleMuteTransitions(effective_mute_mask);

        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        const int64_t delta_ns = std::clamp<int64_t>(diffNanoseconds(now, last_time), 0, 100'000'000LL);
        last_time = now;

        const double current_bpm = bpm_.load(std::memory_order_relaxed);
        const double delta_ticks_f = nanosecondsToTicks(delta_ns, current_bpm);

        // Advance free-running live tick clock so live arp/strum runs even when transport is stopped.
        live_tick_frac += delta_ticks_f;
        const Tick live_advance = static_cast<Tick>(std::floor(live_tick_frac));
        if (live_advance > 0) {
            live_tick_frac -= static_cast<double>(live_advance);
            const Tick prev_live_tick = live_tick;
            live_tick += live_advance;
            if (live_chain) {
                live_out_buf.clear();
                live_chain->advance(prev_live_tick, live_tick, buildProcessorContext(live_tick), live_out_buf);
                for (const auto& tm : live_out_buf) {
                    emitMessage(tm.msg, true);
                }
            }
        }

        if (playing) {
            tick_frac += delta_ticks_f;
            const Tick advance = static_cast<Tick>(std::floor(tick_frac));
            if (advance > 0) {
                tick_frac -= static_cast<double>(advance);

                // Emit MIDI Clock continuously every 40 ticks (24 PPQ).
                const Tick new_clock_elapsed = clock_elapsed_ticks + advance;
                if (send_midi_clock_.load(std::memory_order_relaxed)) {
                    while (next_clock_tick < new_clock_elapsed) {
                        emitMessage(MidiMessage::clock(), true);
                        next_clock_tick += kTicksPerMidiClock;
                    }
                } else {
                    next_clock_tick = new_clock_elapsed;
                }
                clock_elapsed_ticks = new_clock_elapsed;

                const Tick prev_tick = tick;
                Tick next_tick = prev_tick + advance;
                // Avoid double-dispatching events at tick 0 already sent on Play command.
                const Tick dispatch_start = (prev_tick == 0 && event_cursor > 0 && clock_elapsed_ticks == advance)
                                                ? 1
                                                : prev_tick;

                if (snapshot && snapshot->looping && snapshot->length_ticks > 0) {
                    const Tick len = snapshot->length_ticks;
                    if (next_tick >= len) {
                        // Finish current loop tail [dispatch_start, len)
                        dispatchRange(snapshot, dispatch_start, len, event_cursor, effective_mute_mask);
                        next_tick %= len;
                        event_cursor = 0;
                        // Dispatch wrapped head [0, next_tick)
                        dispatchRange(snapshot, 0, next_tick, event_cursor, effective_mute_mask);
                    } else {
                        dispatchRange(snapshot, dispatch_start, next_tick, event_cursor, effective_mute_mask);
                    }
                } else if (snapshot) {
                    dispatchRange(snapshot, dispatch_start, next_tick, event_cursor, effective_mute_mask);
                    if (snapshot->length_ticks > 0 && next_tick >= snapshot->length_ticks) {
                        playing = false;
                        flushAllActiveNotes();
                        if (send_midi_clock_.load(std::memory_order_relaxed)) {
                            emitMessage(MidiMessage::stop(), true);
                        }
                        is_playing_.store(false, std::memory_order_release);
                        next_tick = snapshot->length_ticks;
                    }
                }

                tick = next_tick;
                current_tick_.store(tick, std::memory_order_release);
            }
        }

        if (output_dirty_) {
            backend_.drainOutput();
        }
        updateTelemetry();

        addNanoseconds(next_wakeup, kLoopPeriodNs);
        timespec after_work{};
        clock_gettime(CLOCK_MONOTONIC, &after_work);
        if (diffNanoseconds(after_work, next_wakeup) > 10'000'000LL) {
            // If stalled more than 10 ms, resync wakeup to avoid busy catch-up burst.
            next_wakeup = after_work;
            addNanoseconds(next_wakeup, kLoopPeriodNs);
        }

        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next_wakeup, nullptr) == EINTR) {
            if (stop_requested_.load(std::memory_order_acquire)) {
                break;
            }
        }
    }

    // Safe shutdown: reset live processor chain, release all active notes, clear pointers.
    output_dirty_ = false;
    if (prev_live_chain) {
        live_out_buf.clear();
        prev_live_chain->reset(live_tick, live_out_buf);
        for (const auto& tm : live_out_buf) {
            emitMessage(tm.msg, true);
        }
    }
    flushAllActiveNotes();
    if (playing && send_midi_clock_.load(std::memory_order_relaxed)) {
        emitMessage(MidiMessage::stop(), true);
    }
    if (output_dirty_) {
        backend_.drainOutput();
    }
    is_playing_.store(false, std::memory_order_release);
    active_snapshot_in_rt_.store(nullptr, std::memory_order_release);
    active_live_chain_in_rt_.store(nullptr, std::memory_order_release);
    updateTelemetry();
}

}  // namespace midiseq
