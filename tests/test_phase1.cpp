#include "midiseq/ActiveNoteTracker.hpp"
#include "midiseq/AlsaMidiBackend.hpp"
#include "midiseq/Pattern.hpp"
#include "midiseq/SequencerEngine.hpp"
#include "midiseq/SpscRingBuffer.hpp"
#include "midiseq/Types.hpp"

#include <unistd.h>

#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                    \
    do {                                                                               \
        if (!(expr)) {                                                                 \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #expr "\n"; \
            ++g_failures;                                                              \
        }                                                                              \
    } while (false)

struct TimestampedMidiMessage {
    std::chrono::steady_clock::time_point timestamp{};
    midiseq::MidiMessage msg{};
};

class MockMidiBackend final : public midiseq::IMidiBackend {
public:
    bool sendDirect(const midiseq::MidiMessage& msg, bool) override {
        std::lock_guard<std::mutex> lock(mutex_);
        sent_.push_back(msg);
        sent_timed_.push_back({std::chrono::steady_clock::now(), msg});
        return true;
    }

    void drainOutput() override {}

    bool pollInput(midiseq::MidiMessage& out_msg) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (inbox_.empty()) {
            return false;
        }
        out_msg = inbox_.front();
        inbox_.erase(inbox_.begin());
        return true;
    }

    std::vector<midiseq::MidiMessage> snapshotSent() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return sent_;
    }

    std::vector<TimestampedMidiMessage> snapshotTimed() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return sent_timed_;
    }

    void clearSent() {
        std::lock_guard<std::mutex> lock(mutex_);
        sent_.clear();
        sent_timed_.clear();
    }

private:
    mutable std::mutex mutex_;
    std::vector<midiseq::MidiMessage> sent_;
    std::vector<TimestampedMidiMessage> sent_timed_;
    std::vector<midiseq::MidiMessage> inbox_;
};

void testActiveNoteTracker() {
    using namespace midiseq;
    ActiveNoteTracker tracker;
    CHECK(tracker.totalActive() == 0);
    CHECK(tracker.activeChannelMask() == 0);

    // Overlapping note refcounts
    tracker.onNoteOn(0, 60);
    tracker.onNoteOn(0, 60);
    tracker.onNoteOn(1, 64);
    CHECK(tracker.count(0, 60) == 2);
    CHECK(tracker.totalActive() == 2);  // Two distinct (ch, pitch) pairs
    CHECK(tracker.activeChannelMask() == 0b11u);

    CHECK(!tracker.onNoteOff(0, 60));  // Decrements 2 -> 1
    CHECK(tracker.isActive(0, 60));
    CHECK(tracker.onNoteOff(0, 60));   // Decrements 1 -> 0
    CHECK(!tracker.isActive(0, 60));
    CHECK(tracker.activeChannelMask() == 0b10u);

    std::vector<MidiMessage> flushed;
    tracker.flushChannel(1, [&](const MidiMessage& m) { flushed.push_back(m); });
    CHECK(flushed.size() == 1);
    CHECK(flushed[0].type == MidiEventType::NoteOff);
    CHECK(flushed[0].channel == 1 && flushed[0].data1 == 64);
    CHECK(tracker.totalActive() == 0);
    CHECK(tracker.activeChannelMask() == 0);

    tracker.onNoteOn(9, 36);
    tracker.onNoteOn(2, 72);
    flushed.clear();
    tracker.flushAll([&](const MidiMessage& m) { flushed.push_back(m); });
    CHECK(flushed.size() == 2);
    CHECK(tracker.totalActive() == 0);
}

void testSpscRingBuffer() {
    midiseq::SpscRingBuffer<int, 8> rb;  // Usable capacity = 7
    CHECK(rb.empty());
    for (int i = 1; i <= 7; ++i) {
        CHECK(rb.push(i));
    }
    CHECK(!rb.push(8));  // Full
    CHECK(rb.sizeApprox() == 7);

    int val = 0;
    for (int i = 1; i <= 7; ++i) {
        CHECK(rb.pop(val));
        CHECK(val == i);
    }
    CHECK(!rb.pop(val));
    CHECK(rb.empty());

    // Wrap-around check
    for (int round = 0; round < 5; ++round) {
        CHECK(rb.push(100 + round));
        CHECK(rb.push(200 + round));
        CHECK(rb.pop(val) && val == 100 + round);
        CHECK(rb.pop(val) && val == 200 + round);
    }
    CHECK(rb.empty());
}

void testCompiledPlaybackBuffer() {
    using namespace midiseq;
    SequenceData seq;
    seq.loop_length_ticks = 960;
    seq.looping = true;
    // Back-to-back notes of the same pitch at boundary 240
    seq.notes.push_back({1, 0, 240, 0, 60, 100, 0});
    seq.notes.push_back({2, 240, 240, 0, 60, 90, 0});
    // Note crossing loop end must clamp NoteOff to length - 1
    seq.notes.push_back({3, 800, 500, 1, 64, 80, 0});
    // Out-of-range note skipped
    seq.notes.push_back({4, 960, 100, 2, 67, 80, 0});

    const auto buf = CompiledPlaybackBuffer::compile(seq);
    CHECK(buf.events.size() == 6);

    // At tick 240, NoteOff MUST precede NoteOn
    size_t off_idx = 999;
    size_t on_idx = 999;
    for (size_t i = 0; i < buf.events.size(); ++i) {
        if (buf.events[i].tick == 240 && buf.events[i].msg.channel == 0) {
            if (buf.events[i].msg.type == MidiEventType::NoteOff) off_idx = i;
            if (buf.events[i].msg.type == MidiEventType::NoteOn) on_idx = i;
        }
    }
    CHECK(off_idx < on_idx);

    // Last note-off clamped inside loop length
    bool found_clamped = false;
    for (const auto& ev : buf.events) {
        if (ev.msg.channel == 1 && ev.msg.type == MidiEventType::NoteOff && ev.tick == 959) {
            found_clamped = true;
        }
    }
    CHECK(found_clamped);

    // Overlapping same-pitch normalization: [0, 960] + [480, 1920] -> On(0), Off(480), On(480), Off(1920)
    {
        SequenceData ov;
        ov.loop_length_ticks = 3840;
        ov.looping = true;
        ov.notes.push_back({1, 0, 960, 0, 60, 90, 0});
        ov.notes.push_back({2, 480, 1440, 0, 60, 100, 0});
        const auto ob = CompiledPlaybackBuffer::compile(ov);
        CHECK(ob.events.size() == 4);
        CHECK(ob.events[0].tick == 0 && ob.events[0].msg.type == MidiEventType::NoteOn);
        CHECK(ob.events[1].tick == 480 && ob.events[1].msg.type == MidiEventType::NoteOff);
        CHECK(ob.events[2].tick == 480 && ob.events[2].msg.type == MidiEventType::NoteOn);
        CHECK(ob.events[3].tick == 1920 && ob.events[3].msg.type == MidiEventType::NoteOff);
    }

    // Contained same-pitch note: [0, 1920] + [480, 240] (ends 720) keeps outer end 1920
    {
        SequenceData ov;
        ov.loop_length_ticks = 3840;
        ov.looping = true;
        ov.notes.push_back({1, 0, 1920, 0, 64, 90, 0});
        ov.notes.push_back({2, 480, 240, 0, 64, 100, 0});
        const auto ob = CompiledPlaybackBuffer::compile(ov);
        CHECK(ob.events.size() == 4);
        CHECK(ob.events[0].tick == 0 && ob.events[0].msg.type == MidiEventType::NoteOn);
        CHECK(ob.events[1].tick == 480 && ob.events[1].msg.type == MidiEventType::NoteOff);
        CHECK(ob.events[2].tick == 480 && ob.events[2].msg.type == MidiEventType::NoteOn);
        CHECK(ob.events[3].tick == 1920 && ob.events[3].msg.type == MidiEventType::NoteOff);
    }

    // Duplicate-start same-pitch notes: [0, 480] + [0, 1440] merge into single On(0) + Off(1440)
    {
        SequenceData dup;
        dup.loop_length_ticks = 3840;
        dup.looping = true;
        dup.notes.push_back({1, 0, 480, 0, 67, 80, 0});
        dup.notes.push_back({2, 0, 1440, 0, 67, 110, 0});
        const auto db = CompiledPlaybackBuffer::compile(dup);
        CHECK(db.events.size() == 2);
        CHECK(db.events[0].tick == 0 && db.events[0].msg.type == MidiEventType::NoteOn && db.events[0].msg.data2 == 110);
        CHECK(db.events[1].tick == 1440 && db.events[1].msg.type == MidiEventType::NoteOff);
    }
}

void testNoteDurationPlaybackAccuracy() {
    using namespace midiseq;
    MockMidiBackend mock;
    SequencerEngine engine(mock);
    engine.setBpm(240.0);  // 4 beats/sec -> 960 ticks = 250ms, 240 ticks = 62.5ms, 1440 ticks = 375ms
    engine.setSendMidiClock(false);
    CHECK(engine.startThread());

    auto measureSingleNoteMs = [&](const SequenceData& seq, uint8_t pitch, int wait_ms) -> int64_t {
        mock.clearSent();
        engine.setSequence(seq);
        engine.setPosition(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        const auto timed = mock.snapshotTimed();
        bool have_on = false;
        std::chrono::steady_clock::time_point on_tp{};
        for (const auto& ev : timed) {
            if (!have_on && ev.msg.type == MidiEventType::NoteOn && ev.msg.data1 == pitch && ev.msg.data2 > 0) {
                on_tp = ev.timestamp;
                have_on = true;
            } else if (have_on && ev.msg.type == MidiEventType::NoteOff && ev.msg.data1 == pitch) {
                return std::chrono::duration_cast<std::chrono::milliseconds>(ev.timestamp - on_tp).count();
            }
        }
        return -1;
    };

    // Short note: 240 ticks @ 240 BPM = 62.5ms
    SequenceData short_seq;
    short_seq.loop_length_ticks = 4 * kPPQ;
    short_seq.looping = false;
    short_seq.notes.push_back({1, 0, 240, 0, 60, 100, 0});
    const int64_t short_ms = measureSingleNoteMs(short_seq, 60, 220);
    CHECK(short_ms >= 40 && short_ms <= 120);

    // Long note: 1440 ticks @ 240 BPM = 375ms
    SequenceData long_seq;
    long_seq.loop_length_ticks = 4 * kPPQ;
    long_seq.looping = false;
    long_seq.notes.push_back({1, 0, 1440, 0, 60, 100, 0});
    const int64_t long_ms = measureSingleNoteMs(long_seq, 60, 500);
    CHECK(long_ms >= 320 && long_ms <= 460);
    CHECK(long_ms > short_ms + 200);

    // Overlapping same-pitch notes [0, 480] + [240, 1440] sustain cleanly to ~375ms
    // (must NOT drop silent at 125ms from an earlier NoteOff)
    mock.clearSent();
    SequenceData ov_seq;
    ov_seq.loop_length_ticks = 4 * kPPQ;
    ov_seq.looping = false;
    ov_seq.notes.push_back({1, 0, 480, 0, 62, 100, 0});
    ov_seq.notes.push_back({2, 240, 1200, 0, 62, 100, 0});
    engine.setSequence(ov_seq);
    engine.setPosition(0);
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    engine.play();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    engine.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    const auto ov_timed = mock.snapshotTimed();
    bool have_first_on = false;
    std::chrono::steady_clock::time_point first_on{};
    int64_t final_off_ms = -1;
    for (const auto& ev : ov_timed) {
        if (!have_first_on && ev.msg.type == MidiEventType::NoteOn && ev.msg.data1 == 62 && ev.msg.data2 > 0) {
            first_on = ev.timestamp;
            have_first_on = true;
        } else if (have_first_on && ev.msg.type == MidiEventType::NoteOff && ev.msg.data1 == 62) {
            final_off_ms = std::chrono::duration_cast<std::chrono::milliseconds>(ev.timestamp - first_on).count();
        }
    }
    CHECK(final_off_ms >= 320 && final_off_ms <= 460);

    engine.stopThread();
}

void testSequencerEngineWithMockBackend() {
    using namespace midiseq;
    MockMidiBackend mock;
    SequencerEngine engine(mock);

    SequenceData seq;
    seq.loop_length_ticks = 2 * kPPQ;  // 2 beats
    seq.looping = true;
    // Ch 0 long sustained note for mute flush verification
    seq.notes.push_back({1, 0, 1800, 0, 60, 100, 0});
    // Ch 1 short pulse
    seq.notes.push_back({2, 0, 400, 1, 48, 110, 0});

    engine.setBpm(240.0);  // 4 beats/sec -> 2 beats loop = 500ms
    engine.setSendMidiClock(true);
    engine.setSequence(seq);

    CHECK(engine.startThread());
    engine.play();
    std::this_thread::sleep_for(std::chrono::milliseconds(160));

    CHECK(engine.isPlaying());
    CHECK(engine.currentTick() > 0);

    // Mute channel 0 mid-playback -> should flush its ringing note immediately
    engine.setChannelMute(0, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    engine.setChannelMute(0, false);

    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    engine.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    engine.stopThread();

    CHECK(!engine.isPlaying());
    CHECK(engine.activeNoteCount() == 0);

    const auto sent = mock.snapshotSent();
    int starts = 0;
    int stops = 0;
    int clocks = 0;
    int net_notes[kNumChannels][kNumNotes]{};

    for (const auto& m : sent) {
        if (m.type == MidiEventType::Start) ++starts;
        else if (m.type == MidiEventType::Stop) ++stops;
        else if (m.type == MidiEventType::Clock) ++clocks;
        else if (m.type == MidiEventType::NoteOn && m.data2 > 0) ++net_notes[m.channel][m.data1];
        else if (m.type == MidiEventType::NoteOff ||
                 (m.type == MidiEventType::NoteOn && m.data2 == 0)) --net_notes[m.channel][m.data1];
    }

    CHECK(starts >= 1);
    CHECK(stops >= 1);
    CHECK(clocks > 5);
    CHECK(net_notes[0][60] == 0);
    CHECK(net_notes[1][48] == 0);
}

void testAlsaBackendOpenClose() {
    using namespace midiseq;

    int c = -1;
    int p = -1;
    CHECK(AlsaMidiBackend::parsePortAddress("128:0", c, p) && c == 128 && p == 0);
    CHECK(!AlsaMidiBackend::parsePortAddress("bad", c, p));
    CHECK(!AlsaMidiBackend::parsePortAddress("999:0", c, p));

    if (access("/dev/snd/seq", R_OK | W_OK) != 0) {
        std::cout << "[SKIP] /dev/snd/seq not accessible; skipping live ALSA sequencer check.\n";
        return;
    }

    AlsaMidiBackend backend;
    std::string err;
    CHECK(backend.open("midiseq_test", &err));
    if (!backend.isOpen()) {
        std::cerr << "ALSA open error: " << err << "\n";
        return;
    }
    CHECK(backend.clientId() >= 0);
    CHECK(backend.outputPortId() >= 0);
    CHECK(backend.inputPortId() >= 0);

    const auto outs = backend.listOutputDestinations();
    const auto ins = backend.listInputSources();
    CHECK(!outs.empty() || !ins.empty());

    // Direct unsubscribed send should succeed cleanly without errors
    CHECK(backend.sendDirect(MidiMessage::noteOn(0, 60, 80), false));
    CHECK(backend.sendDirect(MidiMessage::noteOff(0, 60, 0), true));

    backend.close();
    CHECK(!backend.isOpen());
}

}  // namespace

void testSameTickBankProgramPriority() {
    using namespace midiseq;
    SequenceData seq;
    seq.loop_length_ticks = kPPQ * 4;
    seq.notes.push_back({1, 0, kPPQ, 0, 60, 100, 0});
    seq.extra_events.push_back({0, MidiMessage::noteOff(0, 60, 0)});
    seq.extra_events.push_back({0, MidiMessage::cc(0, 74, 80)});
    seq.extra_events.push_back({0, MidiMessage::pitchBend(0, 512)});
    seq.extra_events.push_back({0, MidiMessage::programChange(0, 12)});
    seq.extra_events.push_back({0, MidiMessage::cc(0, 32, 3)});
    seq.extra_events.push_back({0, MidiMessage::cc(0, 0, 64)});

    const auto compiled = CompiledPlaybackBuffer::compile(seq);
    CHECK(compiled.events.size() == 8);  // 6 extra + NoteOn + NoteOff at kPPQ
    CHECK(compiled.events[0].tick == 0 && compiled.events[0].msg.type == MidiEventType::NoteOff);
    CHECK(compiled.events[1].tick == 0 && compiled.events[1].msg.type == MidiEventType::ControlChange &&
          compiled.events[1].msg.data1 == 0 && compiled.events[1].msg.data2 == 64);
    CHECK(compiled.events[2].tick == 0 && compiled.events[2].msg.type == MidiEventType::ControlChange &&
          compiled.events[2].msg.data1 == 32 && compiled.events[2].msg.data2 == 3);
    CHECK(compiled.events[3].tick == 0 && compiled.events[3].msg.type == MidiEventType::ProgramChange &&
          compiled.events[3].msg.data1 == 12);
    CHECK(compiled.events[4].tick == 0 && compiled.events[4].msg.type == MidiEventType::ControlChange &&
          compiled.events[4].msg.data1 == 74 && compiled.events[4].msg.data2 == 80);
    CHECK(compiled.events[5].tick == 0 && compiled.events[5].msg.type == MidiEventType::PitchBend);
    CHECK(compiled.events[6].tick == 0 && compiled.events[6].msg.type == MidiEventType::NoteOn);
}

void testBatch1StabilityRegressions() {
    using namespace midiseq;

    // 1. NaN / Inf BPM guards in ticksPerSecond() and SequencerEngine::setBpm()
    const double tps_nan = ticksPerSecond(std::numeric_limits<double>::quiet_NaN());
    const double tps_inf = ticksPerSecond(std::numeric_limits<double>::infinity());
    CHECK(std::isfinite(tps_nan) && tps_nan > 0.0);
    CHECK(std::isfinite(tps_inf) && tps_inf > 0.0);

    MockMidiBackend mock;
    SequencerEngine engine(mock);
    engine.setBpm(120.0);
    engine.setBpm(std::numeric_limits<double>::quiet_NaN());
    CHECK(std::isfinite(engine.bpm()) && engine.bpm() > 0.0);
    engine.setBpm(240.0);
    engine.setSendMidiClock(false);

    // 2. CC64 sustain pedal flush (CC64=0) on stop and mute
    {
        SequenceData seq;
        seq.loop_length_ticks = 4 * kPPQ;
        seq.looping = false;
        seq.extra_events.push_back({0, MidiMessage::cc(0, 64, 127)});
        seq.notes.push_back({1, 0, 2 * kPPQ, 0, 60, 100, 0});

        mock.clearSent();
        engine.setSequence(seq);
        engine.setPosition(0);
        CHECK(engine.startThread());
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        engine.setChannelMute(0, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        const auto after_mute = mock.snapshotSent();
        bool saw_sustain_off_mute = false;
        for (const auto& m : after_mute) {
            if (m.type == MidiEventType::ControlChange && m.channel == 0 && m.data1 == 64 && m.data2 == 0) {
                saw_sustain_off_mute = true;
            }
        }
        CHECK(saw_sustain_off_mute);

        // Also verify sustain flush on stop()
        engine.setChannelMute(0, false);
        mock.clearSent();
        engine.setPosition(0);
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        const auto after_stop = mock.snapshotSent();
        bool saw_sustain_off_stop = false;
        for (const auto& m : after_stop) {
            if (m.type == MidiEventType::ControlChange && m.channel == 0 && m.data1 == 64 && m.data2 == 0) {
                saw_sustain_off_stop = true;
            }
        }
        CHECK(saw_sustain_off_stop);
        engine.stopThread();
    }

    // 3. Muted channel passes through CC0 (Bank MSB) and CC32 (Bank LSB) while suppressing NoteOn
    {
        SequenceData seq;
        seq.loop_length_ticks = 4 * kPPQ;
        seq.looping = false;
        seq.extra_events.push_back({0, MidiMessage::cc(0, 0, 64)});
        seq.extra_events.push_back({0, MidiMessage::cc(0, 32, 3)});
        seq.notes.push_back({1, 0, kPPQ, 0, 64, 100, 0});

        mock.clearSent();
        engine.setChannelMute(0, true);
        engine.setSequence(seq);
        engine.setPosition(0);
        CHECK(engine.startThread());
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        engine.stopThread();
        engine.setChannelMute(0, false);

        const auto sent = mock.snapshotSent();
        bool saw_cc0 = false, saw_cc32 = false, saw_note = false;
        for (const auto& m : sent) {
            if (m.type == MidiEventType::ControlChange && m.channel == 0 && m.data1 == 0 && m.data2 == 64) {
                saw_cc0 = true;
            } else if (m.type == MidiEventType::ControlChange && m.channel == 0 && m.data1 == 32 && m.data2 == 3) {
                saw_cc32 = true;
            } else if (m.type == MidiEventType::NoteOn && m.channel == 0 && m.data2 > 0) {
                saw_note = true;
            }
        }
        CHECK(saw_cc0);
        CHECK(saw_cc32);
        CHECK(!saw_note);
    }

    // 4. Loop range wrap when starting at position >= loop_end snaps to loop_start without bursting pre-loop events
    {
        SequenceData seq;
        seq.loop_length_ticks = 16 * kPPQ;
        seq.looping = true;
        // Pre-loop note at tick 0 (must NOT burst when wrapping from >= loop_end to loop_start)
        seq.notes.push_back({1, 0, 240, 0, 36, 100, 0});
        // In-loop note at loop_start (4 * kPPQ)
        seq.notes.push_back({2, 4 * kPPQ, 240, 0, 60, 100, 0});

        mock.clearSent();
        engine.setSequence(seq);
        engine.setLoopRange(true, 4 * kPPQ, 8 * kPPQ);
        engine.setPosition(10 * kPPQ);
        CHECK(engine.startThread());
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        engine.stopThread();

        const auto sent = mock.snapshotSent();
        bool saw_pre_loop_note = false;
        bool saw_in_loop_note = false;
        for (const auto& m : sent) {
            if (m.type == MidiEventType::NoteOn && m.data2 > 0) {
                if (m.data1 == 36) saw_pre_loop_note = true;
                if (m.data1 == 60) saw_in_loop_note = true;
            }
        }
        CHECK(!saw_pre_loop_note);
        CHECK(saw_in_loop_note);
    }

    // 5. RT tempo map speeds up playback & seek chases prior CC11 state
    {
        SequenceData seq;
        seq.loop_length_ticks = 8 * kPPQ;
        seq.looping = false;
        seq.tempo_events.push_back({0, 400.0});
        seq.extra_events.push_back({0, MidiMessage::cc(0, 11, 42)});
        seq.extra_events.push_back({2 * kPPQ, MidiMessage::cc(0, 11, 10)});
        seq.notes.push_back({1, 0, kPPQ / 2, 0, 60, 100, 0});

        mock.clearSent();
        engine.setBpm(120.0);
        engine.setSequence(seq);
        engine.setPosition(0);
        CHECK(engine.startThread());
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        CHECK(engine.effectiveBpm() >= 390.0);
        // Seek past tick 2*kPPQ -> chases CC11 = 10
        engine.setPosition(3 * kPPQ);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        engine.stopThread();

        bool saw_chase_10 = false;
        for (const auto& m : mock.snapshotSent()) {
            if (m.type == MidiEventType::ControlChange && m.channel == 0 &&
                m.data1 == 11 && m.data2 == 10) {
                saw_chase_10 = true;
            }
        }
        CHECK(saw_chase_10);
    }
}

void testMetronomeRecLiveGatingAndModes() {
    using namespace midiseq;

    SequenceData empty_loop;
    empty_loop.loop_length_ticks = 4 * kPPQ;  // 1 bar
    empty_loop.looping = true;

    // 1. General playback (Rec Live disarmed) -> 0 Audio clicks and 0 Ch10 Hi-Hat notes
    {
        MockMidiBackend mock;
        SequencerEngine engine(mock);
        engine.setAudioMetronomeOutputEnabled(false);
        engine.setSendMidiClock(false);
        engine.setBpm(240.0);  // 250 ms/beat -> 1000 ms/bar
        engine.setSequence(empty_loop);
        engine.setMetronomeMode(MetronomeMode::Audio);
        engine.setMetronomeVolumePercent(75);
        engine.setCountInBars(0);
        engine.setLiveRecordingActive(false);
        engine.startThread();
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        CHECK(engine.metronomeAudioClickCount() == 0);

        mock.clearSent();
        engine.setMetronomeMode(MetronomeMode::MidiCh10HiHat);
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        engine.stopThread();
        int hh_notes = 0;
        for (const auto& m : mock.snapshotSent()) {
            if (m.type == MidiEventType::NoteOn && m.channel == 9 && m.data1 == 42) {
                ++hh_notes;
            }
        }
        CHECK(hh_notes == 0);
    }

    // 2. Mode Off with Rec Live armed -> 0 Audio clicks and 0 Ch10 notes
    {
        MockMidiBackend mock;
        SequencerEngine engine(mock);
        engine.setAudioMetronomeOutputEnabled(false);
        engine.setSendMidiClock(false);
        engine.setBpm(240.0);
        engine.setSequence(empty_loop);
        engine.setMetronomeMode(MetronomeMode::Off);
        engine.setCountInBars(0);
        engine.setLiveRecordingActive(true);
        engine.startThread();
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        engine.stopThread();
        CHECK(engine.metronomeAudioClickCount() == 0);
        int hh_notes = 0;
        for (const auto& m : mock.snapshotSent()) {
            if (m.type == MidiEventType::NoteOn && m.channel == 9 && m.data1 == 42) {
                ++hh_notes;
            }
        }
        CHECK(hh_notes == 0);
    }

    // 3. Audio mode with Rec Live armed -> accents on beat 1, normal on beats 2..4, volume 0% silences
    {
        MockMidiBackend mock;
        SequencerEngine engine(mock);
        engine.setAudioMetronomeOutputEnabled(false);
        engine.setSendMidiClock(false);
        engine.setBpm(360.0);  // ~167 ms/beat, ~667 ms/bar
        engine.setSequence(empty_loop);
        engine.setMetronomeMode(MetronomeMode::Audio);
        engine.setMetronomeVolumePercent(80);
        engine.setCountInBars(0);
        engine.setLiveRecordingActive(true);
        engine.startThread();
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(850));  // >= 5 beats (crosses bar boundary)
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const uint64_t clicks = engine.metronomeAudioClickCount();
        const uint64_t accents = engine.metronomeAudioAccentCount();
        CHECK(clicks >= 4);
        CHECK(accents >= 1);
        CHECK(clicks > accents);
        CHECK(engine.metronomeLastAudioVolumePct() == 80);

        engine.resetMetronomeTelemetry();
        engine.setMetronomeVolumePercent(0);
        engine.setPosition(0);
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        engine.stopThread();
        CHECK(engine.metronomeAudioClickCount() == 0);
    }

    // 4. MidiCh10HiHat mode (Option 1: Closed HH 42, vel 50%, bypass Mute/Solo, NoteOff cleanup, live disarm)
    {
        MockMidiBackend mock;
        SequencerEngine engine(mock);
        engine.setAudioMetronomeOutputEnabled(false);
        engine.setSendMidiClock(false);
        engine.setBpm(360.0);  // ~167 ms/beat
        engine.setSequence(empty_loop);
        engine.setMetronomeMode(MetronomeMode::MidiCh10HiHat);
        engine.setMetronomeVolumePercent(50);
        engine.setChannelMute(9, true);  // Explicitly mute Ch 10
        engine.setChannelSolo(0, true);  // Solo Ch 1
        engine.setCountInBars(0);
        engine.setLiveRecordingActive(true);
        engine.startThread();
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(600));  // ~3.6 beats (beat 0 accent + beats 1,2,3 normal)
        engine.setLiveRecordingActive(false);
        const size_t sent_at_disarm = mock.snapshotSent().size();
        std::this_thread::sleep_for(std::chrono::milliseconds(350));  // no new HH clicks should fire
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        engine.stopThread();

        const auto all = mock.snapshotSent();
        std::vector<uint8_t> hh_vels;
        int hh_offs = 0;
        for (size_t i = 0; i < all.size(); ++i) {
            const auto& m = all[i];
            if (m.channel == 9 && m.data1 == 42) {
                if (m.type == MidiEventType::NoteOn && m.data2 > 0) {
                    hh_vels.push_back(m.data2);
                    // No new NoteOn after disarm!
                    CHECK(i < sent_at_disarm);
                } else if (m.type == MidiEventType::NoteOff ||
                           (m.type == MidiEventType::NoteOn && m.data2 == 0)) {
                    ++hh_offs;
                }
            }
        }
        CHECK(hh_vels.size() >= 3);
        if (!hh_vels.empty()) {
            CHECK(hh_vels[0] == 60);  // round(120 * 0.5)
        }
        if (hh_vels.size() >= 2) {
            CHECK(hh_vels[1] == 40);  // round(80 * 0.5)
        }
        CHECK(hh_offs >= static_cast<int>(hh_vels.size()));
        CHECK(engine.activeNoteCount() == 0);
    }
}

void testCountInPreRollBehavior() {
    using namespace midiseq;

    SequenceData seq;
    seq.loop_length_ticks = 4 * kPPQ;
    seq.looping = true;
    seq.notes.push_back({1, 0, 200, 0, 60, 100, 0});  // C4 at tick 0 on Ch 1

    // 1. Non-Rec playback ignores Count-In
    {
        MockMidiBackend mock;
        SequencerEngine engine(mock);
        engine.setAudioMetronomeOutputEnabled(false);
        engine.setSendMidiClock(false);
        engine.setBpm(360.0);
        engine.setSequence(seq);
        engine.setMetronomeMode(MetronomeMode::Audio);
        engine.setCountInBars(1);
        engine.setLiveRecordingActive(false);
        engine.startThread();
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        CHECK(!engine.isCountingIn());
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        engine.stopThread();
        bool saw_c4 = false;
        for (const auto& m : mock.snapshotSent()) {
            if (m.type == MidiEventType::NoteOn && m.channel == 0 && m.data1 == 60) saw_c4 = true;
        }
        CHECK(saw_c4);
    }

    // 2. Rec armed + Metronome Off skips Count-In
    {
        MockMidiBackend mock;
        SequencerEngine engine(mock);
        engine.setAudioMetronomeOutputEnabled(false);
        engine.setSendMidiClock(false);
        engine.setBpm(360.0);
        engine.setSequence(seq);
        engine.setMetronomeMode(MetronomeMode::Off);
        engine.setCountInBars(1);
        engine.setLiveRecordingActive(true);
        engine.startThread();
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        CHECK(!engine.isCountingIn());
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        engine.stopThread();
    }

    // 3. Rec armed + Ch10 HH + 1 Bar Count-In delays song Note 0 until bar finishes
    {
        MockMidiBackend mock;
        SequencerEngine engine(mock);
        engine.setAudioMetronomeOutputEnabled(false);
        engine.setSendMidiClock(false);
        engine.setBpm(360.0);  // ~167 ms/beat -> ~667 ms/bar
        engine.setSequence(seq);
        engine.setMetronomeMode(MetronomeMode::MidiCh10HiHat);
        engine.setMetronomeVolumePercent(75);
        engine.setCountInBars(1);
        engine.setLiveRecordingActive(true);
        engine.startThread();
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(engine.isPlaying());
        CHECK(engine.isCountingIn());
        {
            bool c4_during_ci = false;
            int hh_during_ci = 0;
            for (const auto& m : mock.snapshotSent()) {
                if (m.type == MidiEventType::NoteOn && m.channel == 0 && m.data1 == 60) c4_during_ci = true;
                if (m.type == MidiEventType::NoteOn && m.channel == 9 && m.data1 == 42) ++hh_during_ci;
            }
            CHECK(!c4_during_ci);
            CHECK(hh_during_ci >= 1);
        }
        // Wait past 1 bar (~667 ms) so Count-In transitions seamlessly into playback
        std::this_thread::sleep_for(std::chrono::milliseconds(620));
        CHECK(!engine.isCountingIn());
        CHECK(engine.isPlaying());
        {
            bool c4_after_ci = false;
            for (const auto& m : mock.snapshotSent()) {
                if (m.type == MidiEventType::NoteOn && m.channel == 0 && m.data1 == 60) c4_after_ci = true;
            }
            CHECK(c4_after_ci);
        }
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));

        // 4. Mid-Count-In Stop cancels cleanly
        engine.setPosition(0);
        engine.setCountInBars(2);
        engine.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK(engine.isCountingIn());
        engine.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        CHECK(!engine.isCountingIn());
        CHECK(!engine.isPlaying());
        CHECK(engine.activeNoteCount() == 0);
        engine.stopThread();
    }
}

void testAudioSafetyBatchDefaultsAndKeepAlive() {
    using namespace midiseq;
    MockMidiBackend mock;
    SequencerEngine engine(mock);
    engine.setAudioMetronomeOutputEnabled(false);

    // P1-6: MIDI Clock (24 PPQ / 0xF8) defaults to OFF
    CHECK(!engine.sendMidiClock());
    engine.setSendMidiClock(true);
    CHECK(engine.sendMidiClock());
    engine.setSendMidiClock(false);
    CHECK(!engine.sendMidiClock());

    // P1-4: AudioMetronome keep-alive tracks Rec-Live armed + Audio mode
    CHECK(!engine.metronomeKeepAlive());
    engine.setMetronomeMode(MetronomeMode::Audio);
    CHECK(!engine.metronomeKeepAlive());
    engine.setLiveRecordingActive(true);
    CHECK(engine.metronomeKeepAlive());
    engine.setMetronomeMode(MetronomeMode::MidiCh10HiHat);
    CHECK(!engine.metronomeKeepAlive());
    engine.setMetronomeMode(MetronomeMode::Off);
    CHECK(!engine.metronomeKeepAlive());
    engine.setMetronomeMode(MetronomeMode::Audio);
    CHECK(engine.metronomeKeepAlive());
    engine.setLiveRecordingActive(false);
    CHECK(!engine.metronomeKeepAlive());
}

int main() {
    testActiveNoteTracker();
    testSpscRingBuffer();
    testCompiledPlaybackBuffer();
    testSameTickBankProgramPriority();
    testNoteDurationPlaybackAccuracy();
    testSequencerEngineWithMockBackend();
    testBatch1StabilityRegressions();
    testMetronomeRecLiveGatingAndModes();
    testCountInPreRollBehavior();
    testAudioSafetyBatchDefaultsAndKeepAlive();
    testAlsaBackendOpenClose();

    if (g_failures == 0) {
        std::cout << "All Phase 1 tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " test assertion(s) failed.\n";
    return 1;
}
