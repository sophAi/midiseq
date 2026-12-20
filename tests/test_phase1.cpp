#include "midiseq/ActiveNoteTracker.hpp"
#include "midiseq/AlsaMidiBackend.hpp"
#include "midiseq/Pattern.hpp"
#include "midiseq/SequencerEngine.hpp"
#include "midiseq/SpscRingBuffer.hpp"
#include "midiseq/Types.hpp"

#include <unistd.h>

#include <chrono>
#include <iostream>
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

class MockMidiBackend final : public midiseq::IMidiBackend {
public:
    bool sendDirect(const midiseq::MidiMessage& msg, bool) override {
        std::lock_guard<std::mutex> lock(mutex_);
        sent_.push_back(msg);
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

private:
    mutable std::mutex mutex_;
    std::vector<midiseq::MidiMessage> sent_;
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

int main() {
    testActiveNoteTracker();
    testSpscRingBuffer();
    testCompiledPlaybackBuffer();
    testSequencerEngineWithMockBackend();
    testAlsaBackendOpenClose();

    if (g_failures == 0) {
        std::cout << "All Phase 1 tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " test assertion(s) failed.\n";
    return 1;
}
