#include "midiseq/AlsaMidiBackend.hpp"
#include "midiseq/DemoSong.hpp"
#include "midiseq/MidiBlock.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/SequencerEngine.hpp"
#include "midiseq/Song.hpp"
#include "midiseq/TrackerProjection.hpp"
#include "midiseq/Types.hpp"

#include <algorithm>
#include <chrono>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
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
        inbox_.pop_front();
        return true;
    }

    void pushInput(const midiseq::MidiMessage& msg) {
        std::lock_guard<std::mutex> lock(mutex_);
        inbox_.push_back(msg);
    }

    std::vector<midiseq::MidiMessage> snapshotSent() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return sent_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<midiseq::MidiMessage> sent_;
    std::deque<midiseq::MidiMessage> inbox_;
};

void testTrackerProjectionLosslessRoundTrip() {
    using namespace midiseq;
    MidiBlock block("BLK1", "Poly Micro-Timing", 0, kPPQ * 4, 4);
    // Micro-timed note with non-zero delay (tick 265 = row 1 + 25)
    block.addNote(265, 317, 60, 97, 12, 0);
    // Simultaneous polyphonic chord on row 0
    block.addNote(0, 960, 60, 80, 0, 0);
    block.addNote(0, 960, 64, 82, 0, 0);
    block.addNote(0, 960, 67, 84, 0, 0);
    // Very short staccato note within one row
    block.addNote(480, 55, 72, 110, 0, 2);

    const TrackerGrid grid = TrackerProjection::fromBlock(block);
    CHECK(grid.num_columns >= 3);
    CHECK(grid.num_rows == 16);

    const MidiBlock roundtrip = TrackerProjection::toBlock(grid, block);
    auto orig_notes = block.notes();
    auto rt_notes = roundtrip.notes();
    CHECK(orig_notes.size() == rt_notes.size());

    auto byKey = [](const NoteEvent& a, const NoteEvent& b) {
        if (a.start_tick != b.start_tick) return a.start_tick < b.start_tick;
        if (a.channel != b.channel) return a.channel < b.channel;
        return a.pitch < b.pitch;
    };
    std::sort(orig_notes.begin(), orig_notes.end(), byKey);
    std::sort(rt_notes.begin(), rt_notes.end(), byKey);

    for (size_t i = 0; i < orig_notes.size(); ++i) {
        CHECK(orig_notes[i].start_tick == rt_notes[i].start_tick);
        CHECK(orig_notes[i].duration_tick == rt_notes[i].duration_tick);
        CHECK(orig_notes[i].channel == rt_notes[i].channel);
        CHECK(orig_notes[i].pitch == rt_notes[i].pitch);
        CHECK(orig_notes[i].velocity == rt_notes[i].velocity);
        CHECK(orig_notes[i].off_velocity == rt_notes[i].off_velocity);
    }

    CHECK(TrackerProjection::formatNoteName(60) == "C-4");
    CHECK(TrackerProjection::formatNoteName(61) == "C#4");
    CHECK(TrackerProjection::formatNoteName(69) == "A-4");
}

void testTrackerEditingOperations() {
    using namespace midiseq;
    MidiBlock block("ED1", "Edit Test", 0, kPPQ * 4, 4);
    const uint64_t id0 = TrackerProjection::putNoteAtCell(block, 0, 0, 60, 40, 0, 960);
    const uint64_t id1 = TrackerProjection::putNoteAtCell(block, 4, 0, 64, 40, 0, 240);
    const uint64_t id2 = TrackerProjection::putNoteAtCell(block, 8, 0, 67, 40, 0, 240);
    CHECK(id0 != 0 && id1 != 0 && id2 != 0);

    // Put NoteOff at row 2 -> note at row 0 should become 2 rows (480 ticks)
    CHECK(TrackerProjection::putNoteOffAtCell(block, 2, 0, 0));
    const NoteEvent* n0 = block.findNote(id0);
    CHECK(n0 != nullptr && n0->duration_tick == 480);

    // Velocity linear interpolation from 40 to 120 across rows 0..8
    TrackerProjection::interpolateVelocity(block, 0, 8, 0, 40, 120);
    CHECK(block.findNote(id0)->velocity == 40);
    CHECK(block.findNote(id1)->velocity == 80);
    CHECK(block.findNote(id2)->velocity == 120);

    // Clear row 4 col 0
    CHECK(TrackerProjection::clearCell(block, 4, 0));
    CHECK(block.notes().size() == 2);
}

void testScaleQuantizer() {
    using namespace midiseq;
    // C#4 (61) in C Major should snap down to C4 (60)
    CHECK(quantizePitchToScale(61, 0, ScaleType::Major) == 60);
    // F#4 (66) in C Major should snap down to F4 (65)
    CHECK(quantizePitchToScale(66, 0, ScaleType::Major) == 65);
    // E4 (64) is already in C Major
    CHECK(quantizePitchToScale(64, 0, ScaleType::Major) == 64);

    ScaleQuantizerProcessor qp;
    ProcessorContext ctx{120.0, 0, 0, ScaleType::Major};
    std::vector<TimedMidiMessage> out;
    qp.processInput(MidiMessage::noteOn(0, 61, 90), 0, ctx, out);
    CHECK(out.size() == 1 && out[0].msg.data1 == 60);

    out.clear();
    qp.processInput(MidiMessage::noteOff(0, 61, 0), 100, ctx, out);
    CHECK(out.size() == 1 && out[0].msg.type == MidiEventType::NoteOff && out[0].msg.data1 == 60);
}

void testChordGenerator() {
    using namespace midiseq;
    // Diatonic 7th in C Major: C4 -> {60, 64, 67, 71}, D4 -> {62, 65, 69, 72}
    ChordParams cp;
    cp.quality = ChordQuality::Diatonic7th;
    cp.root_key = 0;
    cp.scale = ScaleType::Major;
    cp.strum_ticks = 30;
    ChordGeneratorProcessor cg(cp);

    ProcessorContext ctx{120.0, 0, 0, ScaleType::Major};
    std::vector<TimedMidiMessage> out;
    cg.processInput(MidiMessage::noteOn(0, 60, 100), 0, ctx, out);
    CHECK(out.size() == 1 && out[0].msg.data1 == 60);  // First voice immediate

    cg.advance(0, 120, ctx, out);
    CHECK(out.size() == 4);
    CHECK(out[1].tick == 30 && out[1].msg.data1 == 64);
    CHECK(out[2].tick == 60 && out[2].msg.data1 == 67);
    CHECK(out[3].tick == 90 && out[3].msg.data1 == 71);

    // NoteOff releases all 4 tones
    std::vector<TimedMidiMessage> offs;
    cg.processInput(MidiMessage::noteOff(0, 60, 0), 500, ctx, offs);
    CHECK(offs.size() == 4);

    // Strum cancellation: release before strum tones fire
    out.clear();
    cg.processInput(MidiMessage::noteOn(0, 62, 90), 600, ctx, out);
    CHECK(out.size() == 1);
    cg.processInput(MidiMessage::noteOff(0, 62, 0), 610, ctx, out);
    CHECK(out.size() == 2 && out[1].msg.type == MidiEventType::NoteOff && out[1].msg.data1 == 62);
    out.clear();
    cg.advance(610, 800, ctx, out);
    CHECK(out.empty());  // Cancelled tones must NOT fire
}

void testArpeggiator() {
    using namespace midiseq;
    ArpParams ap;
    ap.mode = ArpMode::Up;
    ap.step_ticks = 240;  // 16th note
    ap.octaves = 2;
    ap.gate = 0.5;
    ap.latch = false;
    ArpeggiatorProcessor arp(ap);

    ProcessorContext ctx{120.0, 0, 0, ScaleType::Major};
    std::vector<TimedMidiMessage> out;
    arp.processInput(MidiMessage::noteOn(0, 60, 100), 0, ctx, out);
    arp.processInput(MidiMessage::noteOn(0, 64, 100), 0, ctx, out);
    arp.processInput(MidiMessage::noteOn(0, 67, 100), 0, ctx, out);

    // Advance 1 full bar (16 steps) — no wait, advance 6 steps (1440 ticks)
    arp.advance(0, 1440, ctx, out);
    std::vector<uint8_t> on_pitches;
    for (const auto& tm : out) {
        if (tm.msg.type == MidiEventType::NoteOn && tm.msg.data2 > 0) {
            on_pitches.push_back(tm.msg.data1);
        }
    }
    const std::vector<uint8_t> expected = {60, 64, 67, 72, 76, 79};
    CHECK(on_pitches == expected);

    // Release all held notes -> flush active notes cleanly
    std::vector<TimedMidiMessage> rel;
    arp.processInput(MidiMessage::noteOff(0, 60, 0), 1440, ctx, rel);
    arp.processInput(MidiMessage::noteOff(0, 64, 0), 1440, ctx, rel);
    arp.processInput(MidiMessage::noteOff(0, 67, 0), 1440, ctx, rel);
    std::vector<TimedMidiMessage> more;
    arp.advance(1440, 2000, ctx, more);
    for (const auto& tm : more) {
        CHECK(tm.msg.type != MidiEventType::NoteOn);
    }
}

void testProcessorChainNonDestructiveAndBake() {
    using namespace midiseq;
    MidiBlock block("ALG1", "Chord+Arp", 0, kPPQ * 4, 4);
    block.addNote(0, kPPQ * 4 - 10, 60, 95);  // Single trigger note C4

    ChordParams cp;
    cp.quality = ChordQuality::Major;
    ArpParams ap;
    ap.mode = ArpMode::Up;
    ap.step_ticks = kPPQ / 4;  // 240 ticks -> 16 steps in 1 bar
    ap.octaves = 1;
    ap.gate = 0.75;
    block.processors().add(std::make_unique<ChordGeneratorProcessor>(cp));
    block.processors().add(std::make_unique<ArpeggiatorProcessor>(ap));

    ProcessorContext ctx{120.0, 0, 0, ScaleType::Major};
    const auto effective = block.renderEffectiveNotes(ctx);
    CHECK(effective.size() == 16);
    // Source block remains untouched (non-destructive)
    CHECK(block.notes().size() == 1);
    CHECK(block.processors().size() == 2);

    // Bake converts generated notes into editable static notes and clears chain
    block.bakeProcessorsInPlace(ctx);
    CHECK(block.notes().size() == 16);
    CHECK(block.processors().empty());
}

void testSongMatrixCompilation() {
    using namespace midiseq;
    Song song;
    song.bpm = 120.0;
    song.root_key = 0;
    song.scale = ScaleType::Major;

    auto& dr = song.createBlock("DR1", "1-Bar Kick", 9, kPPQ * 4, 4);
    dr.addNote(0, 120, 36, 110);
    dr.addNote(kPPQ * 2, 120, 36, 110);

    auto& pad = song.createBlock("PD1", "Chord", 0, kPPQ * 4, 1);
    pad.addNote(0, kPPQ * 4 - 20, 60, 80);
    ChordParams cp;
    cp.quality = ChordQuality::Major;
    pad.processors().add(std::make_unique<ChordGeneratorProcessor>(cp));

    const size_t s0 = song.addStep(kPPQ * 8, "2 Bars");  // Tiles 1-bar blocks twice
    song.setCell(s0, 0, "PD1");
    song.setCell(s0, 9, "DR1");

    // Clone unique keeps original unchanged
    auto* pd2 = song.cloneBlockUnique("PD1", "PD2");
    CHECK(pd2 != nullptr);
    pd2->transpose(5);  // F4
    const size_t s1 = song.addStep(kPPQ * 4, "1 Bar");
    song.setCell(s1, 0, "PD2");

    CHECK(song.totalLengthTicks() == kPPQ * 12);

    const SequenceData seq = song.compileToSequence(true);
    CHECK(seq.loop_length_ticks == kPPQ * 12);
    // DR1: 2 hits/bar * 2 bars = 4 notes
    // PD1: 3 chord notes/bar * 2 bars = 6 notes
    // PD2: 3 chord notes/bar * 1 bar = 3 notes
    CHECK(seq.notes.size() == 13);
}

void testLiveMidiInArpeggiatorInEngine() {
    using namespace midiseq;
    MockMidiBackend mock;
    SequencerEngine engine(mock);
    engine.setBpm(240.0);  // 4 beats/sec -> 16th note = 62.5ms
    engine.setSongKeyScale(0, ScaleType::Major);

    auto live_chain = std::make_unique<ProcessorChain>();
    ChordParams cp;
    cp.quality = ChordQuality::Major;
    ArpParams ap;
    ap.mode = ArpMode::Up;
    ap.step_ticks = kPPQ / 4;
    ap.octaves = 1;
    ap.gate = 0.6;
    live_chain->add(std::make_unique<ChordGeneratorProcessor>(cp));
    live_chain->add(std::make_unique<ArpeggiatorProcessor>(ap));

    engine.setLiveProcessorChain(std::move(live_chain));
    engine.setLiveInputEnabled(true);
    CHECK(engine.startThread());

    // Transport is STOPPED; free-running live tick clock should still drive the arp!
    mock.pushInput(MidiMessage::noteOn(0, 60, 100));
    std::this_thread::sleep_for(std::chrono::milliseconds(260));
    mock.pushInput(MidiMessage::noteOff(0, 60, 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    engine.stopThread();

    CHECK(engine.activeNoteCount() == 0);

    const auto sent = mock.snapshotSent();
    std::set<uint8_t> note_ons_seen;
    int net_notes[kNumChannels][kNumNotes]{};
    int on_count = 0;

    for (const auto& m : sent) {
        if (m.type == MidiEventType::NoteOn && m.data2 > 0) {
            ++on_count;
            note_ons_seen.insert(m.data1);
            ++net_notes[m.channel][m.data1];
        } else if (m.type == MidiEventType::NoteOff ||
                   (m.type == MidiEventType::NoteOn && m.data2 == 0)) {
            --net_notes[m.channel][m.data1];
        }
    }

    CHECK(on_count >= 3);
    CHECK(note_ons_seen.count(60) == 1);
    CHECK(note_ons_seen.count(64) == 1);
    CHECK(note_ons_seen.count(67) == 1);
    for (int ch = 0; ch < kNumChannels; ++ch) {
        for (int p = 0; p < kNumNotes; ++p) {
            CHECK(net_notes[ch][p] == 0);
        }
    }
}

void testDemoSongAndAlsaDisconnect() {
    using namespace midiseq;
    const Song demo = buildDefaultDemoSong(120.0);
    CHECK(demo.steps.size() == 3);
    CHECK(demo.totalLengthTicks() == 12 * 4 * kPPQ);
    const SequenceData seq = demo.compileToSequence(true);
    CHECK(!seq.notes.empty());
    CHECK(seq.loop_length_ticks == 12 * 4 * kPPQ);

    // Connect, live-refresh from ALSA, case-insensitive lookup, and disconnect on Midi Through (14:0).
    AlsaMidiBackend backend;
    std::string err;
    if (backend.open("midiseq_disc_test", &err)) {
        AlsaPortInfo found;
        if (backend.findOutputDestination("midi through", "port-0", found)) {
            CHECK(found.client_id == 14 && found.port_id == 0);
            CHECK(!backend.isOutputConnected(14, 0));
            CHECK(backend.connectOutputTo(14, 0, &err));
            CHECK(backend.isOutputConnected(14, 0));
            backend.refreshConnectionsFromAlsa();
            CHECK(backend.isOutputConnected(14, 0));
            CHECK(backend.disconnectOutputFrom(14, 0, &err));
            CHECK(!backend.isOutputConnected(14, 0));
            backend.refreshConnectionsFromAlsa();
            CHECK(!backend.isOutputConnected(14, 0));
        }
        backend.close();
        CHECK(!backend.isOutputConnected(14, 0));
    }
}

}  // namespace

int main() {
    testTrackerProjectionLosslessRoundTrip();
    testTrackerEditingOperations();
    testScaleQuantizer();
    testChordGenerator();
    testArpeggiator();
    testProcessorChainNonDestructiveAndBake();
    testSongMatrixCompilation();
    testLiveMidiInArpeggiatorInEngine();
    testDemoSongAndAlsaDisconnect();

    if (g_failures == 0) {
        std::cout << "All Phase 2 tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " test assertion(s) failed.\n";
    return 1;
}
