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
    audio_metronome_.start();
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
    audio_metronome_.stop();
    thread_running_.store(false, std::memory_order_release);
    is_playing_.store(false, std::memory_order_release);
    updateTelemetry();
}

void SequencerEngine::setSequence(const SequenceData& seq) {
    auto compiled = std::make_unique<CompiledPlaybackBuffer>(CompiledPlaybackBuffer::compile(seq));
    const CompiledPlaybackBuffer* raw_ptr = compiled.get();

    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    owned_snapshots_.push_back(std::move(compiled));
    latest_snapshot_.store(raw_ptr, std::memory_order_seq_cst);

    if (!thread_running_.load(std::memory_order_acquire)) {
        while (owned_snapshots_.size() > 1) {
            owned_snapshots_.pop_front();
        }
    } else {
        while (owned_snapshots_.size() > 3) {
            const auto* candidate = owned_snapshots_.front().get();
            if (candidate != active_snapshot_in_rt_.load(std::memory_order_seq_cst) &&
                candidate != latest_snapshot_.load(std::memory_order_seq_cst)) {
                owned_snapshots_.pop_front();
            } else {
                break;
            }
        }
    }
}

void SequencerEngine::setLiveProcessorChain(std::unique_ptr<ProcessorChain> chain) {
    ProcessorChain* raw_ptr = chain.get();

    std::lock_guard<std::mutex> lock(live_chain_mutex_);
    if (chain) {
        owned_live_chains_.push_back(std::move(chain));
    }
    latest_live_chain_.store(raw_ptr, std::memory_order_seq_cst);

    if (!thread_running_.load(std::memory_order_acquire)) {
        owned_live_chains_.erase(
            std::remove_if(owned_live_chains_.begin(), owned_live_chains_.end(),
                           [raw_ptr](const auto& p) { return p.get() != raw_ptr; }),
            owned_live_chains_.end());
    } else {
        while (owned_live_chains_.size() > 3) {
            const auto* candidate = owned_live_chains_.front().get();
            if (candidate != active_live_chain_in_rt_.load(std::memory_order_seq_cst) &&
                candidate != latest_live_chain_.load(std::memory_order_seq_cst)) {
                owned_live_chains_.pop_front();
            } else {
                break;
            }
        }
    }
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
    const double finite_bpm = std::isfinite(bpm) ? bpm : 120.0;
    const double clamped = std::clamp(finite_bpm, 20.0, 400.0);
    bpm_.store(clamped, std::memory_order_relaxed);
    effective_bpm_.store(clamped, std::memory_order_relaxed);
}

void SequencerEngine::setMetronomeVolumePercent(int pct) noexcept {
    metronome_volume_pct_.store(std::clamp(pct, 0, 100), std::memory_order_relaxed);
}

void SequencerEngine::setLoopRange(bool enabled, Tick start_tick, Tick end_tick) noexcept {
    const Tick st = std::max<Tick>(0, start_tick);
    const Tick en = std::max<Tick>(st, end_tick);
    const bool eff_en = enabled && (en > st);
    loop_start_tick_.store(st, std::memory_order_relaxed);
    loop_end_tick_.store(en, std::memory_order_relaxed);
    loop_range_enabled_.store(eff_en, std::memory_order_release);
    cmd_queue_.push({CommandType::SetLoopRange, st, en, eff_en});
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

void SequencerEngine::emitMessage(const MidiMessage& msg, bool bypass_mute, bool is_live) {
    if (!bypass_mute) {
        const uint16_t eff_mute = computeEffectiveMuteMask();
        if (msg.type == MidiEventType::NoteOn && ((eff_mute & (1u << msg.channel)) != 0)) {
            return;
        }
    }

    const bool is_off = (msg.type == MidiEventType::NoteOff) ||
                        (msg.type == MidiEventType::NoteOn && msg.data2 == 0);
    ActiveNoteTracker& active = is_live ? live_tracker_ : tracker_;

    if (!is_live && is_off && !active.isActive(msg.channel, msg.data1)) {
        return;
    }

    if (!backend_.sendDirect(msg, false)) {
        if (is_off) {
            failed_offs_.push_back(msg);
        }
        output_dirty_ = true;
        return;
    }
    output_dirty_ = true;

    if (msg.type == MidiEventType::NoteOn && msg.data2 > 0) {
        active.onNoteOn(msg.channel, msg.data1);
    } else if (is_off) {
        active.onNoteOff(msg.channel, msg.data1);
    } else if (msg.type == MidiEventType::PitchBend && msg.channel < kNumChannels) {
        if (msg.pitch_bend != 0) {
            pitch_bend_dirty_mask_ |= static_cast<uint16_t>(1u << msg.channel);
        } else {
            pitch_bend_dirty_mask_ &= static_cast<uint16_t>(~(1u << msg.channel));
        }
    } else if (msg.type == MidiEventType::ControlChange && msg.data1 == 64 && msg.channel < kNumChannels) {
        if (msg.data2 >= 64) {
            sustain_dirty_mask_ |= static_cast<uint16_t>(1u << msg.channel);
        } else {
            sustain_dirty_mask_ &= static_cast<uint16_t>(~(1u << msg.channel));
        }
    }
}

void SequencerEngine::retryFailedOffs() {
    if (failed_offs_.empty()) {
        return;
    }
    size_t keep = 0;
    for (size_t i = 0; i < failed_offs_.size(); ++i) {
        const MidiMessage& m = failed_offs_[i];
        if (backend_.sendDirect(m, false)) {
            output_dirty_ = true;
            if (m.type == MidiEventType::NoteOff ||
                (m.type == MidiEventType::NoteOn && m.data2 == 0)) {
                tracker_.onNoteOff(m.channel, m.data1);
                live_tracker_.onNoteOff(m.channel, m.data1);
            }
        } else {
            failed_offs_[keep++] = m;
            output_dirty_ = true;
        }
    }
    failed_offs_.resize(keep);
}

void SequencerEngine::drainImmediateMidi() {
    MidiMessage msg;
    while (immediate_midi_queue_.pop(msg)) {
        if (backend_.sendDirect(msg, false)) {
            output_dirty_ = true;
        }
    }
}

void SequencerEngine::flushAllActiveNotes() {
    tracker_.flushAll([this](const MidiMessage& off) {
        if (backend_.sendDirect(off, false)) {
            output_dirty_ = true;
        } else {
            failed_offs_.push_back(off);
            output_dirty_ = true;
        }
    });
    if (sustain_dirty_mask_ != 0) {
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            if ((sustain_dirty_mask_ & (1u << ch)) != 0) {
                const MidiMessage cc = MidiMessage::cc(ch, 64, 0);
                if (backend_.sendDirect(cc, false)) {
                    output_dirty_ = true;
                } else {
                    failed_offs_.push_back(cc);
                }
            }
        }
        sustain_dirty_mask_ = 0;
    }
    if (pitch_bend_dirty_mask_ != 0) {
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            if ((pitch_bend_dirty_mask_ & (1u << ch)) != 0) {
                const MidiMessage pb = MidiMessage::pitchBend(ch, 0);
                if (backend_.sendDirect(pb, false)) {
                    output_dirty_ = true;
                } else {
                    failed_offs_.push_back(pb);
                }
            }
        }
        pitch_bend_dirty_mask_ = 0;
    }
}

void SequencerEngine::flushAllLiveNotes() {
    live_tracker_.flushAll([this](const MidiMessage& off) {
        if (backend_.sendDirect(off, false)) {
            output_dirty_ = true;
        } else {
            failed_offs_.push_back(off);
            output_dirty_ = true;
        }
    });
    for (auto& row : live_in_ch_map_) {
        row.fill(-1);
    }
}

void SequencerEngine::flushPendingMetronomeNoteOff() {
    if (!met_note_pending_) {
        return;
    }
    emitMessage(MidiMessage::noteOff(kMetronomeMidiChannel, kMetronomeHiHatPitch, 0), true, false);
    met_note_pending_ = false;
}

void SequencerEngine::triggerMetronomeBeat(bool accent, Tick clock_elapsed_ticks) {
    if (!metronome_live_rec_active_.load(std::memory_order_relaxed)) {
        return;
    }
    const auto mode = static_cast<MetronomeMode>(metronome_mode_.load(std::memory_order_relaxed));
    const int vol = metronome_volume_pct_.load(std::memory_order_relaxed);
    if (mode == MetronomeMode::Off || vol <= 0) {
        return;
    }
    if (mode == MetronomeMode::Audio) {
        audio_metronome_.trigger(accent, vol);
        return;
    }
    // MetronomeMode::MidiCh10HiHat (Option 1: GM Closed Hi-Hat 42, accented by velocity)
    if (met_note_pending_) {
        flushPendingMetronomeNoteOff();
    }
    const int base_vel = accent ? static_cast<int>(kMetronomeAccentBaseVel)
                                : static_cast<int>(kMetronomeNormalBaseVel);
    const auto vel = static_cast<uint8_t>(
        std::clamp<int>(static_cast<int>(std::lround(base_vel * (vol / 100.0))), 1, 127));
    emitMessage(MidiMessage::noteOn(kMetronomeMidiChannel, kMetronomeHiHatPitch, vel), true, false);
    met_note_pending_ = true;
    met_note_off_elapsed_ = clock_elapsed_ticks + kMetronomeGateTicks;
}

void SequencerEngine::dispatchMetronomeRange(Tick from_tick, Tick to_tick, Tick clock_elapsed_ticks) {
    if (to_tick <= from_tick) {
        return;
    }
    if (!metronome_live_rec_active_.load(std::memory_order_relaxed)) {
        return;
    }
    const auto mode = static_cast<MetronomeMode>(metronome_mode_.load(std::memory_order_relaxed));
    const int vol = metronome_volume_pct_.load(std::memory_order_relaxed);
    if (mode == MetronomeMode::Off || vol <= 0) {
        return;
    }
    const Tick first_beat = (from_tick <= 0) ? 0 : ((from_tick + kPPQ - 1) / kPPQ) * kPPQ;
    for (Tick bt = first_beat; bt < to_tick; bt += kPPQ) {
        triggerMetronomeBeat((bt % (4 * kPPQ)) == 0, clock_elapsed_ticks);
    }
}

void SequencerEngine::handleMuteTransitions(uint16_t effective_mute_mask) {
    const uint16_t newly_muted = static_cast<uint16_t>(effective_mute_mask & ~last_effective_mute_mask_);
    if (newly_muted != 0) {
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            if ((newly_muted & (1u << ch)) != 0) {
                tracker_.flushChannel(ch, [this](const MidiMessage& off) {
                    if (backend_.sendDirect(off, false)) {
                        output_dirty_ = true;
                    } else {
                        failed_offs_.push_back(off);
                    }
                });
                if ((sustain_dirty_mask_ & (1u << ch)) != 0) {
                    const MidiMessage cc = MidiMessage::cc(ch, 64, 0);
                    if (backend_.sendDirect(cc, false)) {
                        output_dirty_ = true;
                    } else {
                        failed_offs_.push_back(cc);
                    }
                    sustain_dirty_mask_ &= static_cast<uint16_t>(~(1u << ch));
                }
                if ((pitch_bend_dirty_mask_ & (1u << ch)) != 0) {
                    const MidiMessage pb = MidiMessage::pitchBend(ch, 0);
                    if (backend_.sendDirect(pb, false)) {
                        output_dirty_ = true;
                    } else {
                        failed_offs_.push_back(pb);
                    }
                    pitch_bend_dirty_mask_ &= static_cast<uint16_t>(~(1u << ch));
                }
            }
        }
    }
    last_effective_mute_mask_ = effective_mute_mask;
}

void SequencerEngine::pollMidiIn(ProcessorChain* live_chain,
                                 Tick live_tick,
                                 Tick song_tick,
                                 const ProcessorContext& ctx,
                                 std::vector<TimedMidiMessage>& live_out_buf) {
    MidiMessage msg;
    const bool thru = midi_thru_.load(std::memory_order_relaxed);
    const bool live_enabled = live_input_enabled_.load(std::memory_order_relaxed);
    const int target_ch = record_monitor_channel_.load(std::memory_order_relaxed);
    while (backend_.pollInput(msg)) {
        MidiMessage routed = msg;
        const bool is_note_on = (msg.type == MidiEventType::NoteOn && msg.data2 > 0);
        const bool is_note_off = (msg.type == MidiEventType::NoteOff) ||
                                 (msg.type == MidiEventType::NoteOn && msg.data2 == 0);
        if (is_note_on && msg.channel < kNumChannels && msg.data1 < kNumNotes) {
            const uint8_t out_ch = (target_ch >= 0 && target_ch < kNumChannels)
                                       ? static_cast<uint8_t>(target_ch)
                                       : static_cast<uint8_t>(msg.channel & 0x0F);
            // If same input pitch re-triggered on a different channel, release old channel first.
            const int8_t prev_ch = live_in_ch_map_[msg.channel][msg.data1];
            if (prev_ch >= 0 && prev_ch != static_cast<int8_t>(out_ch)) {
                MidiMessage old_off = MidiMessage::noteOff(static_cast<uint8_t>(prev_ch), msg.data1, 0);
                if (live_chain && live_enabled) {
                    live_out_buf.clear();
                    live_chain->processInput(old_off, live_tick, ctx, live_out_buf);
                    for (const auto& tm : live_out_buf) emitMessage(tm.msg, true, true);
                } else if (thru) {
                    emitMessage(old_off, true, true);
                }
            }
            live_in_ch_map_[msg.channel][msg.data1] = static_cast<int8_t>(out_ch);
            routed.channel = out_ch;
        } else if (is_note_off && msg.channel < kNumChannels && msg.data1 < kNumNotes) {
            const int8_t mapped_ch = live_in_ch_map_[msg.channel][msg.data1];
            live_in_ch_map_[msg.channel][msg.data1] = -1;
            if (mapped_ch >= 0) {
                routed.channel = static_cast<uint8_t>(mapped_ch);
            } else if (target_ch >= 0 && target_ch < kNumChannels) {
                routed.channel = static_cast<uint8_t>(target_ch);
            }
        } else if (target_ch >= 0 && target_ch < kNumChannels) {
            switch (routed.type) {
                case MidiEventType::ControlChange:
                case MidiEventType::ProgramChange:
                case MidiEventType::PitchBend:
                case MidiEventType::ChannelPressure:
                    routed.channel = static_cast<uint8_t>(target_ch);
                    break;
                default:
                    break;
            }
        }
        midi_in_monitor_queue_.push(routed);
        if (!counting_in_) {
            midi_in_record_queue_.push({song_tick, routed});
        }
        if (live_chain && live_enabled) {
            live_out_buf.clear();
            live_chain->processInput(routed, live_tick, ctx, live_out_buf);
            for (const auto& tm : live_out_buf) {
                emitMessage(tm.msg, true, true);
            }
        } else if (thru) {
            emitMessage(routed, true, true);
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
            } else if (!is_muted ||
                       se.msg.type == MidiEventType::ProgramChange ||
                       (se.msg.type == MidiEventType::ControlChange &&
                        (se.msg.data1 == 0 || se.msg.data1 == 32 ||
                         (se.msg.data1 == 64 && se.msg.data2 < 64))) ||
                       (se.msg.type == MidiEventType::PitchBend && se.msg.pitch_bend == 0)) {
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
                                      std::vector<TimedMidiMessage>& live_out_buf,
                                      bool& rt_loop_enabled,
                                      Tick& rt_loop_start,
                                      Tick& rt_loop_end) {
    EngineCommand cmd;
    while (cmd_queue_.pop(cmd)) {
        switch (cmd.type) {
            case CommandType::Play: {
                if (!playing) {
                    playing = true;
                    tick_frac = 0.0;
                    next_clock_tick = 0;
                    if (rt_loop_enabled && rt_loop_end > rt_loop_start &&
                        (tick < rt_loop_start || tick >= rt_loop_end)) {
                        tick = rt_loop_start;
                        current_tick_.store(tick, std::memory_order_release);
                    }
                    const int ci_bars = count_in_bars_.load(std::memory_order_relaxed);
                    const bool rec_armed = metronome_live_rec_active_.load(std::memory_order_relaxed);
                    const auto met_mode =
                        static_cast<MetronomeMode>(metronome_mode_.load(std::memory_order_relaxed));
                    if (rec_armed && ci_bars > 0 && met_mode != MetronomeMode::Off) {
                        counting_in_ = true;
                        count_in_elapsed_ = 0;
                        count_in_total_ = static_cast<Tick>(ci_bars) * 4 * kPPQ;
                        count_in_total_ticks_.store(count_in_total_, std::memory_order_release);
                        count_in_elapsed_ticks_.store(0, std::memory_order_release);
                        is_counting_in_.store(true, std::memory_order_release);
                        dispatchMetronomeRange(0, 1, 0);
                        met_just_started_ = true;
                        is_playing_.store(true, std::memory_order_release);
                    } else {
                        counting_in_ = false;
                        count_in_elapsed_ = 0;
                        count_in_total_ = 0;
                        is_counting_in_.store(false, std::memory_order_release);
                        count_in_elapsed_ticks_.store(0, std::memory_order_release);
                        count_in_total_ticks_.store(0, std::memory_order_release);
                        event_cursor = findCursor(snapshot, tick);
                        if (send_midi_clock_.load(std::memory_order_relaxed)) {
                            emitMessage(MidiMessage::start(), true);
                        }
                        // Chase prior CC7/CC10/CC11 state, then dispatch events due at starting tick.
                        const uint16_t eff_mute = computeEffectiveMuteMask();
                        if (snapshot) {
                            if (tick > 0) {
                                chaseControllersAtTick(snapshot, tick, false);
                            }
                            dispatchRange(snapshot, tick, tick + 1, event_cursor, eff_mute);
                        }
                        dispatchMetronomeRange(tick, tick + 1, 0);
                        met_just_started_ = true;
                        is_playing_.store(true, std::memory_order_release);
                    }
                }
                break;
            }
            case CommandType::Stop: {
                const bool was_ci = counting_in_;
                counting_in_ = false;
                count_in_elapsed_ = 0;
                count_in_total_ = 0;
                is_counting_in_.store(false, std::memory_order_release);
                count_in_elapsed_ticks_.store(0, std::memory_order_release);
                count_in_total_ticks_.store(0, std::memory_order_release);
                if (playing) {
                    playing = false;
                    flushAllActiveNotes();
                    if (!was_ci && send_midi_clock_.load(std::memory_order_relaxed)) {
                        emitMessage(MidiMessage::stop(), true);
                    }
                    is_playing_.store(false, std::memory_order_release);
                } else {
                    flushAllActiveNotes();
                }
                met_note_pending_ = false;
                met_just_started_ = false;
                break;
            }
            case CommandType::Panic: {
                const bool was_ci = counting_in_;
                counting_in_ = false;
                count_in_elapsed_ = 0;
                count_in_total_ = 0;
                is_counting_in_.store(false, std::memory_order_release);
                count_in_elapsed_ticks_.store(0, std::memory_order_release);
                count_in_total_ticks_.store(0, std::memory_order_release);
                playing = false;
                if (live_chain) {
                    live_out_buf.clear();
                    live_chain->reset(live_tick, live_out_buf);
                    for (const auto& tm : live_out_buf) {
                        emitMessage(tm.msg, true, true);
                    }
                }
                flushAllActiveNotes();
                flushAllLiveNotes();
                met_note_pending_ = false;
                met_just_started_ = false;
                ActiveNoteTracker::sendAllNotesOffCC([this](const MidiMessage& cc) {
                    if (backend_.sendDirect(cc, false)) {
                        output_dirty_ = true;
                    }
                });
                if (!was_ci && send_midi_clock_.load(std::memory_order_relaxed)) {
                    emitMessage(MidiMessage::stop(), true);
                }
                is_playing_.store(false, std::memory_order_release);
                break;
            }
            case CommandType::SetTick: {
                flushAllActiveNotes();
                met_note_pending_ = false;
                met_just_started_ = false;
                counting_in_ = false;
                count_in_elapsed_ = 0;
                count_in_total_ = 0;
                is_counting_in_.store(false, std::memory_order_release);
                count_in_elapsed_ticks_.store(0, std::memory_order_release);
                count_in_total_ticks_.store(0, std::memory_order_release);
                tick = std::max<Tick>(0, cmd.tick);
                if (snapshot && snapshot->length_ticks > 0 && snapshot->looping) {
                    tick %= snapshot->length_ticks;
                }
                tick_frac = 0.0;
                event_cursor = findCursor(snapshot, tick);
                if (playing && snapshot) {
                    chaseControllersAtTick(snapshot, tick, true);
                }
                current_tick_.store(tick, std::memory_order_release);
                break;
            }
            case CommandType::SetLoopRange: {
                rt_loop_start = std::max<Tick>(0, cmd.tick);
                rt_loop_end = std::max<Tick>(rt_loop_start, cmd.end_tick);
                rt_loop_enabled = cmd.flag && (rt_loop_end > rt_loop_start);
                break;
            }
        }
    }
}

void SequencerEngine::chaseControllersAtTick(const CompiledPlaybackBuffer* snapshot,
                                             Tick target_tick,
                                             bool inclusive) {
    if (!snapshot || target_tick < 0) {
        return;
    }
    std::array<int8_t, kNumChannels> last_cc7{};
    std::array<int8_t, kNumChannels> last_cc10{};
    std::array<int8_t, kNumChannels> last_cc11{};
    last_cc7.fill(-1);
    last_cc10.fill(-1);
    last_cc11.fill(-1);

    for (const auto& se : snapshot->events) {
        if (inclusive ? (se.tick > target_tick) : (se.tick >= target_tick)) {
            break;
        }
        if (se.msg.type == MidiEventType::ControlChange) {
            const uint8_t ch = static_cast<uint8_t>(se.msg.channel & 0x0F);
            const uint8_t cc = se.msg.data1;
            const int8_t val = static_cast<int8_t>(se.msg.data2 & 0x7F);
            if (cc == 7) last_cc7[ch] = val;
            else if (cc == 10) last_cc10[ch] = val;
            else if (cc == 11) last_cc11[ch] = val;
        }
    }

    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        if (last_cc7[ch] >= 0) {
            emitMessage(MidiMessage::cc(ch, 7, static_cast<uint8_t>(last_cc7[ch])), true);
        }
        if (last_cc10[ch] >= 0) {
            emitMessage(MidiMessage::cc(ch, 10, static_cast<uint8_t>(last_cc10[ch])), true);
        }
        if (last_cc11[ch] >= 0) {
            emitMessage(MidiMessage::cc(ch, 11, static_cast<uint8_t>(last_cc11[ch])), true);
        }
    }
}

void SequencerEngine::updateTelemetry() noexcept {
    active_channel_mask_.store(
        static_cast<uint16_t>(tracker_.activeChannelMask() | live_tracker_.activeChannelMask()),
        std::memory_order_relaxed);
    active_note_count_.store(
        tracker_.totalActive() + live_tracker_.totalActive(),
        std::memory_order_relaxed);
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
    failed_offs_.reserve(64);
    for (auto& row : live_in_ch_map_) {
        row.fill(-1);
    }
    bool rt_loop_enabled = loop_range_enabled_.load(std::memory_order_acquire);
    Tick rt_loop_start = loop_start_tick_.load(std::memory_order_relaxed);
    Tick rt_loop_end = loop_end_tick_.load(std::memory_order_relaxed);
    last_effective_mute_mask_ = computeEffectiveMuteMask();
    last_live_input_enabled_ = live_input_enabled_.load(std::memory_order_relaxed);
    last_midi_thru_ = midi_thru_.load(std::memory_order_relaxed);

    while (!stop_requested_.load(std::memory_order_acquire)) {
        retryFailedOffs();
        drainImmediateMidi();

        // Hazard-pointer seq_cst acquire loop for snapshot.
        const CompiledPlaybackBuffer* snapshot = nullptr;
        do {
            snapshot = latest_snapshot_.load(std::memory_order_acquire);
            active_snapshot_in_rt_.store(snapshot, std::memory_order_seq_cst);
        } while (latest_snapshot_.load(std::memory_order_seq_cst) != snapshot);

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

        // Hazard-pointer seq_cst swap for live processor chain (reset old while still pinned).
        ProcessorChain* live_chain = latest_live_chain_.load(std::memory_order_acquire);
        if (live_chain != prev_live_chain) {
            if (prev_live_chain != nullptr) {
                live_out_buf.clear();
                prev_live_chain->reset(live_tick, live_out_buf);
                for (const auto& tm : live_out_buf) {
                    emitMessage(tm.msg, true, true);
                }
            } else if (live_chain != nullptr) {
                // Flush held MIDI Thru notes before attaching a live processor chain.
                flushAllLiveNotes();
            }
            do {
                live_chain = latest_live_chain_.load(std::memory_order_acquire);
                active_live_chain_in_rt_.store(live_chain, std::memory_order_seq_cst);
            } while (latest_live_chain_.load(std::memory_order_seq_cst) != live_chain);
            prev_live_chain = live_chain;
        }

        // Detect live_input_enabled_ or midi_thru_ disable transitions to prevent stuck notes.
        const bool cur_live_en = live_input_enabled_.load(std::memory_order_relaxed);
        const bool cur_thru = midi_thru_.load(std::memory_order_relaxed);
        if ((last_live_input_enabled_ && !cur_live_en) ||
            (last_midi_thru_ && !cur_thru && (!live_chain || !cur_live_en))) {
            if (live_chain) {
                live_out_buf.clear();
                live_chain->reset(live_tick, live_out_buf);
                for (const auto& tm : live_out_buf) {
                    emitMessage(tm.msg, true, true);
                }
            }
            flushAllLiveNotes();
        }
        last_live_input_enabled_ = cur_live_en;
        last_midi_thru_ = cur_thru;

        const ProcessorContext live_ctx = buildProcessorContext(live_tick);

        // Handle commands, MIDI In, and mute/solo transitions.
        processCommands(playing, tick, tick_frac, next_clock_tick, event_cursor,
                        snapshot, live_chain, live_tick, live_out_buf,
                        rt_loop_enabled, rt_loop_start, rt_loop_end);
        if (next_clock_tick == 0 && playing && clock_elapsed_ticks > 0) {
            clock_elapsed_ticks = 0;
        }
        pollMidiIn(live_chain, live_tick, tick, live_ctx, live_out_buf);

        const uint16_t effective_mute_mask = computeEffectiveMuteMask();
        handleMuteTransitions(effective_mute_mask);

        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        const int64_t delta_ns = std::clamp<int64_t>(diffNanoseconds(now, last_time), 0, 100'000'000LL);
        last_time = now;

        const double base_bpm = bpm_.load(std::memory_order_relaxed);
        const double current_bpm =
            (playing && snapshot && !snapshot->tempo_events.empty())
                ? snapshot->bpmAtTick(tick, base_bpm)
                : base_bpm;
        effective_bpm_.store(current_bpm, std::memory_order_relaxed);
        const double delta_ticks_f = nanosecondsToTicks(delta_ns, current_bpm);
        const double live_delta_ticks_f =
            (playing ? nanosecondsToTicks(delta_ns, base_bpm) : delta_ticks_f);

        // Advance free-running live tick clock so live arp/strum runs even when transport is stopped.
        live_tick_frac += live_delta_ticks_f;
        const Tick live_advance = static_cast<Tick>(std::floor(live_tick_frac));
        if (live_advance > 0) {
            live_tick_frac -= static_cast<double>(live_advance);
            const Tick prev_live_tick = live_tick;
            live_tick += live_advance;
            if (live_chain && cur_live_en) {
                live_out_buf.clear();
                live_chain->advance(prev_live_tick, live_tick, buildProcessorContext(live_tick), live_out_buf);
                for (const auto& tm : live_out_buf) {
                    emitMessage(tm.msg, true, true);
                }
            }
        }

        if (playing) {
            if (met_note_pending_) {
                const bool rec_active = metronome_live_rec_active_.load(std::memory_order_relaxed);
                const auto cur_met_mode =
                    static_cast<MetronomeMode>(metronome_mode_.load(std::memory_order_relaxed));
                if (!rec_active || cur_met_mode != MetronomeMode::MidiCh10HiHat) {
                    flushPendingMetronomeNoteOff();
                }
            }

            tick_frac += delta_ticks_f;
            const Tick advance = static_cast<Tick>(std::floor(tick_frac));
            if (advance > 0) {
                tick_frac -= static_cast<double>(advance);
                const Tick new_clock_elapsed = clock_elapsed_ticks + advance;

                if (counting_in_) {
                    if (met_note_pending_ && new_clock_elapsed >= met_note_off_elapsed_) {
                        flushPendingMetronomeNoteOff();
                    }
                    clock_elapsed_ticks = new_clock_elapsed;
                    next_clock_tick = new_clock_elapsed;
                    const Tick prev_ci = count_in_elapsed_;
                    const Tick next_ci = prev_ci + advance;
                    const Tick ci_met_start = met_just_started_ ? (prev_ci + 1) : prev_ci;
                    met_just_started_ = false;

                    if (next_ci < count_in_total_) {
                        dispatchMetronomeRange(ci_met_start, next_ci, new_clock_elapsed);
                        count_in_elapsed_ = next_ci;
                        count_in_elapsed_ticks_.store(count_in_elapsed_, std::memory_order_release);
                    } else {
                        dispatchMetronomeRange(ci_met_start, count_in_total_, new_clock_elapsed);
                        const Tick overflow = next_ci - count_in_total_;
                        counting_in_ = false;
                        count_in_elapsed_ = 0;
                        count_in_total_ = 0;
                        is_counting_in_.store(false, std::memory_order_release);
                        count_in_elapsed_ticks_.store(0, std::memory_order_release);
                        count_in_total_ticks_.store(0, std::memory_order_release);

                        // Seamless transition into actual playback at `tick`.
                        event_cursor = findCursor(snapshot, tick);
                        if (send_midi_clock_.load(std::memory_order_relaxed)) {
                            emitMessage(MidiMessage::start(), true);
                            next_clock_tick = new_clock_elapsed;
                        }
                        if (snapshot) {
                            if (tick > 0) {
                                chaseControllersAtTick(snapshot, tick, false);
                            }
                            dispatchRange(snapshot, tick, tick + 1, event_cursor, effective_mute_mask);
                        }
                        dispatchMetronomeRange(tick, tick + 1, new_clock_elapsed);
                        if (overflow > 0) {
                            Tick start_after = tick + 1;
                            Tick end_after = tick + overflow;
                            if (snapshot && snapshot->looping && snapshot->length_ticks > 0 &&
                                end_after >= snapshot->length_ticks) {
                                dispatchRange(snapshot, start_after, snapshot->length_ticks, event_cursor, effective_mute_mask);
                                dispatchMetronomeRange(start_after, snapshot->length_ticks, new_clock_elapsed);
                                flushAllActiveNotes();
                                met_note_pending_ = false;
                                end_after %= snapshot->length_ticks;
                                event_cursor = 0;
                                dispatchRange(snapshot, 0, end_after, event_cursor, effective_mute_mask);
                                dispatchMetronomeRange(0, end_after, new_clock_elapsed);
                            } else {
                                if (snapshot) {
                                    dispatchRange(snapshot, start_after, end_after, event_cursor, effective_mute_mask);
                                }
                                dispatchMetronomeRange(start_after, end_after, new_clock_elapsed);
                            }
                            tick = end_after;
                            current_tick_.store(tick, std::memory_order_release);
                            met_just_started_ = false;
                        } else {
                            met_just_started_ = true;
                        }
                    }
                } else {
                    // Emit MIDI Clock continuously every 40 ticks (24 PPQ).
                    if (send_midi_clock_.load(std::memory_order_relaxed)) {
                        while (next_clock_tick < new_clock_elapsed) {
                            emitMessage(MidiMessage::clock(), true);
                            next_clock_tick += kTicksPerMidiClock;
                        }
                    } else {
                        next_clock_tick = new_clock_elapsed;
                    }
                    if (met_note_pending_ && new_clock_elapsed >= met_note_off_elapsed_) {
                        flushPendingMetronomeNoteOff();
                    }
                    clock_elapsed_ticks = new_clock_elapsed;

                    const Tick prev_tick = tick;
                    Tick next_tick = prev_tick + advance;
                    // Avoid double-dispatching events at tick 0 already sent on Play command.
                    const Tick dispatch_start = (prev_tick == 0 && event_cursor > 0 && clock_elapsed_ticks == advance)
                                                    ? 1
                                                    : prev_tick;
                    const Tick met_start = met_just_started_ ? (prev_tick + 1) : prev_tick;
                    met_just_started_ = false;

                    if (snapshot && snapshot->looping && snapshot->length_ticks > 0) {
                        if (rt_loop_enabled && rt_loop_end > rt_loop_start) {
                            const Tick span = rt_loop_end - rt_loop_start;
                            if (prev_tick >= rt_loop_end) {
                                // Playhead jumped past loop end or range shrank mid-play: snap cleanly to start.
                                flushAllActiveNotes();
                                met_note_pending_ = false;
                                if (rt_loop_start > 0) {
                                    chaseControllersAtTick(snapshot, rt_loop_start, false);
                                }
                                next_tick = rt_loop_start + std::min(advance, span);
                                event_cursor = findCursor(snapshot, rt_loop_start);
                                dispatchRange(snapshot, rt_loop_start, next_tick, event_cursor, effective_mute_mask);
                                dispatchMetronomeRange(rt_loop_start, next_tick, clock_elapsed_ticks);
                            } else if (next_tick >= rt_loop_end) {
                                dispatchRange(snapshot, dispatch_start, rt_loop_end, event_cursor, effective_mute_mask);
                                dispatchMetronomeRange(met_start, rt_loop_end, clock_elapsed_ticks);
                                flushAllActiveNotes();
                                met_note_pending_ = false;
                                if (rt_loop_start > 0) {
                                    chaseControllersAtTick(snapshot, rt_loop_start, false);
                                }
                                next_tick = rt_loop_start + ((next_tick - rt_loop_start) % span);
                                event_cursor = findCursor(snapshot, rt_loop_start);
                                dispatchRange(snapshot, rt_loop_start, next_tick, event_cursor, effective_mute_mask);
                                dispatchMetronomeRange(rt_loop_start, next_tick, clock_elapsed_ticks);
                            } else {
                                dispatchRange(snapshot, dispatch_start, next_tick, event_cursor, effective_mute_mask);
                                dispatchMetronomeRange(met_start, next_tick, clock_elapsed_ticks);
                            }
                        } else {
                            const Tick len = snapshot->length_ticks;
                            if (next_tick >= len) {
                                // Finish current loop tail [dispatch_start, len)
                                dispatchRange(snapshot, dispatch_start, len, event_cursor, effective_mute_mask);
                                dispatchMetronomeRange(met_start, len, clock_elapsed_ticks);
                                flushAllActiveNotes();
                                met_note_pending_ = false;
                                next_tick %= len;
                                event_cursor = 0;
                                // Dispatch wrapped head [0, next_tick)
                                dispatchRange(snapshot, 0, next_tick, event_cursor, effective_mute_mask);
                                dispatchMetronomeRange(0, next_tick, clock_elapsed_ticks);
                            } else {
                                dispatchRange(snapshot, dispatch_start, next_tick, event_cursor, effective_mute_mask);
                                dispatchMetronomeRange(met_start, next_tick, clock_elapsed_ticks);
                            }
                        }
                    } else if (snapshot) {
                        dispatchRange(snapshot, dispatch_start, next_tick, event_cursor, effective_mute_mask);
                        dispatchMetronomeRange(met_start, next_tick, clock_elapsed_ticks);
                        if (snapshot->length_ticks > 0 && next_tick >= snapshot->length_ticks) {
                            playing = false;
                            flushAllActiveNotes();
                            met_note_pending_ = false;
                            met_just_started_ = false;
                            if (send_midi_clock_.load(std::memory_order_relaxed)) {
                                emitMessage(MidiMessage::stop(), true);
                            }
                            is_playing_.store(false, std::memory_order_release);
                            next_tick = snapshot->length_ticks;
                        }
                    } else {
                        dispatchMetronomeRange(met_start, next_tick, clock_elapsed_ticks);
                    }

                    tick = next_tick;
                    current_tick_.store(tick, std::memory_order_release);
                }
            }
        }

        if (output_dirty_) {
            const int rc = backend_.drainOutputStatus();
            output_dirty_ = (rc > 0 || rc == -EAGAIN);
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

    // Safe shutdown: reset live processor chain, release all active notes, retry drain, clear pointers.
    if (prev_live_chain) {
        live_out_buf.clear();
        prev_live_chain->reset(live_tick, live_out_buf);
        for (const auto& tm : live_out_buf) {
            emitMessage(tm.msg, true, true);
        }
    }
    flushAllActiveNotes();
    flushAllLiveNotes();
    retryFailedOffs();
    if (playing && send_midi_clock_.load(std::memory_order_relaxed)) {
        emitMessage(MidiMessage::stop(), true);
    }
    for (int i = 0; i < 20 && (output_dirty_ || !failed_offs_.empty()); ++i) {
        retryFailedOffs();
        const int rc = backend_.drainOutputStatus();
        output_dirty_ = (rc > 0 || rc == -EAGAIN);
        if (!output_dirty_ && failed_offs_.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    is_playing_.store(false, std::memory_order_release);
    is_counting_in_.store(false, std::memory_order_release);
    count_in_elapsed_ticks_.store(0, std::memory_order_release);
    count_in_total_ticks_.store(0, std::memory_order_release);
    active_snapshot_in_rt_.store(nullptr, std::memory_order_seq_cst);
    active_live_chain_in_rt_.store(nullptr, std::memory_order_seq_cst);
    updateTelemetry();
}

}  // namespace midiseq
