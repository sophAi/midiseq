#include "midiseq/AlsaMidiBackend.hpp"
#include "midiseq/AsyncSongCompiler.hpp"
#include "midiseq/DemoSong.hpp"
#include "midiseq/MidiBlock.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/ProjectSerializer.hpp"
#include "midiseq/SequencerEngine.hpp"
#include "midiseq/Song.hpp"
#include "midiseq/TrackerProjection.hpp"
#include "midiseq/Types.hpp"

#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <map>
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

void testProcessorChainSlotOpsAndSummaries() {
    using namespace midiseq;
    ProcessorChain chain;
    ChordParams cp;
    cp.quality = ChordQuality::Diatonic7th;
    cp.inversion = 1;
    cp.drop2 = true;
    cp.strum_ticks = 20;
    ArpParams ap;
    ap.mode = ArpMode::DownUp;
    ap.step_ticks = kPPQ / 4;
    ap.octaves = 2;
    ap.step_mask = 0xEBEB;
    ScaleQuantizerParams sqp;
    sqp.follow_song_scale = false;
    sqp.root_key = 2;
    sqp.scale = ScaleType::Dorian;

    CHECK(chain.insert(0, std::make_unique<ChordGeneratorProcessor>(cp)));
    CHECK(chain.insert(1, std::make_unique<ArpeggiatorProcessor>(ap)));
    CHECK(chain.insert(1, std::make_unique<ScaleQuantizerProcessor>(sqp)));  // Chord -> Scale -> Arp
    CHECK(!chain.insert(0, nullptr));
    CHECK(chain.size() == 3);
    CHECK(chain.stage(0)->name() == "ChordGenerator");
    CHECK(chain.stage(1)->name() == "ScaleQuantizer");
    CHECK(chain.stage(2)->name() == "Arpeggiator");

    const std::string chord_sum = summarizeProcessor(*chain.stage(0));
    const std::string scale_sum = summarizeProcessor(*chain.stage(1));
    const std::string arp_sum = summarizeProcessor(*chain.stage(2));
    CHECK(chord_sum.find("Diatonic 7th") != std::string::npos);
    CHECK(chord_sum.find("Drop2") != std::string::npos);
    CHECK(scale_sum.find("D Dorian") != std::string::npos);
    CHECK(arp_sum.find("Down-Up") != std::string::npos);
    CHECK(arp_sum.find("EBEB") != std::string::npos);

    CHECK(chain.move(2, 0));  // Arp -> Chord -> Scale
    CHECK(chain.stage(0)->name() == "Arpeggiator");
    CHECK(chain.stage(1)->name() == "ChordGenerator");
    CHECK(chain.stage(2)->name() == "ScaleQuantizer");

    CHECK(chain.duplicate(1));  // duplicate ChordGenerator
    CHECK(chain.size() == 4);
    CHECK(chain.stage(2)->name() == "ChordGenerator");

    CHECK(chain.remove(2));
    CHECK(chain.size() == 3);
    CHECK(!chain.remove(99));
    CHECK(!chain.move(0, 99));
}

void testSongClipsAndBlockPoolOps() {
    using namespace midiseq;
    Song song;
    song.bpm = 120.0;
    song.root_key = 0;
    song.scale = ScaleType::Major;

    auto& dr = song.createBlock("DR1", "Kick", 9, kPPQ * 4, 4);
    dr.addNote(0, 120, 36, 110);
    dr.addNote(kPPQ * 2, 120, 36, 110);

    auto& ch = song.createBlock("CH1", "Chord", 0, kPPQ * 4, 1);
    ch.addNote(0, kPPQ * 4 - 20, 60, 90);
    ChordParams cp;
    cp.quality = ChordQuality::Major;
    ch.processors().add(std::make_unique<ChordGeneratorProcessor>(cp));

    song.createBlock("UN1", "Unused", 1, kPPQ * 4, 4);

    // Free-placement clips: non-bar start, tiled long clip, trimmed short clip
    const uint64_t c1 = song.addClip(9, "DR1", kPPQ, kPPQ * 8);   // starts beat 2, tiled 2 bars (4 hits)
    const uint64_t c2 = song.addClip(9, "DR1", kPPQ * 10, kPPQ);  // trimmed to 1 beat (1 hit)
    const uint64_t c3 = song.addClip(0, "CH1", 0, 0);             // natural 1 bar (3 chord notes)
    CHECK(song.hasClips());
    CHECK(c1 != 0 && c2 != 0 && c3 != 0);
    CHECK(song.totalLengthTicks() == kPPQ * 11);

    const SequenceData seq = song.compileToSequence(false);
    CHECK(seq.notes.size() == 8);  // 4 + 1 + 3

    CHECK(song.countBlockUsage("DR1") == 2);
    CHECK(song.countBlockUsage("CH1") == 1);
    CHECK(song.countBlockUsage("UN1") == 0);
    const auto unused = song.unusedBlockIds();
    CHECK(unused.size() == 1 && unused[0] == "UN1");

    // Audition single algorithmic block
    const SequenceData aud = song.compileBlockAuditionSequence("CH1");
    CHECK(aud.looping && aud.loop_length_ticks == kPPQ * 4);
    CHECK(aud.notes.size() == 3);

    // Render to new static block leaving source algorithmic block intact
    auto* rendered = song.renderBlockToNew("CH1", "CH1_R");
    CHECK(rendered != nullptr);
    CHECK(rendered->processors().empty());
    CHECK(rendered->notes().size() == 3);
    CHECK(!song.findBlock("CH1")->processors().empty());

    // Move/resize clip & clone unique
    CHECK(song.moveResizeClip(c2, 9, kPPQ * 12, kPPQ * 2));
    CHECK(song.totalLengthTicks() == kPPQ * 14);
    const uint64_t split_right = song.splitClip(c1, kPPQ * 5);  // c1=[1..9] -> [1..5] + [5..9]
    CHECK(split_right != 0);
    CHECK(song.findClip(c1)->length_ticks == kPPQ * 4);
    CHECK(song.findClip(split_right)->start_tick == kPPQ * 5);
    CHECK(song.findClip(split_right)->length_ticks == kPPQ * 4);
    CHECK(song.splitClip(c1, kPPQ) == 0);       // boundary rejected
    CHECK(song.splitClip(c1, kPPQ * 20) == 0);  // out-of-range rejected
    CHECK(song.removeClip(split_right));

    auto* cloned_clip = song.cloneClipUnique(c2, "DR_ALT");
    CHECK(cloned_clip != nullptr && cloned_clip->block_id == "DR_ALT");
    CHECK(song.countBlockUsage("DR1") == 1);
    CHECK(song.countBlockUsage("DR_ALT") == 1);

    // Rename updates clip references
    CHECK(song.renameBlock("DR1", "DR_MAIN"));
    CHECK(song.findBlock("DR1") == nullptr);
    CHECK(song.findBlock("DR_MAIN") != nullptr);
    CHECK(song.findClip(c1)->block_id == "DR_MAIN");
    CHECK(!song.renameBlock("DR_MAIN", "CH1"));  // collision rejected

    // Delete removes block and referencing clips
    CHECK(song.deleteBlock("DR_MAIN"));
    CHECK(song.findClip(c1) == nullptr);
    CHECK(song.countBlockUsage("DR_MAIN") == 0);
}

void testEngineDefaultMidiThru() {
    using namespace midiseq;
    MockMidiBackend mock;
    SequencerEngine engine(mock);
    CHECK(engine.midiThru() == true);  // Default ON
    CHECK(engine.startThread());

    mock.pushInput(MidiMessage::noteOn(2, 60, 100));
    mock.pushInput(MidiMessage::noteOff(2, 60, 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(40));

    // Re-channelize MIDI Thru to selected channel 5
    engine.setRecordMonitorChannel(5);
    mock.pushInput(MidiMessage::noteOn(0, 64, 96));
    mock.pushInput(MidiMessage::cc(0, 74, 80));
    mock.pushInput(MidiMessage::pitchBend(0, 1024));
    mock.pushInput(MidiMessage::noteOff(0, 64, 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(40));

    // Regression: calling setSequence() while a live MIDI Thru key is held
    // must NOT send a premature NoteOff for that key.
    engine.setMidiThru(true);
    engine.setRecordMonitorChannel(4);
    mock.pushInput(MidiMessage::noteOn(0, 69, 100));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const size_t before_swap = mock.snapshotSent().size();
    SequenceData seq;
    seq.looping = true;
    seq.loop_length_ticks = kPPQ * 4;
    engine.setSequence(seq);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    {
        const auto mid_sent = mock.snapshotSent();
        for (size_t i = before_swap; i < mid_sent.size(); ++i) {
            const auto& m = mid_sent[i];
            const bool premature_off = (m.data1 == 69 &&
                                        (m.type == MidiEventType::NoteOff ||
                                         (m.type == MidiEventType::NoteOn && m.data2 == 0)));
            CHECK(!premature_off);
        }
    }
    mock.pushInput(MidiMessage::noteOff(0, 69, 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    // Disable MIDI Thru and verify subsequent events are not echoed
    engine.setMidiThru(false);
    CHECK(engine.midiThru() == false);
    mock.pushInput(MidiMessage::noteOn(2, 67, 100));
    mock.pushInput(MidiMessage::noteOff(2, 67, 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    engine.stopThread();

    const auto sent = mock.snapshotSent();
    bool saw_60 = false;
    bool saw_64_ch5 = false;
    bool saw_cc_ch5 = false;
    bool saw_pb_ch5 = false;
    bool saw_67 = false;
    for (const auto& m : sent) {
        if (m.type == MidiEventType::NoteOn && m.data2 > 0) {
            if (m.data1 == 60 && m.channel == 2) saw_60 = true;
            if (m.data1 == 64 && m.channel == 5) saw_64_ch5 = true;
            if (m.data1 == 67) saw_67 = true;
        } else if (m.type == MidiEventType::ControlChange && m.data1 == 74 && m.channel == 5) {
            saw_cc_ch5 = true;
        } else if (m.type == MidiEventType::PitchBend && m.pitch_bend == 1024 && m.channel == 5) {
            saw_pb_ch5 = true;
        }
    }
    CHECK(saw_60);
    CHECK(saw_64_ch5);
    CHECK(saw_cc_ch5);
    CHECK(saw_pb_ch5);
    CHECK(!saw_67);
}

void testEngineLoopRangeAndRecordedMidiIn() {
    using namespace midiseq;
    MockMidiBackend mock;
    SequencerEngine engine(mock);
    engine.setBpm(240.0);  // 4 beats/sec -> 1 beat = 250ms
    engine.setSendMidiClock(false);

    SequenceData seq;
    seq.looping = true;
    seq.loop_length_ticks = kPPQ * 4;
    seq.notes.push_back({1, 0, 200, 0, 48, 100, 0});            // Outside loop (before start)
    seq.notes.push_back({2, kPPQ, 300, 0, 60, 100, 0});         // Inside loop [960, 1920)
    seq.notes.push_back({3, kPPQ * 3, 200, 0, 72, 100, 0});     // Outside loop (after end)
    engine.setSequence(seq);
    engine.setLoopRange(true, kPPQ, kPPQ * 2);  // [960, 1920) -> 250ms per loop
    engine.setRecordMonitorChannel(3);
    CHECK(engine.loopRangeEnabled());
    CHECK(engine.startThread());

    engine.play();
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    mock.pushInput(MidiMessage::noteOn(0, 64, 105));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    mock.pushInput(MidiMessage::noteOff(0, 64, 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(220));
    engine.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    engine.stopThread();

    CHECK(engine.activeNoteCount() == 0);

    // Check recorded MIDI In queue got timestamped events within loop range [960, 1920)
    TimedMidiMessage tm;
    int rec_on = 0;
    int rec_off = 0;
    while (engine.popRecordedMidiIn(tm)) {
        if (tm.msg.type == MidiEventType::NoteOn && tm.msg.data1 == 64 && tm.msg.data2 > 0) {
            ++rec_on;
            CHECK(tm.tick >= kPPQ && tm.tick < kPPQ * 2);
        } else if (tm.msg.type == MidiEventType::NoteOff && tm.msg.data1 == 64) {
            ++rec_off;
        }
    }
    CHECK(rec_on == 1 && rec_off == 1);

    // Verify only pitch 60 (inside loop) and monitored pitch 64 on ch 3 were emitted
    const auto sent = mock.snapshotSent();
    bool saw_60 = false;
    bool saw_48 = false;
    bool saw_72 = false;
    bool saw_mon_ch3 = false;
    for (const auto& m : sent) {
        if (m.type == MidiEventType::NoteOn && m.data2 > 0) {
            if (m.data1 == 60) saw_60 = true;
            if (m.data1 == 48) saw_48 = true;
            if (m.data1 == 72) saw_72 = true;
            if (m.data1 == 64 && m.channel == 3) saw_mon_ch3 = true;
        }
    }
    CHECK(saw_60);
    CHECK(!saw_48);
    CHECK(!saw_72);
    CHECK(saw_mon_ch3);
}

void testChordVariationVoicingsAndVoiceLeading() {
    using namespace midiseq;
    auto pcSet = [](const std::vector<uint8_t>& pitches) {
        std::set<int> s;
        for (uint8_t p : pitches) s.insert(static_cast<int>(p) % 12);
        return s;
    };
    auto totalMotion = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        int sum = 0;
        for (uint8_t p : a) {
            int best = 999;
            for (uint8_t q : b) best = std::min(best, std::abs(int(p) - int(q)));
            sum += best;
        }
        return sum;
    };

    const std::vector<uint8_t> cmaj7 = {60, 64, 67, 71};
    const std::set<int> cmaj7_pcs = {0, 4, 7, 11};
    const std::vector<uint8_t> c_triad = {60, 64, 67};
    const std::set<int> c_pcs = {0, 4, 7};

    // 1. All 8 voicing styles preserve chord pitch classes (Shell omits 5th).
    for (int i = 0; i <= static_cast<int>(VoicingStyle::GuitarFretboard); ++i) {
        ChordVariationParams p;
        p.style = static_cast<VoicingStyle>(i);
        p.min_pitch = 48;
        p.max_pitch = 79;
        p.guitar_min_fret = 0;
        p.guitar_max_fret = 5;
        const auto out = ChordVariationProcessor::computeVoicing(cmaj7, p);
        CHECK(!out.empty());
        const auto out_pcs = pcSet(out);
        if (p.style == VoicingStyle::Shell) {
            CHECK(out_pcs.count(0) && out_pcs.count(4) && out_pcs.count(11) && !out_pcs.count(7));
        } else if (p.style == VoicingStyle::GuitarFretboard) {
            CHECK(out.size() >= 3);
            for (int pc : out_pcs) CHECK(cmaj7_pcs.count(pc) > 0);
        } else {
            CHECK(out_pcs == cmaj7_pcs);
        }
    }

    // Specific structural checks: Drop-2 wider than Close; PianoSplit LH < RH; Guitar open C/G/Am playable
    {
        ChordVariationParams close_p; close_p.style = VoicingStyle::Close;
        ChordVariationParams drop2_p; drop2_p.style = VoicingStyle::Drop2;
        ChordVariationParams drop3_p; drop3_p.style = VoicingStyle::Drop3;
        ChordVariationParams d24_p;   d24_p.style = VoicingStyle::Drop2And4;
        ChordVariationParams ps_p;    ps_p.style = VoicingStyle::PianoSplit;
        const auto vc = ChordVariationProcessor::computeVoicing(cmaj7, close_p);
        const auto vd2 = ChordVariationProcessor::computeVoicing(cmaj7, drop2_p);
        const auto vd3 = ChordVariationProcessor::computeVoicing(cmaj7, drop3_p);
        const auto vd24 = ChordVariationProcessor::computeVoicing(cmaj7, d24_p);
        const auto vps = ChordVariationProcessor::computeVoicing(cmaj7, ps_p);
        CHECK(vd2.back() - vd2.front() > vc.back() - vc.front());
        CHECK(vd3.back() - vd3.front() > vc.back() - vc.front());
        CHECK(vd24.back() - vd24.front() > vc.back() - vc.front());
        CHECK(vps.size() >= 4 && vps[1] - vps[0] >= 6);

        // Guitar fretboard on standard chords (C, F, G, Am, Dm7, G7) in 0..5 fret window
        ChordVariationParams gf_p;
        gf_p.style = VoicingStyle::GuitarFretboard;
        gf_p.guitar_min_fret = 0;
        gf_p.guitar_max_fret = 5;
        const std::vector<std::vector<uint8_t>> gchords = {
            {60, 64, 67}, {65, 69, 72}, {67, 71, 74},
            {57, 60, 64}, {62, 65, 69, 72}, {67, 71, 74, 77}
        };
        for (const auto& ch : gchords) {
            const auto vgf = ChordVariationProcessor::computeVoicing(ch, gf_p);
            CHECK(vgf.size() >= 3);
            const auto allowed = pcSet(ch);
            for (uint8_t note : vgf) CHECK(allowed.count(int(note) % 12) > 0);
        }
    }

    // 2. SmoothAll & SmoothKeepBass across C -> F -> G -> C
    {
        const std::vector<std::vector<uint8_t>> prog = {
            {60, 64, 67}, {65, 69, 72}, {67, 71, 74}, {60, 64, 67}
        };
        int raw_motion = 0;
        int smooth_motion = 0;
        int keepbass_motion = 0;
        ChordVariationParams sm_p; sm_p.style = VoicingStyle::Close; sm_p.voice_leading = VoiceLeadingMode::SmoothAll;
        ChordVariationParams kb_p; kb_p.style = VoicingStyle::Close; kb_p.voice_leading = VoiceLeadingMode::SmoothKeepBass;
        std::vector<uint8_t> prev_sm, prev_kb;
        for (size_t i = 0; i < prog.size(); ++i) {
            const auto vsm = ChordVariationProcessor::computeVoicing(prog[i], sm_p, prev_sm.empty() ? nullptr : &prev_sm);
            const auto vkb = ChordVariationProcessor::computeVoicing(prog[i], kb_p, prev_kb.empty() ? nullptr : &prev_kb);
            CHECK(pcSet(vsm) == pcSet(prog[i]));
            CHECK(pcSet(vkb) == pcSet(prog[i]));
            CHECK((vkb.front() % 12) == (prog[i].front() % 12));
            if (i > 0) {
                raw_motion += totalMotion(prog[i - 1], prog[i]);
                smooth_motion += totalMotion(prev_sm, vsm);
                keepbass_motion += totalMotion(prev_kb, vkb);
            }
            prev_sm = vsm;
            prev_kb = vkb;
        }
        CHECK(smooth_motion < raw_motion);
        CHECK(keepbass_motion <= raw_motion);
    }

    // 3. CycleInversions & SeededRandom determinism
    {
        ChordVariationParams cy_p;
        cy_p.style = VoicingStyle::Close;
        cy_p.variation_mode = VariationMode::CycleInversions;
        const auto v0 = ChordVariationProcessor::computeVoicing(c_triad, cy_p, nullptr, 0);
        const auto v1 = ChordVariationProcessor::computeVoicing(c_triad, cy_p, nullptr, 1);
        CHECK(v0 != v1);
        CHECK(pcSet(v0) == c_pcs && pcSet(v1) == c_pcs);

        ChordVariationParams rd_p;
        rd_p.style = VoicingStyle::Drop2;
        rd_p.variation_mode = VariationMode::SeededRandom;
        rd_p.random_seed = 424242;
        uint32_t s1 = rd_p.random_seed, s2 = rd_p.random_seed;
        const auto r1a = ChordVariationProcessor::computeVoicing(cmaj7, rd_p, nullptr, 0, &s1);
        const auto r1b = ChordVariationProcessor::computeVoicing(cmaj7, rd_p, nullptr, 0, &s1);
        const auto r2a = ChordVariationProcessor::computeVoicing(cmaj7, rd_p, nullptr, 0, &s2);
        const auto r2b = ChordVariationProcessor::computeVoicing(cmaj7, rd_p, nullptr, 0, &s2);
        CHECK(r1a == r2a && r1b == r2b);
    }

    // 4. ProcessorChain::renderNotes — exact tick, staggered cluster, 3-stage chain, solo passthrough
    {
        ProcessorContext ctx{120.0, 0, 0, ScaleType::Major};

        // Quantized hand-written chord (cluster_window_ticks = 0)
        MidiBlock qblk("QCV", "Quantized CV", 0, kPPQ * 4, 4);
        qblk.addNote(0, 960, 60, 90);
        qblk.addNote(0, 960, 64, 90);
        qblk.addNote(0, 960, 67, 90);
        qblk.addNote(0, 960, 71, 90);
        ChordVariationParams qcv;
        qcv.style = VoicingStyle::Shell;
        qcv.cluster_window_ticks = 0;
        qblk.processors().add(std::make_unique<ChordVariationProcessor>(qcv));
        const auto qout = qblk.renderEffectiveNotes(ctx);
        CHECK(qout.size() == 3);
        for (const auto& n : qout) CHECK(n.start_tick == 0);

        // Staggered human-played chord (C@0, E@5, G@9) with cluster_window_ticks = 15
        MidiBlock sblk("SCV", "Staggered CV", 0, kPPQ * 4, 4);
        sblk.addNote(0, 960, 60, 90);
        sblk.addNote(5, 960, 64, 90);
        sblk.addNote(9, 960, 67, 90);
        ChordVariationParams scv;
        scv.style = VoicingStyle::Open;
        scv.cluster_window_ticks = 15;
        sblk.processors().add(std::make_unique<ChordVariationProcessor>(scv));
        const auto sout = sblk.renderEffectiveNotes(ctx);
        CHECK(sout.size() == 3);
        std::vector<uint8_t> sp;
        for (const auto& n : sout) sp.push_back(n.pitch);
        CHECK(pcSet(sp) == c_pcs);
        CHECK(sout.back().pitch - sout.front().pitch >= 12);

        // 3-stage chain: ChordGenerator -> ChordVariation -> Arpeggiator
        MidiBlock cblk("CH3", "CG+CV+Arp", 0, kPPQ * 4, 4);
        cblk.addNote(0, kPPQ * 4 - 10, 60, 95);
        ChordParams cp; cp.quality = ChordQuality::Maj7;
        ChordVariationParams cvp; cvp.style = VoicingStyle::Drop2; cvp.cluster_window_ticks = 0;
        ArpParams ap; ap.mode = ArpMode::Up; ap.step_ticks = kPPQ / 4; ap.octaves = 1;
        cblk.processors().add(std::make_unique<ChordGeneratorProcessor>(cp));
        cblk.processors().add(std::make_unique<ChordVariationProcessor>(cvp));
        cblk.processors().add(std::make_unique<ArpeggiatorProcessor>(ap));
        const auto cout = cblk.renderEffectiveNotes(ctx);
        CHECK(cout.size() == 16);

        // Solo single-note passthrough (< 2 notes untouched)
        MidiBlock mblk("SOL", "Solo", 0, kPPQ * 4, 4);
        mblk.addNote(480, 480, 74, 88);
        mblk.processors().add(std::make_unique<ChordVariationProcessor>(scv));
        const auto mout = mblk.renderEffectiveNotes(ctx);
        CHECK(mout.size() == 1 && mout[0].pitch == 74);

        // Summary formatting
        ChordVariationProcessor sum_proc(scv);
        CHECK(!summarizeProcessor(sum_proc).empty());
    }
}

void testChordProgressionPipeline() {
    using namespace midiseq;
    ProcessorContext ctx{120.0, 0, 0, ScaleType::Major, 2};

    // 1. Empty 4-bar Block + AutoGrid PopAxis (1 Bar) -> 4 roots C3, G3, A3, F3 on block.default_channel
    {
        MidiBlock blk("CP_AUTO", "Auto Prog", 2, kPPQ * 16, 4);
        CHECK(blk.notes().empty());
        ChordProgressionParams cpp;
        cpp.source = ProgressionSource::Preset;
        cpp.trigger_mode = ProgressionTriggerMode::AutoGrid;
        cpp.preset = ProgressionPreset::PopAxis;
        cpp.follow_song_scale = true;
        cpp.chord_ticks = kPPQ * 4;
        cpp.base_octave = 3;
        cpp.velocity = 88;
        blk.processors().add(std::make_unique<ChordProgressionProcessor>(cpp));

        const auto out = blk.renderEffectiveNotes(ctx);
        CHECK(out.size() == 4);
        if (out.size() == 4) {
            CHECK(out[0].start_tick == 0 && out[0].pitch == 48 && out[0].channel == 2 && out[0].velocity == 88);
            CHECK(out[1].start_tick == kPPQ * 4 && out[1].pitch == 55 && out[1].channel == 2);
            CHECK(out[2].start_tick == kPPQ * 8 && out[2].pitch == 57 && out[2].channel == 2);
            CHECK(out[3].start_tick == kPPQ * 12 && out[3].pitch == 53 && out[3].channel == 2);
        }
    }

    // 2. 3-stage empty-Block pipeline: ChordProgression -> ChordGenerator (DiatonicTriad) -> ChordVariation (Drop2, SmoothAll)
    {
        MidiBlock blk("CP3", "3-Stage Auto", 0, kPPQ * 16, 4);
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::PopAxis;
        cpp.chord_ticks = kPPQ * 4;
        ChordParams cp;
        cp.quality = ChordQuality::DiatonicTriad;
        cp.follow_song_scale = true;
        ChordVariationParams cvp;
        cvp.style = VoicingStyle::Drop2;
        cvp.voice_leading = VoiceLeadingMode::SmoothAll;
        cvp.cluster_window_ticks = 0;

        blk.processors().add(std::make_unique<ChordProgressionProcessor>(cpp));
        blk.processors().add(std::make_unique<ChordGeneratorProcessor>(cp));
        blk.processors().add(std::make_unique<ChordVariationProcessor>(cvp));

        const auto out = blk.renderEffectiveNotes(ctx);
        CHECK(out.size() == 12);  // 4 bars x 3 notes
    }

    // 3. 4-stage empty-Block pipeline: ChordProgression -> ChordGenerator (Diatonic7th) -> ChordVariation -> Arpeggiator
    {
        MidiBlock blk("CP4", "4-Stage Auto", 0, kPPQ * 16, 4);
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::PopAxis;
        cpp.chord_ticks = kPPQ * 4;
        cpp.gate = 0.9;
        ChordParams cp;
        cp.quality = ChordQuality::Diatonic7th;
        cp.follow_song_scale = true;
        ChordVariationParams cvp;
        cvp.style = VoicingStyle::Drop2;
        cvp.voice_leading = VoiceLeadingMode::SmoothAll;
        cvp.cluster_window_ticks = 0;
        ArpParams ap;
        ap.mode = ArpMode::Up;
        ap.step_ticks = kPPQ / 4;
        ap.octaves = 1;

        blk.processors().add(std::make_unique<ChordProgressionProcessor>(cpp));
        blk.processors().add(std::make_unique<ChordGeneratorProcessor>(cp));
        blk.processors().add(std::make_unique<ChordVariationProcessor>(cvp));
        blk.processors().add(std::make_unique<ArpeggiatorProcessor>(ap));

        const auto out = blk.renderEffectiveNotes(ctx);
        CHECK(out.size() >= 48);  // Arpeggiated across all 4 bars without dropped bars
        bool bar1 = false, bar2 = false, bar3 = false, bar4 = false;
        for (const auto& n : out) {
            if (n.start_tick < kPPQ * 4) bar1 = true;
            else if (n.start_tick < kPPQ * 8) bar2 = true;
            else if (n.start_tick < kPPQ * 12) bar3 = true;
            else bar4 = true;
        }
        CHECK(bar1 && bar2 && bar3 && bar4);
    }

    // 4. StepOnInput preserves syncopated input rhythm & velocity while stepping through I-V-vi-IV
    {
        MidiBlock blk("CP_STEP", "Step Prog", 1, kPPQ * 8, 4);
        blk.addNote(0, 400, 60, 100);
        blk.addNote(720, 400, 60, 75);
        blk.addNote(1920, 400, 60, 110);
        blk.addNote(3000, 400, 60, 64);

        ChordProgressionParams cpp;
        cpp.source = ProgressionSource::Preset;
        cpp.trigger_mode = ProgressionTriggerMode::StepOnInput;
        cpp.preset = ProgressionPreset::PopAxis;
        cpp.base_octave = 3;
        blk.processors().add(std::make_unique<ChordProgressionProcessor>(cpp));

        const auto out = blk.renderEffectiveNotes(ctx);
        CHECK(out.size() == 4);
        if (out.size() == 4) {
            CHECK(out[0].start_tick == 0 && out[0].pitch == 48 && out[0].velocity == 100);
            CHECK(out[1].start_tick == 720 && out[1].pitch == 55 && out[1].velocity == 75);
            CHECK(out[2].start_tick == 1920 && out[2].pitch == 57 && out[2].velocity == 110);
            CHECK(out[3].start_tick == 3000 && out[3].pitch == 53 && out[3].velocity == 64);
        }
    }

    // 5. Custom degrees, Roman numerals, borrowed chords, rest, and Markov determinism
    {
        ChordProgressionParams cust;
        cust.source = ProgressionSource::Custom;
        cust.follow_song_scale = true;
        cust.base_octave = 3;
        cust.custom_degrees = "1 b7 4 -";
        const auto s1 = ChordProgressionProcessor::resolveSequence(cust, ctx);
        CHECK(s1.size() == 4);
        CHECK(!s1[0].is_rest && s1[0].pitch == 48);  // C3
        CHECK(!s1[1].is_rest && s1[1].pitch == 58);  // Bb3 (b7)
        CHECK(!s1[2].is_rest && s1[2].pitch == 53);  // F3
        CHECK(s1[3].is_rest);

        cust.custom_degrees = "I V vi IV";
        const auto s2 = ChordProgressionProcessor::resolveSequence(cust, ctx);
        CHECK(s2.size() == 4);
        CHECK(s2[0].pitch == 48 && s2[1].pitch == 55 && s2[2].pitch == 57 && s2[3].pitch == 53);

        ChordProgressionParams mk;
        mk.source = ProgressionSource::Markov;
        mk.markov_length = 8;
        mk.markov_tension = 40;
        mk.random_seed = 77777;
        const auto m1 = ChordProgressionProcessor::resolveSequence(mk, ctx);
        const auto m2 = ChordProgressionProcessor::resolveSequence(mk, ctx);
        CHECK(m1.size() == 8 && m2.size() == 8);
        for (size_t i = 0; i < 8; ++i) CHECK(m1[i].pitch == m2[i].pitch);

        ChordProgressionProcessor sum_proc(mk);
        CHECK(!summarizeProcessor(sum_proc).empty());
    }
}

void testBatch2And3ProcessorRegressions() {
    using namespace midiseq;
    ProcessorContext ctx{120.0, 0, 0, ScaleType::Major, 0};

    // 1. Chained offline render: Arpeggiator -> ChordGenerator(strum_ticks = 20)
    //    Must emit upper strummed chord tones rather than dropping them at input boundary.
    {
        MidiBlock blk("ARP_CG", "Arp->CG Strum", 0, kPPQ * 4, 4);
        blk.addNote(0, kPPQ * 2, 60, 100);
        blk.addNote(0, kPPQ * 2, 64, 100);

        ArpParams ap;
        ap.mode = ArpMode::Up;
        ap.step_ticks = kPPQ / 2;
        ap.gate = 0.8;
        ap.octaves = 1;

        ChordParams cp;
        cp.quality = ChordQuality::Major;
        cp.strum_ticks = 20;

        blk.processors().add(std::make_unique<ArpeggiatorProcessor>(ap));
        blk.processors().add(std::make_unique<ChordGeneratorProcessor>(cp));

        const auto out = blk.renderEffectiveNotes(ctx);
        // 4 arp triggers (2 beats / 0.5 beat) * 3 triad notes = 12 notes
        CHECK(out.size() == 12);
        bool saw_strummed_offset = false;
        for (const auto& n : out) {
            if (n.start_tick == 20 || n.start_tick == 40) saw_strummed_offset = true;
        }
        CHECK(saw_strummed_offset);
    }

    // 2. ChordVariationProcessor::reset() emits exactly one NoteOff per shared output pitch
    {
        ChordVariationParams cvp;
        cvp.style = VoicingStyle::Close;
        cvp.cluster_window_ticks = 0;
        cvp.min_pitch = 48;
        cvp.max_pitch = 67;
        ChordVariationProcessor proc(cvp);

        std::vector<TimedMidiMessage> out;
        proc.processInput(MidiMessage::noteOn(0, 60, 90), 0, ctx, out);
        proc.processInput(MidiMessage::noteOn(0, 64, 90), 0, ctx, out);
        proc.processInput(MidiMessage::noteOn(0, 67, 90), 0, ctx, out);
        proc.advance(0, 1, ctx, out);  // flush group 1
        // Second independent active group (different source pitches) sharing output pitch classes within [48..67]
        proc.processInput(MidiMessage::noteOn(0, 72, 90), 10, ctx, out);
        proc.processInput(MidiMessage::noteOn(0, 76, 90), 10, ctx, out);
        proc.processInput(MidiMessage::noteOn(0, 79, 90), 10, ctx, out);
        proc.advance(10, 11, ctx, out);  // flush group 2

        std::vector<TimedMidiMessage> reset_out;
        proc.reset(20, reset_out);
        std::array<int, 128> off_counts{};
        for (const auto& ev : reset_out) {
            if (ev.msg.type == MidiEventType::NoteOff ||
                (ev.msg.type == MidiEventType::NoteOn && ev.msg.data2 == 0)) {
                ++off_counts[ev.msg.data1];
            }
        }
        int distinct_offs = 0;
        for (int c : off_counts) {
            CHECK(c <= 1);
            if (c == 1) ++distinct_offs;
        }
        CHECK(distinct_offs >= 2);
    }

    // 3. GuitarFretboard 0..20 completes fast and respects actual min-pitch lowest_pc
    {
        ChordVariationParams gp;
        gp.style = VoicingStyle::GuitarFretboard;
        gp.guitar_min_fret = 0;
        gp.guitar_max_fret = 20;
        gp.min_pitch = 40;
        gp.max_pitch = 88;
        const std::vector<uint8_t> em_chord{64, 55, 59, 52};  // unsorted; actual min pitch = 52 (E, pc 4)
        const auto t0 = std::chrono::steady_clock::now();
        const auto voiced = ChordVariationProcessor::computeVoicing(em_chord, gp);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        CHECK(ms < 500);
        CHECK(!voiced.empty());
        if (!voiced.empty()) {
            CHECK((voiced.front() % 12) == (52 % 12));
        }
    }
}

void testDrumPatternProcessor() {
    using namespace midiseq;
    static constexpr Tick kBarTicks = static_cast<Tick>(kPPQ) * 4;
    ProcessorContext ctx{120.0, 0, 0, ScaleType::Major, 2};

    // 1. Empty 4-bar Block + default Rock preset -> Ch 10 (9), Kick/Snare/CHH present
    {
        MidiBlock blk("DR_ROCK", "Rock Drum", 2, kBarTicks * 4, 4);
        DrumPatternParams dp;
        blk.processors().add(std::make_unique<DrumPatternProcessor>(dp));
        const auto out = blk.renderEffectiveNotes(ctx);
        CHECK(!out.empty());
        bool has_k = false, has_s = false, has_h = false, all_ch10 = true;
        for (const auto& n : out) {
            if (n.channel != 9) all_ch10 = false;
            if (n.pitch == 36) has_k = true;
            if (n.pitch == 38) has_s = true;
            if (n.pitch == 42) has_h = true;
        }
        CHECK(all_ch10 && has_k && has_s && has_h);

        // force_channel_10 = false follows block.default_channel (2)
        dp.force_channel_10 = false;
        blk.processors().clear();
        blk.processors().add(std::make_unique<DrumPatternProcessor>(dp));
        const auto out_blk_ch = blk.renderEffectiveNotes(ctx);
        CHECK(!out_blk_ch.empty());
        for (const auto& n : out_blk_ch) CHECK(n.channel == 2);
    }

    // 2. All 12 presets produce valid non-empty hits; density scaling increases hit count
    {
        for (int pi = 0; pi <= static_cast<int>(DrumPreset::MetalDoubleKick); ++pi) {
            MidiBlock blk("DR_P", "Preset", 9, kBarTicks, 4);
            DrumPatternParams dp;
            dp.preset = static_cast<DrumPreset>(pi);
            dp.fill_every_bars = 0;
            dp.crash_after_fill = false;
            blk.processors().add(std::make_unique<DrumPatternProcessor>(dp));
            const auto out = blk.renderEffectiveNotes(ctx);
            CHECK(!out.empty());
        }
        auto countHits = [&](int kd, int hd) {
            MidiBlock blk("DR_D", "Dens", 9, kBarTicks, 4);
            DrumPatternParams dp;
            dp.preset = DrumPreset::Funk16Beat;
            dp.kick_density = kd;
            dp.hat_density = hd;
            dp.ghost_amount = 0;
            dp.fill_every_bars = 0;
            dp.crash_after_fill = false;
            blk.processors().add(std::make_unique<DrumPatternProcessor>(dp));
            return blk.renderEffectiveNotes(ctx).size();
        };
        CHECK(countHits(15, 15) < countHits(95, 95));
    }

    // 3. Euclidean rhythm math & polymetric continuity (steps 2..32)
    {
        std::vector<int> e16_4;
        for (int i = 0; i < 16; ++i) {
            if (DrumPatternProcessor::euclideanHit(i, 16, 4, 0)) e16_4.push_back(i);
        }
        CHECK((e16_4 == std::vector<int>{0, 4, 8, 12}));

        std::vector<int> e8_3;
        for (int i = 0; i < 8; ++i) {
            if (DrumPatternProcessor::euclideanHit(i, 8, 3, 0)) e8_3.push_back(i);
        }
        CHECK((e8_3 == std::vector<int>{0, 3, 6}));

        for (int st = 2; st <= 32; ++st) {
            MidiBlock blk("DR_EU", "Euclid", 9, kBarTicks * 2, 4);
            DrumPatternParams dp;
            dp.source = DrumSource::Euclidean;
            dp.fill_every_bars = 0;
            dp.crash_after_fill = false;
            dp.ghost_amount = 0;
            dp.euclidean[0] = {st, std::min(3, st), 0};
            for (size_t v = 1; v < kNumDrumVoices; ++v) dp.euclidean[v] = {16, 0, 0};
            blk.processors().add(std::make_unique<DrumPatternProcessor>(dp));
            const auto out = blk.renderEffectiveNotes(ctx);
            CHECK(!out.empty());
        }
        // Polymetric 7/3 across 2 bars produces continuous spaced hits
        MidiBlock pm("DR_PM", "Poly", 9, kBarTicks * 2, 4);
        DrumPatternParams pdp;
        pdp.source = DrumSource::Euclidean;
        pdp.fill_every_bars = 0;
        pdp.crash_after_fill = false;
        pdp.ghost_amount = 0;
        pdp.euclidean[0] = {7, 3, 0};
        for (size_t v = 1; v < kNumDrumVoices; ++v) pdp.euclidean[v] = {16, 0, 0};
        pm.processors().add(std::make_unique<DrumPatternProcessor>(pdp));
        const auto pm_out = pm.renderEffectiveNotes(ctx);
        CHECK(pm_out.size() >= 12);
    }

    // 4. Triplet12 step spacing (320t) & Swing delay on odd steps
    {
        MidiBlock tblk("DR_TR", "Triplet", 9, kBarTicks, 4);
        DrumPatternParams tdp;
        tdp.source = DrumSource::Custom;
        tdp.time_feel = DrumTimeFeel::Triplet12;
        tdp.fill_every_bars = 0;
        tdp.crash_after_fill = false;
        tdp.ghost_amount = 0;
        tdp.custom_grid[0][0] = 2;
        tdp.custom_grid[0][1] = 2;
        tdp.custom_grid[0][2] = 2;
        tblk.processors().add(std::make_unique<DrumPatternProcessor>(tdp));
        const auto tout = tblk.renderEffectiveNotes(ctx);
        CHECK(tout.size() == 3);
        if (tout.size() == 3) {
            CHECK(tout[1].start_tick - tout[0].start_tick == kPPQ / 3);
            CHECK(tout[2].start_tick - tout[1].start_tick == kPPQ / 3);
        }

        auto oddStepTick = [&](int swing) -> Tick {
            MidiBlock sblk("DR_SW", "Swing", 9, kBarTicks, 4);
            DrumPatternParams sdp;
            sdp.source = DrumSource::Custom;
            sdp.fill_every_bars = 0;
            sdp.crash_after_fill = false;
            sdp.ghost_amount = 0;
            sdp.swing_pct = swing;
            sdp.custom_grid[3][0] = 2;
            sdp.custom_grid[3][1] = 2;
            sblk.processors().add(std::make_unique<DrumPatternProcessor>(sdp));
            const auto out = sblk.renderEffectiveNotes(ctx);
            return (out.size() >= 2) ? out[1].start_tick : -1;
        };
        CHECK(oddStepTick(67) > oddStepTick(50));
    }

    // 5. Hi-Hat Choke truncates Open HH (46) when Closed HH (42) hits 1 step later
    {
        auto openHatDur = [&](bool choke) -> Tick {
            MidiBlock blk("DR_CK", "Choke", 9, kBarTicks, 4);
            DrumPatternParams dp;
            dp.source = DrumSource::Custom;
            dp.hihat_choke = choke;
            dp.fill_every_bars = 0;
            dp.crash_after_fill = false;
            dp.ghost_amount = 0;
            dp.custom_grid[4][0] = 2;  // Open HH @ step 0
            dp.custom_grid[3][1] = 2;  // Closed HH @ step 1 (240t)
            blk.processors().add(std::make_unique<DrumPatternProcessor>(dp));
            const auto out = blk.renderEffectiveNotes(ctx);
            for (const auto& n : out) {
                if (n.pitch == 46) return n.duration_tick;
            }
            return -1;
        };
        const Tick dur_choked = openHatDur(true);
        const Tick dur_ring = openHatDur(false);
        CHECK(dur_choked > 0 && dur_choked <= kPPQ / 4);
        CHECK(dur_ring > dur_choked);
    }

    // 6. Ghost notes, Auto Fill & Crash
    {
        MidiBlock gblk("DR_GH", "Ghost", 9, kBarTicks * 2, 4);
        DrumPatternParams gdp;
        gdp.source = DrumSource::Custom;
        gdp.ghost_amount = 80;
        gdp.fill_every_bars = 0;
        gdp.crash_after_fill = false;
        gdp.custom_grid[0][0] = 2;
        gblk.processors().add(std::make_unique<DrumPatternProcessor>(gdp));
        const auto gout = gblk.renderEffectiveNotes(ctx);
        bool saw_ghost = false;
        for (const auto& n : gout) {
            if (n.pitch == 38 && n.velocity < gdp.base_velocity * 0.6) saw_ghost = true;
        }
        CHECK(saw_ghost);

        MidiBlock fblk("DR_FL", "Fill", 9, kBarTicks * 4, 4);
        DrumPatternParams fdp;
        fdp.fill_every_bars = 4;
        fdp.fill_intensity = 80;
        fdp.crash_after_fill = true;
        fblk.processors().add(std::make_unique<DrumPatternProcessor>(fdp));
        const auto fout = fblk.renderEffectiveNotes(ctx);
        bool saw_crash_t0 = false, saw_bar4_fill = false;
        for (const auto& n : fout) {
            if (n.start_tick == 0 && n.pitch == fdp.crash_pitch) saw_crash_t0 = true;
            if (n.start_tick >= 3 * kBarTicks &&
                (n.pitch == fdp.tom_hi_pitch || n.pitch == fdp.tom_mid_pitch ||
                 n.pitch == fdp.tom_low_pitch || n.pitch == 38)) {
                saw_bar4_fill = true;
            }
        }
        CHECK(saw_crash_t0 && saw_bar4_fill);
    }

    // 7. Layer vs Replace input mode
    {
        auto runMode = [&](DrumInputMode mode) {
            MidiBlock blk("DR_IM", "Mode", 9, kBarTicks, 4);
            blk.addNote(0, 240, 75, 110);  // Hand-written Claves (75)
            DrumPatternParams dp;
            dp.source = DrumSource::Custom;
            dp.input_mode = mode;
            dp.fill_every_bars = 0;
            dp.crash_after_fill = false;
            dp.ghost_amount = 0;
            dp.custom_grid[0][0] = 2;
            blk.processors().add(std::make_unique<DrumPatternProcessor>(dp));
            bool found = false;
            for (const auto& n : blk.renderEffectiveNotes(ctx)) {
                if (n.pitch == 75) found = true;
            }
            return found;
        };
        CHECK(runMode(DrumInputMode::Layer));
        CHECK(!runMode(DrumInputMode::Replace));
    }

    // 8. Stateless seek determinism + previewPatternGrid + summary + bake
    {
        DrumPatternParams dp;
        dp.preset = DrumPreset::HipHopBoomBap;
        dp.ghost_amount = 40;
        dp.humanize_ticks = 12;
        dp.humanize_vel = 10;
        dp.fill_every_bars = 4;

        MidiBlock blk("DR_DET", "Det", 9, kBarTicks * 4, 4);
        blk.processors().add(std::make_unique<DrumPatternProcessor>(dp));
        const auto full = blk.renderEffectiveNotes(ctx);
        std::vector<std::pair<Tick, uint8_t>> full_bar3;
        for (const auto& n : full) {
            if (n.start_tick >= 2 * kBarTicks && n.start_tick < 3 * kBarTicks) {
                full_bar3.emplace_back(n.start_tick, n.pitch);
            }
        }

        DrumPatternProcessor seek_proc(dp);
        std::vector<TimedMidiMessage> seek_out;
        seek_proc.advance(2 * kBarTicks, 3 * kBarTicks, ctx, seek_out);
        std::vector<std::pair<Tick, uint8_t>> seek_bar3;
        for (const auto& ev : seek_out) {
            if (ev.msg.type == MidiEventType::NoteOn && ev.msg.data2 > 0) {
                seek_bar3.emplace_back(ev.tick, ev.msg.data1);
            }
        }
        CHECK(!full_bar3.empty());
        CHECK(full_bar3 == seek_bar3);

        // previewPatternGrid matches bar-0 custom/preset hits
        DrumPatternParams prev_dp;
        prev_dp.source = DrumSource::Preset;
        prev_dp.preset = DrumPreset::Rock;
        prev_dp.ghost_amount = 0;
        prev_dp.fill_every_bars = 0;
        prev_dp.crash_after_fill = false;
        const auto grid = DrumPatternProcessor::previewPatternGrid(prev_dp, 0);
        CHECK(grid[0][0] > 0 && grid[1][4] > 0 && grid[3][0] > 0);
        CHECK(!summarizeProcessor(seek_proc).empty());

        blk.bakeProcessorsInPlace(ctx);
        CHECK(blk.processors().empty());
        CHECK(blk.notes().size() == full.size());
    }
}

void testGlobalVolumeAndTempoCompilation() {
    using namespace midiseq;
    const Tick kBar = static_cast<Tick>(kPPQ) * 4;

    // 1. Strategy V1: empty global_volume_events + unset initial Vol/Pan -> ZERO unsolicited CC7/CC10/CC11
    {
        Song s;
        auto& blk = s.createBlock("B1", "Clean", 0, kBar, 4);
        blk.addNote(0, 480, 60, 100);
        s.addClip(0, "B1", 0, kBar);
        const auto seq = s.compileToSequence(false);
        for (const auto& ev : seq.extra_events) {
            if (ev.msg.type == MidiEventType::ControlChange) {
                CHECK(ev.msg.data1 != 7 && ev.msg.data1 != 10 && ev.msg.data1 != 11);
            }
        }
    }

    // 2. CC11 default mode: Fade-In from 0% -> 100% uses base 127 without requiring Tracks Vol,
    //    and mid-song raw CC11 event scales smoothly by active %.
    {
        Song s;
        auto& blk = s.createBlock("B1", "Expr", 0, kBar * 2, 4);
        blk.addNote(0, 480, 60, 100);
        blk.setCCEvent(kBar, 11, 80);  // raw CC11 changes mid-song while global is 50%
        s.addClip(0, "B1", 0, kBar * 2);
        s.setGlobalVolumeEvent(0, 0);
        s.setGlobalVolumeEvent(kBar, 50);
        s.setGlobalVolumeEvent(kBar * 2 - 1, 100);

        const auto seq = s.compileToSequence(false);
        int at_0 = -1, at_bar = -1, at_end = -1;
        for (const auto& ev : seq.extra_events) {
            if (ev.msg.type == MidiEventType::ControlChange && ev.msg.channel == 0 && ev.msg.data1 == 11) {
                if (ev.tick == 0) at_0 = ev.msg.data2;
                else if (ev.tick == kBar) at_bar = ev.msg.data2;
                else if (ev.tick == kBar * 2 - 1) at_end = ev.msg.data2;
            }
        }
        CHECK(at_0 == 0);
        CHECK(at_bar == 40);  // 80 * 50%
        CHECK(at_end == 80);  // 80 * 100%
    }

    // 3. CC7 mode: 4-layer base resolution (Tracks Vol, XG Startup SysEx, tick-0 Block CC7, Fallback 100)
    {
        Song s;
        s.global_volume_mode = GlobalVolumeMode::CC7Volume;
        auto& b0 = s.createBlock("C0", "TrkVol", 0, kBar, 4); b0.addNote(0, 480, 60, 100);
        auto& b1 = s.createBlock("C1", "SyxVol", 1, kBar, 4); b1.addNote(0, 480, 60, 100);
        auto& b2 = s.createBlock("C2", "BlkCC7", 2, kBar, 4); b2.addNote(0, 480, 60, 100); b2.setCCEvent(0, 7, 60);
        auto& b3 = s.createBlock("C3", "Fallback", 3, kBar, 4); b3.addNote(0, 480, 60, 100);
        s.tracks[0].initial_volume = 80;
        s.appendStartupSysEx({0xF0, 0x43, 0x10, 0x4C, 0x08, 0x01, 0x0B, 0x50, 0xF7});  // Ch 1 = 80 (0x50)
        s.addClip(0, "C0", 0, kBar);
        s.addClip(1, "C1", 0, kBar);
        s.addClip(2, "C2", 0, kBar);
        s.addClip(3, "C3", 0, kBar);
        s.setGlobalVolumeEvent(0, 50);

        const auto seq = s.compileToSequence(false);
        std::array<int, 4> got{{-1, -1, -1, -1}};
        for (const auto& ev : seq.extra_events) {
            if (ev.msg.type == MidiEventType::ControlChange && ev.msg.data1 == 7 &&
                ev.tick == 0 && ev.msg.channel < 4) {
                got[ev.msg.channel] = ev.msg.data2;
            }
        }
        CHECK(got[0] == 40);  // 80 * 50%
        CHECK(got[1] == 40);  // 0x50 (80) * 50%
        CHECK(got[2] == 30);  // 60 * 50%
        CHECK(got[3] == 50);  // fallback 100 * 50%
    }

    // 4. Tempo & Global Volume thinning preserve endpoints
    {
        Song s;
        s.setGlobalVolumeEvent(0, 0);
        s.setGlobalVolumeEvent(240, 1);
        s.setGlobalVolumeEvent(480, 2);
        s.setGlobalVolumeEvent(720, 3);
        s.thinGlobalVolumeEvents(2);
        CHECK(s.global_volume_events.size() == 3);  // 0, 2, 3
        CHECK(s.global_volume_events.front().percent == 0);
        CHECK(s.global_volume_events.back().percent == 3);

        s.setTempoEvent(0, 120.0);
        s.setTempoEvent(240, 120.4);
        s.setTempoEvent(480, 121.2);
        s.setTempoEvent(720, 121.6);
        s.thinTempoEvents(1.0);
        CHECK(s.tempo_events.size() == 3);  // 120.0, 121.2, 121.6
        CHECK(std::abs(s.tempo_events.front().bpm - 120.0) < 1e-6);
        CHECK(std::abs(s.tempo_events.back().bpm - 121.6) < 1e-6);
    }

    // 5. SVG-style vector TempoNode evaluation, curvature, split jump, step hold & compilation
    {
        Song s;
        s.bpm = 120.0;
        CHECK(std::abs(s.evaluateTempoAtTick(0) - 120.0) < 1e-6);

        // Linear ramp 100 -> 180 over 4 beats
        s.upsertTempoNode(TempoNode{kPPQ * 4, 100.0, -1.0, 0.0, false});
        s.upsertTempoNode(TempoNode{kPPQ * 8, 180.0, -1.0, 0.0, false});
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 2) - 120.0) < 1e-6);  // baseline before first node
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 4) - 100.0) < 1e-6);
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 6) - 140.0) < 1e-6);
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 8) - 180.0) < 1e-6);
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 12) - 180.0) < 1e-6); // trailing flat

        // Positive tension (convex / fast start) > midpoint; negative tension (concave) < midpoint
        s.tempo_nodes[0].curve_tension = 0.7;
        CHECK(s.evaluateTempoAtTick(kPPQ * 6) > 145.0);
        s.tempo_nodes[0].curve_tension = -0.7;
        CHECK(s.evaluateTempoAtTick(kPPQ * 6) < 135.0);

        // Step hold stays flat until next node
        s.tempo_nodes[0].step_hold = true;
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 6) - 100.0) < 1e-6);
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 8) - 180.0) < 1e-6);

        // Split/jump node outputs out_bpm instantaneously at its tick
        s.tempo_nodes[0].step_hold = false;
        s.tempo_nodes[0].curve_tension = 0.0;
        s.tempo_nodes[0].out_bpm = 140.0;
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 4) - 140.0) < 1e-6);
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 6) - 160.0) < 1e-6);

        const auto compiled = s.compileTempoEvents(kPPQ / 4, 0.5);
        CHECK(!compiled.empty());
        CHECK(compiled.front().tick == 0 && std::abs(compiled.front().bpm - 120.0) < 1e-6);
        CHECK(std::abs(compiled.back().bpm - 180.0) < 1e-6);

        auto seq = s.compileToSequence(true);
        CHECK(seq.tempo_events.size() == compiled.size());

        // Remove all nodes restores baseline
        CHECK(s.removeTempoNodeAt(1));
        CHECK(s.removeTempoNodeAt(0));
        CHECK(s.tempo_nodes.empty());
        CHECK(std::abs(s.evaluateTempoAtTick(kPPQ * 6) - 120.0) < 1e-6);
    }
}

void testBasslineAndRhythmCompProcessors() {
    using namespace midiseq;
    std::cout << "  [BasslineGenerator & RhythmComp] testing presets, slide, tie, split, strum, JSON...\n";
    ProcessorContext ctx;
    ctx.root_key = 0;  // C
    ctx.scale = ScaleType::Major;
    ctx.default_channel = 1;

    // 1. All 8 Bassline presets chained after ChordProgression (empty block)
    for (int i = 0; i <= static_cast<int>(BassPreset::ElectronicaAcid303); ++i) {
        ProcessorChain chain;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::Jazz2516;
        cpp.chord_ticks = kPPQ * 4;
        cpp.gate = 0.95;
        cpp.base_octave = 3;
        chain.add(std::make_unique<ChordProgressionProcessor>(cpp));

        BasslineParams bp;
        bp.source = BassSource::Preset;
        bp.preset = static_cast<BassPreset>(i);
        bp.min_pitch = 28;
        bp.max_pitch = 60;
        bp.octave_shift = -1;
        bp.slide_pct = 65;
        bp.density = 75;
        chain.add(std::make_unique<BasslineProcessor>(bp));

        const auto notes_a = chain.renderNotes({}, kPPQ * 16, ctx);
        const auto notes_b = chain.renderNotes({}, kPPQ * 16, ctx);
        CHECK(!notes_a.empty());
        CHECK(notes_a.size() == notes_b.size());
        for (size_t n = 0; n < notes_a.size(); ++n) {
            CHECK(notes_a[n].pitch >= 28 && notes_a[n].pitch <= 60);
            CHECK(notes_a[n].start_tick == notes_b[n].start_tick);
            CHECK(notes_a[n].pitch == notes_b[n].pitch);
        }
        // Summary non-empty
        CHECK(!summarizeProcessor(*chain.stage(1)).empty());
    }

    // 2. Bassline Custom mode + Acid303 slide overlap + chord-aware 3rd/5th resolution
    {
        BasslineParams bp;
        bp.source = BassSource::Custom;
        bp.octave_shift = 0;
        bp.min_pitch = 36;
        bp.max_pitch = 72;
        bp.gate_pct = 60;
        bp.custom_modes[0] = static_cast<uint8_t>(BassStepMode::Slide);
        bp.custom_roles[0] = static_cast<uint8_t>(BassStepRole::Root);
        bp.custom_modes[1] = static_cast<uint8_t>(BassStepMode::Normal);
        bp.custom_roles[1] = static_cast<uint8_t>(BassStepRole::Third);
        bp.custom_modes[2] = static_cast<uint8_t>(BassStepMode::Normal);
        bp.custom_roles[2] = static_cast<uint8_t>(BassStepRole::Fifth);

        // Input C minor triad (C3, Eb3, G3) -> Third must be Eb3 (51), not E3 (52)
        std::vector<NoteEvent> chord_in = {
            {1, 0, kPPQ * 4, 1, 48, 100, 0},
            {2, 0, kPPQ * 4, 1, 51, 100, 0},
            {3, 0, kPPQ * 4, 1, 55, 100, 0},
        };
        ProcessorChain chain;
        chain.add(std::make_unique<BasslineProcessor>(bp));
        const auto notes = chain.renderNotes(chord_in, kPPQ * 4, ctx);
        CHECK(notes.size() == 3);
        if (notes.size() == 3) {
            CHECK(notes[0].pitch == 48);
            CHECK(notes[1].pitch == 51);
            CHECK(notes[2].pitch == 55);
            // Slide overlap: first note ends AFTER second note starts
            CHECK(notes[0].start_tick + notes[0].duration_tick > notes[1].start_tick);
            // Non-slide: second note ends BEFORE third note starts
            CHECK(notes[1].start_tick + notes[1].duration_tick <= notes[2].start_tick);
        }
    }

    // 3. All 8 RhythmComp presets chained after ChordProgression -> ChordGenerator -> ChordVariation
    for (int i = 0; i <= static_cast<int>(RhythmPreset::ElectronicaHouseStab); ++i) {
        ProcessorChain chain;
        ChordProgressionParams cpp;
        cpp.chord_ticks = kPPQ * 4;
        chain.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Diatonic7th;
        cgp.follow_song_scale = true;
        chain.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        ChordVariationParams cvp;
        cvp.style = VoicingStyle::Drop2;
        chain.add(std::make_unique<ChordVariationProcessor>(cvp));

        RhythmCompParams rcp;
        rcp.source = RhythmSource::Preset;
        rcp.preset = static_cast<RhythmPreset>(i);
        rcp.density = 80;
        rcp.strum_mode = (i % 2 == 0) ? RhythmStrumMode::Off : RhythmStrumMode::Alternate;
        rcp.strum_ticks = (i % 2 == 0) ? 0 : 12;
        chain.add(std::make_unique<RhythmCompProcessor>(rcp));

        const auto notes = chain.renderNotes({}, kPPQ * 8, ctx);
        CHECK(!notes.empty());
        CHECK(!summarizeProcessor(*chain.stage(3)).empty());
    }

    // 4. RhythmComp Custom Tie duration, VoicingSplit, TimeFeel (Triplet12 & Eighth8)
    {
        std::vector<NoteEvent> triad = {
            {1, 0, kPPQ * 4, 2, 60, 100, 0},
            {2, 0, kPPQ * 4, 2, 64, 100, 0},
            {3, 0, kPPQ * 4, 2, 67, 100, 0},
            {4, 0, kPPQ * 4, 2, 71, 100, 0},
        };
        RhythmCompParams rcp;
        rcp.source = RhythmSource::Custom;
        rcp.time_feel = RhythmTimeFeel::Sixteenth16;
        rcp.voicing_split = RhythmVoicingSplit::GhostTopOnly;
        rcp.gate_pct = 50;
        rcp.custom_steps[0] = static_cast<uint8_t>(RhythmStepMode::Accent);
        rcp.custom_steps[1] = static_cast<uint8_t>(RhythmStepMode::Tie);
        rcp.custom_steps[2] = static_cast<uint8_t>(RhythmStepMode::Tie);
        rcp.custom_steps[8] = static_cast<uint8_t>(RhythmStepMode::Ghost);
        ProcessorChain chain;
        chain.add(std::make_unique<RhythmCompProcessor>(rcp));
        const auto notes = chain.renderNotes(triad, kPPQ * 4, ctx);
        // Step 0 Accent -> 4 notes with duration = 2*240 + 120 = 600 ticks
        // Step 8 Ghost (GhostTopOnly) -> top 2 notes only (67, 71)
        CHECK(notes.size() == 6);
        int tick0_cnt = 0;
        int tick8_cnt = 0;
        for (const auto& n : notes) {
            if (n.start_tick == 0) {
                ++tick0_cnt;
                CHECK(n.duration_tick == 600);
            } else if (n.start_tick == 8 * (kPPQ / 4)) {
                ++tick8_cnt;
                CHECK(n.pitch >= 67);
            }
        }
        CHECK(tick0_cnt == 4);
        CHECK(tick8_cnt == 2);

        // Triplet12 & Eighth8 produce valid hits
        rcp.time_feel = RhythmTimeFeel::Triplet12;
        rcp.custom_steps.fill(0);
        rcp.custom_steps[0] = static_cast<uint8_t>(RhythmStepMode::Normal);
        rcp.custom_steps[6] = static_cast<uint8_t>(RhythmStepMode::Normal);
        ProcessorChain ch12;
        ch12.add(std::make_unique<RhythmCompProcessor>(rcp));
        CHECK(ch12.renderNotes(triad, kPPQ * 4, ctx).size() == 8);

        rcp.time_feel = RhythmTimeFeel::Eighth8;
        rcp.custom_steps.fill(0);
        rcp.custom_steps[0] = static_cast<uint8_t>(RhythmStepMode::Normal);
        rcp.custom_steps[4] = static_cast<uint8_t>(RhythmStepMode::Normal);
        ProcessorChain ch8;
        ch8.add(std::make_unique<RhythmCompProcessor>(rcp));
        CHECK(ch8.renderNotes(triad, kPPQ * 4, ctx).size() == 8);
    }

    // 5. JSON round-trip via ProjectSerializer
    {
        Song s;
        MidiBlock& blk = s.createBlock("BASS_RC_TEST", "Bass & Comp", 1, kPPQ * 4, 4);
        BasslineParams bp;
        bp.source = BassSource::Custom;
        bp.preset = BassPreset::ElectronicaAcid303;
        bp.octave_shift = -2;
        bp.min_pitch = 30;
        bp.max_pitch = 58;
        bp.slide_pct = 77;
        bp.custom_modes[0] = 3;
        bp.custom_modes[3] = 4;
        bp.custom_roles[3] = 5;
        blk.processors().add(std::make_unique<BasslineProcessor>(bp));

        RhythmCompParams rcp;
        rcp.source = RhythmSource::Custom;
        rcp.preset = RhythmPreset::FunkGuitar16th;
        rcp.time_feel = RhythmTimeFeel::Triplet12;
        rcp.voicing_split = RhythmVoicingSplit::BassAltTop;
        rcp.strum_mode = RhythmStrumMode::Alternate;
        rcp.strum_ticks = 18;
        rcp.custom_steps[0] = 3;
        rcp.custom_steps[1] = 4;
        rcp.custom_steps[5] = 1;
        blk.processors().add(std::make_unique<RhythmCompProcessor>(rcp));

        const std::string json = ProjectSerializer::toJsonString(s);
        Song loaded;
        std::string err;
        CHECK(ProjectSerializer::fromJsonString(json, loaded, &err));
        const MidiBlock* lb = loaded.findBlock("BASS_RC_TEST");
        CHECK(lb != nullptr && lb->processors().size() == 2);
        if (lb && lb->processors().size() == 2) {
            const auto* lbp = dynamic_cast<const BasslineProcessor*>(lb->processors().stage(0));
            CHECK(lbp != nullptr);
            if (lbp) {
                CHECK(lbp->params().source == BassSource::Custom);
                CHECK(lbp->params().preset == BassPreset::ElectronicaAcid303);
                CHECK(lbp->params().octave_shift == -2);
                CHECK(lbp->params().min_pitch == 30 && lbp->params().max_pitch == 58);
                CHECK(lbp->params().slide_pct == 77);
                CHECK(lbp->params().custom_modes[0] == 3);
                CHECK(lbp->params().custom_modes[3] == 4);
                CHECK(lbp->params().custom_roles[3] == 5);
            }
            const auto* lrc = dynamic_cast<const RhythmCompProcessor*>(lb->processors().stage(1));
            CHECK(lrc != nullptr);
            if (lrc) {
                CHECK(lrc->params().source == RhythmSource::Custom);
                CHECK(lrc->params().preset == RhythmPreset::FunkGuitar16th);
                CHECK(lrc->params().time_feel == RhythmTimeFeel::Triplet12);
                CHECK(lrc->params().voicing_split == RhythmVoicingSplit::BassAltTop);
                CHECK(lrc->params().strum_mode == RhythmStrumMode::Alternate);
                CHECK(lrc->params().strum_ticks == 18);
                CHECK(lrc->params().custom_steps[0] == 3);
                CHECK(lrc->params().custom_steps[1] == 4);
                CHECK(lrc->params().custom_steps[5] == 1);
            }
        }
    }
}

void testBatch2ChordExtensionsAndGrooveHumanizer() {
    using namespace midiseq;
    std::cout << "  [Batch 2] testing extended chords, Rootless/Quartal, new progressions, GrooveHumanizer...\n";
    ProcessorContext ctx;
    ctx.root_key = 0;  // C
    ctx.scale = ScaleType::Major;

    // 1. ChordGenerator new qualities
    {
        const std::vector<NoteEvent> root_in = {{1, 0, kPPQ * 2, 0, 60, 100, 0}};
        auto checkQuality = [&](ChordQuality q, size_t expected_cnt, const std::vector<int>& expected_pcs = {}) {
            ProcessorChain ch;
            ChordParams p;
            p.quality = q;
            p.follow_song_scale = true;
            ch.add(std::make_unique<ChordGeneratorProcessor>(p));
            const auto out = ch.renderNotes(root_in, kPPQ * 4, ctx);
            CHECK(out.size() == expected_cnt);
            if (!expected_pcs.empty() && out.size() == expected_pcs.size()) {
                for (size_t i = 0; i < expected_pcs.size(); ++i) {
                    CHECK((out[i].pitch % 12) == expected_pcs[i]);
                }
            }
        };
        checkQuality(ChordQuality::Diatonic9th, 5, {0, 4, 7, 11, 2});
        checkQuality(ChordQuality::DiatonicAdd9, 4, {0, 4, 7, 2});
        checkQuality(ChordQuality::Maj9, 5, {0, 4, 7, 11, 2});
        checkQuality(ChordQuality::Min9, 5, {0, 3, 7, 10, 2});
        checkQuality(ChordQuality::Dom9, 5, {0, 4, 7, 10, 2});
        checkQuality(ChordQuality::Dom13, 5, {0, 4, 10, 2, 9});
        checkQuality(ChordQuality::Min11, 5, {0, 3, 10, 2, 5});
        checkQuality(ChordQuality::SixNine, 5, {0, 4, 7, 9, 2});
        checkQuality(ChordQuality::NineSus4, 5, {0, 5, 7, 10, 2});
        checkQuality(ChordQuality::HalfDim7, 4, {0, 3, 6, 10});
        checkQuality(ChordQuality::Dim7, 4, {0, 3, 6, 9});
        checkQuality(ChordQuality::Dom7b9, 5, {0, 4, 7, 10, 1});
        checkQuality(ChordQuality::Dom7Sharp9, 5, {0, 4, 7, 10, 3});
    }

    // 2. ChordVariation Rootless A / B & Quartal on Cmaj9
    {
        const std::vector<uint8_t> cmaj9 = {48, 52, 55, 59, 62};  // C E G B D
        ChordVariationParams p;
        p.min_pitch = 48;
        p.max_pitch = 79;

        p.style = VoicingStyle::RootlessA;
        const auto ra = ChordVariationProcessor::computeVoicing(cmaj9, p);
        CHECK(ra.size() == 4);
        for (uint8_t note : ra) CHECK((note % 12) != 0);  // Root C omitted
        CHECK((ra.front() % 12) == 4);  // E (3rd) on bottom

        p.style = VoicingStyle::RootlessB;
        const auto rb = ChordVariationProcessor::computeVoicing(cmaj9, p);
        CHECK(rb.size() == 4);
        for (uint8_t note : rb) CHECK((note % 12) != 0);  // Root C omitted
        CHECK((rb.front() % 12) == 11);  // B (7th) on bottom

        p.style = VoicingStyle::Quartal;
        const auto qv = ChordVariationProcessor::computeVoicing(cmaj9, p);
        CHECK(qv.size() >= 4);
        for (size_t i = 1; i < qv.size(); ++i) CHECK(qv[i] > qv[i - 1]);
    }

    // 3. ChordProgression 8 new presets
    {
        const std::pair<ProgressionPreset, size_t> cases[] = {
            {ProgressionPreset::CityPopTwoOfUs, 8},
            {ProgressionPreset::CityPopRoyal8, 8},
            {ProgressionPreset::JazzMinor251, 4},
            {ProgressionPreset::JazzBackdoor, 4},
            {ProgressionPreset::JazzColtraneCycle, 6},
            {ProgressionPreset::FunkDorianVamp, 2},
            {ProgressionPreset::FunkSyncVamp, 4},
            {ProgressionPreset::ElectronicaHypnotic, 4},
        };
        for (const auto& [preset, expected_len] : cases) {
            ChordProgressionParams p;
            p.source = ProgressionSource::Preset;
            p.preset = preset;
            const auto seq = ChordProgressionProcessor::resolveSequence(p, ctx);
            CHECK(seq.size() == expected_len);
        }
    }

    // 4. GrooveHumanizer: forward swing, pocket, preserve_chords, accent, duration preservation
    {
        std::vector<NoteEvent> notes_in = {
            {1, 0, 200, 0, 60, 100, 0},
            {2, 240, 200, 0, 62, 100, 0},  // odd 16th step -> swung forward
            {3, 480, 200, 0, 64, 100, 0},
        };
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Sixteenth16;
        gp.swing_pct = 64;  // (64-50)*240/50 = 67 ticks forward on step 1
        gp.pocket_ticks = 10;
        gp.accent_preset = GrooveAccentPreset::Downbeat13;
        gp.accent_depth = 100;
        gp.humanize_ticks = 0;
        gp.humanize_vel = 0;
        ProcessorChain ch;
        ch.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        const auto out = ch.renderNotes(notes_in, kPPQ * 2, ctx);
        CHECK(out.size() == 3);
        if (out.size() == 3) {
            CHECK(out[0].start_tick == 10);
            CHECK(out[0].duration_tick == 200);
            CHECK(out[0].velocity == 114);  // +14 on step 0
            CHECK(out[1].start_tick == 240 + 67 + 10);
            CHECK(out[1].duration_tick == 200);
            CHECK(out[1].velocity == 92);   // -8 on offbeat
            CHECK(out[2].start_tick == 480 + 10);
            CHECK(out[2].duration_tick == 200);
        }

        // Preserve chords vs spread
        std::vector<NoteEvent> chord_in = {
            {1, 0, 200, 0, 60, 90, 0},
            {2, 0, 200, 0, 64, 90, 0},
            {3, 0, 200, 0, 67, 90, 0},
        };
        GrooveHumanizerParams cp;
        cp.swing_pct = 50;
        cp.pocket_ticks = 0;
        cp.humanize_ticks = 20;
        cp.humanize_vel = 0;
        cp.preserve_chords = true;
        ProcessorChain ch_keep;
        ch_keep.add(std::make_unique<GrooveHumanizerProcessor>(cp));
        const auto kept = ch_keep.renderNotes(chord_in, kPPQ * 2, ctx);
        CHECK(kept.size() == 3);
        if (kept.size() == 3) {
            CHECK(kept[0].start_tick == kept[1].start_tick);
            CHECK(kept[1].start_tick == kept[2].start_tick);
        }
        CHECK(!summarizeProcessor(*ch_keep.stage(0)).empty());
    }

    // 5. JSON round-trip for Batch 2 enums & GrooveHumanizer
    {
        Song s;
        MidiBlock& blk = s.createBlock("BATCH2_TEST", "City Pop Block", 0, kPPQ * 4, 4);
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::CityPopTwoOfUs;
        blk.processors().add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::NineSus4;
        blk.processors().add(std::make_unique<ChordGeneratorProcessor>(cgp));
        ChordVariationParams cvp;
        cvp.style = VoicingStyle::RootlessA;
        blk.processors().add(std::make_unique<ChordVariationProcessor>(cvp));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Eighth8;
        gp.swing_pct = 62;
        gp.pocket_ticks = 12;
        gp.accent_preset = GrooveAccentPreset::JazzRide;
        gp.accent_depth = 75;
        gp.humanize_ticks = 9;
        gp.humanize_vel = 11;
        gp.preserve_chords = false;
        blk.processors().add(std::make_unique<GrooveHumanizerProcessor>(gp));

        const std::string json = ProjectSerializer::toJsonString(s);
        Song loaded;
        std::string err;
        CHECK(ProjectSerializer::fromJsonString(json, loaded, &err));
        const MidiBlock* lb = loaded.findBlock("BATCH2_TEST");
        CHECK(lb != nullptr && lb->processors().size() == 4);
        if (lb && lb->processors().size() == 4) {
            CHECK(dynamic_cast<const ChordProgressionProcessor*>(lb->processors().stage(0))->params().preset ==
                  ProgressionPreset::CityPopTwoOfUs);
            CHECK(dynamic_cast<const ChordGeneratorProcessor*>(lb->processors().stage(1))->params().quality ==
                  ChordQuality::NineSus4);
            CHECK(dynamic_cast<const ChordVariationProcessor*>(lb->processors().stage(2))->params().style ==
                  VoicingStyle::RootlessA);
            const auto* lgh = dynamic_cast<const GrooveHumanizerProcessor*>(lb->processors().stage(3));
            CHECK(lgh != nullptr);
            if (lgh) {
                CHECK(lgh->params().swing_grid == GrooveSwingGrid::Eighth8);
                CHECK(lgh->params().swing_pct == 62);
                CHECK(lgh->params().pocket_ticks == 12);
                CHECK(lgh->params().accent_preset == GrooveAccentPreset::JazzRide);
                CHECK(lgh->params().accent_depth == 75);
                CHECK(lgh->params().humanize_ticks == 9);
                CHECK(lgh->params().humanize_vel == 11);
                CHECK(!lgh->params().preserve_chords);
            }
        }
    }
}

void testBatch3ModulatorAndNoteEcho() {
    using namespace midiseq;
    std::cout << "  [Batch 3] testing CC pipeline, MidiModulator, MidiNoteEcho, JSON...\n";
    ProcessorContext ctx;
    ctx.root_key = 0;  // C
    ctx.scale = ScaleType::Major;

    // 1. MidiModulator Always mode on empty Block + Song compilation + bake
    {
        Song s;
        MidiBlock& blk = s.createBlock("MOD_SC", "Sidechain", 2, kPPQ * 4, 4);
        MidiModulatorParams mp;
        mp.cc_number = 11;
        mp.waveform = ModWaveform::SidechainPump;
        mp.trigger_mode = ModTriggerMode::Always;
        mp.rate_ticks = kPPQ;
        mp.min_val = 20;
        mp.max_val = 127;
        mp.curve_shape = 50;
        mp.resolution_ticks = kPPQ / 8;  // 120t
        mp.min_delta = 2;
        blk.processors().add(std::make_unique<MidiModulatorProcessor>(mp));

        const auto eff = blk.renderEffectiveEvents(ctx);
        CHECK(!eff.cc_events.empty());
        bool saw_low = false;
        bool saw_high = false;
        for (const auto& cc : eff.cc_events) {
            CHECK(cc.cc_number == 11);
            CHECK(cc.value >= 20 && cc.value <= 127);
            if (cc.value <= 30) saw_low = true;
            if (cc.value >= 100) saw_high = true;
        }
        CHECK(saw_low && saw_high);
        CHECK(!summarizeProcessor(*blk.processors().stage(0)).empty());

        // Block Audition sequence carries FX-generated CC11 events
        const auto aud_seq = s.compileBlockAuditionSequence("MOD_SC");
        int aud_cc11 = 0;
        for (const auto& ev : aud_seq.extra_events) {
            if (ev.msg.type == MidiEventType::ControlChange && ev.msg.data1 == 11) {
                ++aud_cc11;
            }
        }
        CHECK(aud_cc11 > 0);

        // Full Song clip compilation carries FX-generated CC11 events
        s.addClip(2, "MOD_SC", 0, kPPQ * 4, 0);
        const auto song_seq = s.compileToSequence(false);
        int song_cc11 = 0;
        for (const auto& ev : song_seq.extra_events) {
            if (ev.msg.type == MidiEventType::ControlChange && ev.msg.data1 == 11) {
                ++song_cc11;
            }
        }
        CHECK(song_cc11 > 0);

        // Bake in-place merges CC11 events into block.ccEvents()
        blk.bakeProcessorsInPlace(ctx);
        CHECK(blk.processors().empty());
        CHECK(blk.hasCC(11));
        CHECK(blk.ccEvents().size() == eff.cc_events.size());
    }

    // 2. MidiModulator WhileNotesHeld & Step16
    {
        MidiModulatorParams mp;
        mp.cc_number = 74;
        mp.waveform = ModWaveform::Step16;
        mp.trigger_mode = ModTriggerMode::WhileNotesHeld;
        mp.rate_ticks = kPPQ * 4;
        mp.resolution_ticks = kPPQ / 4;  // 240t = exact 16 steps
        mp.min_delta = 1;
        for (size_t i = 0; i < 16; ++i) {
            mp.step_values[i] = static_cast<uint8_t>(20 + i * 6);
        }
        ProcessorChain ch;
        ch.add(std::make_unique<MidiModulatorProcessor>(mp));

        // Empty input -> no CC emitted
        CHECK(ch.renderEvents({}, kPPQ * 4, ctx).cc_messages.empty());

        // Hold note for [480, 960) -> only steps 2 and 3 emitted with exact step_values
        const std::vector<NoteEvent> held = {{1, 480, 480, 0, 60, 100, 0}};
        const auto out = ch.renderEvents(held, kPPQ * 4, ctx);
        CHECK(out.cc_messages.size() == 2);
        if (out.cc_messages.size() == 2) {
            CHECK(out.cc_messages[0].tick == 480);
            CHECK(out.cc_messages[0].msg.data2 == mp.step_values[2]);
            CHECK(out.cc_messages[1].tick == 720);
            CHECK(out.cc_messages[1].msg.data2 == mp.step_values[3]);
        }
    }

    // 3. MidiNoteEcho: 3/16 dotted delay, velocity decay, shimmer +12, dry_through=false, probability
    {
        const std::vector<NoteEvent> dry_in = {{1, 0, 200, 0, 60, 100, 0}};
        MidiNoteEchoParams ep;
        ep.delay_ticks = (kPPQ * 3) / 4;  // 720t
        ep.repeats = 3;
        ep.vel_decay_pct = 70;
        ep.gate_scale_pct = 100;
        ep.pitch_step = 0;
        ep.dry_through = true;
        ep.probability_pct = 100;
        ProcessorChain ch;
        ch.add(std::make_unique<MidiNoteEchoProcessor>(ep));
        const auto out = ch.renderNotes(dry_in, kPPQ * 4, ctx);
        CHECK(out.size() == 4);  // 1 dry + 3 echoes
        if (out.size() == 4) {
            CHECK(out[0].start_tick == 0 && out[0].velocity == 100);
            CHECK(out[1].start_tick == 720 && out[1].velocity == 70);
            CHECK(out[2].start_tick == 1440 && out[2].velocity == 49);
            CHECK(out[3].start_tick == 2160 && out[3].velocity == 34);
        }

        // Wet-only +12 shimmer octave
        ep.dry_through = false;
        ep.pitch_step = 12;
        ep.quantize_to_scale = false;
        ProcessorChain ch_wet;
        ch_wet.add(std::make_unique<MidiNoteEchoProcessor>(ep));
        const auto wet = ch_wet.renderNotes(dry_in, kPPQ * 4, ctx);
        CHECK(wet.size() == 3);
        if (wet.size() == 3) {
            CHECK(wet[0].pitch == 72);
            CHECK(wet[1].pitch == 84);
            CHECK(wet[2].pitch == 96);
        }

        // Deterministic probability
        ep.dry_through = true;
        ep.probability_pct = 50;
        ep.repeats = 6;
        ep.delay_ticks = 240;
        ProcessorChain ch_prob;
        ch_prob.add(std::make_unique<MidiNoteEchoProcessor>(ep));
        const auto p1 = ch_prob.renderNotes(dry_in, kPPQ * 4, ctx);
        const auto p2 = ch_prob.renderNotes(dry_in, kPPQ * 4, ctx);
        CHECK(p1.size() == p2.size());
        CHECK(!summarizeProcessor(*ch_prob.stage(0)).empty());
    }

    // 4. JSON round-trip for MidiModulator & MidiNoteEcho
    {
        Song s;
        MidiBlock& blk = s.createBlock("BATCH3_TEST", "Mod & Echo", 0, kPPQ * 4, 4);
        MidiModulatorParams mp;
        mp.cc_number = 71;
        mp.waveform = ModWaveform::Step16;
        mp.trigger_mode = ModTriggerMode::WhileNotesHeld;
        mp.rate_ticks = kPPQ * 2;
        mp.min_val = 15;
        mp.max_val = 115;
        mp.curve_shape = -35;
        mp.phase_deg = 90;
        mp.resolution_ticks = kPPQ / 16;
        mp.min_delta = 4;
        mp.step_values[0] = 123;
        mp.step_values[15] = 17;
        blk.processors().add(std::make_unique<MidiModulatorProcessor>(mp));

        MidiNoteEchoParams ep;
        ep.delay_ticks = kPPQ / 2;
        ep.repeats = 5;
        ep.vel_decay_pct = 62;
        ep.gate_scale_pct = 110;
        ep.pitch_step = 4;
        ep.quantize_to_scale = false;
        ep.follow_song_scale = false;
        ep.root_key = 5;
        ep.scale = ScaleType::Dorian;
        ep.dry_through = false;
        ep.probability_pct = 75;
        ep.swing_pct = 60;
        blk.processors().add(std::make_unique<MidiNoteEchoProcessor>(ep));

        const std::string json = ProjectSerializer::toJsonString(s);
        Song loaded;
        std::string err;
        CHECK(ProjectSerializer::fromJsonString(json, loaded, &err));
        const MidiBlock* lb = loaded.findBlock("BATCH3_TEST");
        CHECK(lb != nullptr && lb->processors().size() == 2);
        if (lb && lb->processors().size() == 2) {
            const auto* lmm = dynamic_cast<const MidiModulatorProcessor*>(lb->processors().stage(0));
            CHECK(lmm != nullptr);
            if (lmm) {
                CHECK(lmm->params().cc_number == 71);
                CHECK(lmm->params().waveform == ModWaveform::Step16);
                CHECK(lmm->params().trigger_mode == ModTriggerMode::WhileNotesHeld);
                CHECK(lmm->params().rate_ticks == kPPQ * 2);
                CHECK(lmm->params().min_val == 15 && lmm->params().max_val == 115);
                CHECK(lmm->params().curve_shape == -35);
                CHECK(lmm->params().phase_deg == 90);
                CHECK(lmm->params().resolution_ticks == kPPQ / 16);
                CHECK(lmm->params().min_delta == 4);
                CHECK(lmm->params().step_values[0] == 123);
                CHECK(lmm->params().step_values[15] == 17);
            }
            const auto* lme = dynamic_cast<const MidiNoteEchoProcessor*>(lb->processors().stage(1));
            CHECK(lme != nullptr);
            if (lme) {
                CHECK(lme->params().delay_ticks == kPPQ / 2);
                CHECK(lme->params().repeats == 5);
                CHECK(lme->params().vel_decay_pct == 62);
                CHECK(lme->params().gate_scale_pct == 110);
                CHECK(lme->params().pitch_step == 4);
                CHECK(!lme->params().quantize_to_scale);
                CHECK(!lme->params().follow_song_scale);
                CHECK(lme->params().root_key == 5);
                CHECK(lme->params().scale == ScaleType::Dorian);
                CHECK(!lme->params().dry_through);
                CHECK(lme->params().probability_pct == 75);
                CHECK(lme->params().swing_pct == 60);
            }
        }
    }
}

void testFxPresetSerializationAndStarters() {
    using namespace midiseq;
    std::cout << "  [FX Presets] testing 8 starter presets, round-trip, forward-compat, file I/O...\n";

    // 1. Starter presets across 7 genres (12 total), valid schema, lossless round-trip, non-empty output
    const auto starters = ProjectSerializer::buildStarterFxPresets();
    CHECK(starters.size() == 12);
    std::set<std::string> categories;
    ProcessorContext ctx;
    ctx.bpm = 120.0;
    ctx.root_key = 0;
    ctx.scale = ScaleType::Major;
    ctx.default_channel = 0;

    for (const auto& preset : starters) {
        CHECK(!preset.name.empty());
        CHECK(!preset.category.empty());
        CHECK(!preset.processors.empty());
        categories.insert(preset.category);

        const std::string json = ProjectSerializer::toFxPresetJsonString(preset);
        CHECK(json.find("\"schema\": \"midiseq.fx_preset\"") != std::string::npos);
        CHECK(json.find("\"schema_version\": 1") != std::string::npos);

        FxPresetData loaded;
        std::string err;
        std::vector<std::string> skipped;
        CHECK(ProjectSerializer::fromFxPresetJsonString(json, loaded, &err, &skipped));
        CHECK(skipped.empty());
        CHECK(loaded.name == preset.name);
        CHECK(loaded.category == preset.category);
        CHECK(loaded.description == preset.description);
        CHECK(loaded.tags.size() == preset.tags.size());
        CHECK(loaded.recommended_bars == preset.recommended_bars);
        CHECK(loaded.recommended_lpb == preset.recommended_lpb);
        CHECK(loaded.recommended_channel == preset.recommended_channel);
        CHECK(loaded.processors.size() == preset.processors.size());

        // Verify each starter produces musical notes or CCs when rendered
        std::vector<NoteEvent> seed;
        if (loaded.processors.stage(0) && !loaded.processors.stage(0)->isGenerator()) {
            seed.push_back({1, 0, kPPQ * 4, 0, 60, 100, 0});
            seed.push_back({2, 0, kPPQ * 4, 0, 64, 96, 0});
            seed.push_back({3, 0, kPPQ * 4, 0, 67, 96, 0});
        }
        const auto ev = loaded.processors.renderEvents(
            seed, static_cast<Tick>(std::max(1, loaded.recommended_bars)) * 4 * kPPQ, ctx);
        CHECK(!ev.notes.empty() || !ev.cc_messages.empty());
    }
    CHECK(categories.count("Jazz") == 1);
    CHECK(categories.count("CityPop") == 1);
    CHECK(categories.count("Funk") == 1);
    CHECK(categories.count("Electronica") == 1);
    CHECK(categories.count("Pop") == 1);
    CHECK(categories.count("Ballad") == 1);
    CHECK(categories.count("Cinematic") == 1);

    // 2. Forward compatibility: unknown fields ignored, unknown FX type recorded in skipped_types_out
    {
        const std::string future_json = R"({
  "schema": "midiseq.fx_preset",
  "schema_version": 1,
  "name": "Future Test",
  "category": "Experimental",
  "future_metadata": { "nested": [1, 2, 3] },
  "processors": [
    { "type": "ScaleQuantizer", "enabled": true, "params": { "root_key": 2, "scale": 4, "follow_song_scale": false } },
    { "type": "FutureGranularFX", "enabled": true, "params": { "grain_ms": 42 } },
    { "type": "MidiNoteEcho", "enabled": false, "delay_ticks": 480, "repeats": 3 }
  ]
})";
        FxPresetData loaded;
        std::string err;
        std::vector<std::string> skipped;
        CHECK(ProjectSerializer::fromFxPresetJsonString(future_json, loaded, &err, &skipped));
        CHECK(loaded.name == "Future Test");
        CHECK(loaded.category == "Experimental");
        CHECK(skipped.size() == 1);
        if (skipped.size() == 1) {
            CHECK(skipped[0] == "FutureGranularFX");
        }
        CHECK(loaded.processors.size() == 2);
        if (loaded.processors.size() == 2) {
            const auto* sq = dynamic_cast<const ScaleQuantizerProcessor*>(loaded.processors.stage(0));
            CHECK(sq != nullptr && sq->params().root_key == 2 && sq->params().scale == ScaleType::Dorian);
            const auto* me = dynamic_cast<const MidiNoteEchoProcessor*>(loaded.processors.stage(1));
            CHECK(me != nullptr && !me->isEnabled() && me->params().delay_ticks == 480 && me->params().repeats == 3);
        }
    }

    // 3. File save/load round-trip in temp directory
    {
        const auto tmp_path =
            std::filesystem::temp_directory_path() / "midiseq_fx_preset_roundtrip_test.mfx.json";
        std::filesystem::remove(tmp_path);
        std::string err;
        CHECK(ProjectSerializer::saveFxPresetToFile(tmp_path.string(), starters[0], &err));
        FxPresetData loaded;
        std::vector<std::string> skipped;
        CHECK(ProjectSerializer::loadFxPresetFromFile(tmp_path.string(), loaded, &err, &skipped));
        CHECK(skipped.empty());
        CHECK(loaded.name == starters[0].name);
        CHECK(loaded.processors.size() == starters[0].processors.size());
        std::filesystem::remove(tmp_path);
    }
}

void testDummyCcFxMatrixStage1() {
    using namespace midiseq;

    // 1. Evaluate mapping rules: Combo (Direct & Stepped), Numeric (Linear, reversed, Direct), CheckBox (normal & invert)
    {
        ChordGeneratorProcessor cg;
        const auto q_spec = cg.findParamSpec("quality");
        CHECK(q_spec.has_value() && q_spec->kind == ParamControlKind::Combo && q_spec->combo_items.size() == 25);
        if (q_spec) {
            auto b_direct = defaultBindingForSpec(*q_spec, 50);
            CHECK(b_direct.mode == CcMapMode::Direct);
            CHECK(static_cast<int>(evaluateCcBindingValue(*q_spec, b_direct, 2)) == static_cast<int>(ChordQuality::Maj7));
            CHECK(static_cast<int>(evaluateCcBindingValue(*q_spec, b_direct, 127)) == 24);

            CcParamBinding b_step = b_direct;
            b_step.mode = CcMapMode::Stepped;
            CHECK(static_cast<int>(evaluateCcBindingValue(*q_spec, b_step, 0)) == 0);
            CHECK(static_cast<int>(evaluateCcBindingValue(*q_spec, b_step, 127)) == 24);
            for (int i = 0; i < 25; ++i) {
                const uint8_t inv_d = inverseCcBindingValue(*q_spec, b_direct, i);
                CHECK(static_cast<int>(evaluateCcBindingValue(*q_spec, b_direct, inv_d)) == i);
                const uint8_t inv_s = inverseCcBindingValue(*q_spec, b_step, i);
                CHECK(static_cast<int>(evaluateCcBindingValue(*q_spec, b_step, inv_s)) == i);
            }
        }

        const auto strum_spec = cg.findParamSpec("strum_ticks");
        CHECK(strum_spec.has_value() && strum_spec->kind == ParamControlKind::Numeric);
        if (strum_spec) {
            CcParamBinding b_rev;
            b_rev.cc_number = 51;
            b_rev.param_id = "strum_ticks";
            b_rev.mode = CcMapMode::Linear;
            b_rev.out_min = 120.0;
            b_rev.out_max = 0.0;
            CHECK(static_cast<int>(evaluateCcBindingValue(*strum_spec, b_rev, 0)) == 120);
            CHECK(static_cast<int>(evaluateCcBindingValue(*strum_spec, b_rev, 127)) == 0);
            CHECK(inverseCcBindingValue(*strum_spec, b_rev, 120.0) == 0);
            CHECK(inverseCcBindingValue(*strum_spec, b_rev, 0.0) == 127);
            CHECK(static_cast<int>(evaluateCcBindingValue(*strum_spec, b_rev, inverseCcBindingValue(*strum_spec, b_rev, 60.0))) == 60);
        }

        const auto d2_spec = cg.findParamSpec("drop2");
        CHECK(d2_spec.has_value() && d2_spec->kind == ParamControlKind::CheckBox);
        if (d2_spec) {
            auto b_sw = defaultBindingForSpec(*d2_spec, 52);
            CHECK(evaluateCcBindingValue(*d2_spec, b_sw, 63) < 0.5);
            CHECK(evaluateCcBindingValue(*d2_spec, b_sw, 64) >= 0.5);
            CHECK(inverseCcBindingValue(*d2_spec, b_sw, 1.0) == 127);
            CHECK(inverseCcBindingValue(*d2_spec, b_sw, 0.0) == 0);
            b_sw.invert = true;
            CHECK(evaluateCcBindingValue(*d2_spec, b_sw, 63) >= 0.5);
            CHECK(evaluateCcBindingValue(*d2_spec, b_sw, 64) < 0.5);
            CHECK(inverseCcBindingValue(*d2_spec, b_sw, 1.0) == 0);
            CHECK(inverseCcBindingValue(*d2_spec, b_sw, 0.0) == 127);
        }
    }

    // 2. Reflection sanity across all 4 Stage 1 FX
    {
        ChordGeneratorProcessor cg;
        ChordVariationProcessor cv;
        ArpeggiatorProcessor arp;
        GrooveHumanizerProcessor gh;
        CHECK(cg.findParamSpec("quality").has_value() && cg.findParamSpec("drop2").has_value());
        CHECK(cv.findParamSpec("style").has_value() && cv.findParamSpec("inversion_offset").has_value());
        CHECK(arp.findParamSpec("mode").has_value() && arp.findParamSpec("step_ticks").has_value() &&
              arp.findParamSpec("gate_pct").has_value());
        CHECK(gh.findParamSpec("swing_pct").has_value() && gh.findParamSpec("pocket_ticks").has_value() &&
              gh.findParamSpec("preserve_chords").has_value());
        CHECK(arp.applyModulatedParam("step_ticks", 4));  // 1/16T = 160t
        CHECK(arp.params().step_ticks == kPPQ / 6);
        CHECK(arp.applyModulatedParam("gate_pct", 50));
        CHECK(std::abs(arp.params().gate - 0.5) < 1e-6);
        CHECK(gh.applyModulatedParam("pocket_ticks", 22));
        CHECK(gh.params().pocket_ticks == 22);
    }

    // 3. 1-to-N multi-FX broadcast + same-tick CC-before-NoteOn + base-param isolation + consume filter
    {
        MidiBlock blk("M01", "Matrix Test", 0, kPPQ * 4, 4);
        blk.addNote(0, kPPQ - 40, 60, 100);     // C4 at tick 0 -> Major {60, 64, 67}
        blk.addNote(kPPQ, kPPQ - 40, 60, 100);  // C4 at tick 960 -> CC50 switches to Minor + Drop2
        blk.setCCEvent(kPPQ, 50, 1);            // Same tick as NoteOn #2: ChordGen=Minor(1), ChordVar=Open(1)
        blk.setCCEvent(kPPQ, 74, 99);           // Unbound real CC must pass through untouched

        ChordParams cp;
        cp.quality = ChordQuality::Major;
        auto cg = std::make_unique<ChordGeneratorProcessor>(cp);
        CcParamBinding b_q;
        b_q.cc_number = 50;
        b_q.param_id = "quality";
        b_q.mode = CcMapMode::Direct;
        cg->setCcBinding(b_q);

        ChordVariationParams cvp;
        cvp.style = VoicingStyle::Close;
        cvp.cluster_window_ticks = 0;  // Flush immediately on the same tick for exact tick assertions
        auto cv = std::make_unique<ChordVariationProcessor>(cvp);
        CcParamBinding b_s;
        b_s.cc_number = 50;
        b_s.param_id = "style";
        b_s.mode = CcMapMode::Direct;
        cv->setCcBinding(b_s);

        blk.processors().add(std::move(cg));
        blk.processors().add(std::move(cv));

        const auto matrix = blk.processors().collectCcMatrix(false);
        CHECK(matrix.size() == 2);
        CHECK(blk.processors().describeCcBindings(50).find("+1") != std::string::npos);

        ProcessorContext ctx{120.0, 0, 0, ScaleType::Major};
        const auto rendered = blk.renderEffectiveEvents(ctx);

        // Verify base params were NOT mutated by offline render
        const auto* orig_cg = dynamic_cast<const ChordGeneratorProcessor*>(blk.processors().stage(0));
        const auto* orig_cv = dynamic_cast<const ChordVariationProcessor*>(blk.processors().stage(1));
        CHECK(orig_cg && orig_cg->params().quality == ChordQuality::Major);
        CHECK(orig_cv && orig_cv->params().style == VoicingStyle::Close);

        // Check pitches at tick 0 (Major -> includes pitch class 4 = E) and tick 960 (Minor -> includes pc 3 = Eb)
        bool tick0_has_e = false;
        bool tick960_has_eb = false;
        bool tick960_has_e = false;
        for (const auto& n : rendered.notes) {
            if (n.start_tick == 0 && (n.pitch % 12) == 4) tick0_has_e = true;
            if (n.start_tick == kPPQ && (n.pitch % 12) == 3) tick960_has_eb = true;
            if (n.start_tick == kPPQ && (n.pitch % 12) == 4) tick960_has_e = true;
        }
        CHECK(tick0_has_e);
        CHECK(tick960_has_eb);
        CHECK(!tick960_has_e);

        // Dummy CC50 consumed from output; CC74 preserved; source ccEvents() keeps CC50
        bool out_has_cc50 = false;
        bool out_has_cc74 = false;
        for (const auto& ev : rendered.cc_events) {
            if (ev.cc_number == 50) out_has_cc50 = true;
            if (ev.cc_number == 74 && ev.value == 99) out_has_cc74 = true;
        }
        CHECK(!out_has_cc50);
        CHECK(out_has_cc74);
        CHECK(blk.hasCC(50));

        // 4. Reorder / Duplicate safety: bindings move & duplicate with the processor
        CHECK(blk.processors().move(0, 1));
        const auto* moved_cg = dynamic_cast<const ChordGeneratorProcessor*>(blk.processors().stage(1));
        CHECK(moved_cg && moved_cg->findCcBinding("quality") != nullptr);
        CHECK(blk.processors().duplicate(1));
        CHECK(blk.processors().totalCcBindingCount(false) == 3);
        blk.processors().remove(2);

        // 5. .msq.json and .mfx.json serialization round-trip preserves cc_bindings
        Song song;
        song.blocks["M01"] = blk;
        const std::string proj_json = ProjectSerializer::toJsonString(song);
        Song loaded_song;
        std::string err;
        CHECK(ProjectSerializer::fromJsonString(proj_json, loaded_song, &err));
        const auto* l_blk = loaded_song.findBlock("M01");
        CHECK(l_blk && l_blk->processors().totalCcBindingCount(false) == 2);

        FxPresetData preset;
        preset.name = "CC Matrix Preset";
        preset.processors = blk.processors().clone();
        const std::string preset_json = ProjectSerializer::toFxPresetJsonString(preset);
        FxPresetData loaded_preset;
        CHECK(ProjectSerializer::fromFxPresetJsonString(preset_json, loaded_preset, &err));
        CHECK(loaded_preset.processors.totalCcBindingCount(false) == 2);

        // 6. Bake drops consumed Dummy CC50 while preserving CC74
        blk.bakeProcessorsInPlace(ctx);
        CHECK(blk.processors().empty());
        CHECK(!blk.hasCC(50));
        CHECK(blk.hasCC(74));
    }
}

void testDummyCcFxMatrixStage2() {
    using namespace midiseq;

    // 1. All 11 FX processors expose non-empty modulatableParams()
    {
        CHECK(!ScaleQuantizerProcessor().modulatableParams().empty());
        CHECK(!ChordGeneratorProcessor().modulatableParams().empty());
        CHECK(!ChordProgressionProcessor().modulatableParams().empty());
        CHECK(!ChordVariationProcessor().modulatableParams().empty());
        CHECK(!ArpeggiatorProcessor().modulatableParams().empty());
        CHECK(!DrumPatternProcessor().modulatableParams().empty());
        CHECK(!BasslineProcessor().modulatableParams().empty());
        CHECK(!RhythmCompProcessor().modulatableParams().empty());
        CHECK(!GrooveHumanizerProcessor().modulatableParams().empty());
        CHECK(!MidiModulatorProcessor().modulatableParams().empty());
        CHECK(!MidiNoteEchoProcessor().modulatableParams().empty());
    }

    // 2. Zero-note generator modulation: DrumPattern densities spike on Bar 2 via Dummy CC50
    {
        MidiBlock blk("D01", "Drum Matrix", 9, kPPQ * 8, 4);  // 2 bars, NO input notes
        blk.setCCEvent(0, 50, 0);            // Bar 1: kick=0%, hat=0%
        blk.setCCEvent(kPPQ * 4, 50, 127);   // Bar 2: kick=100%, hat=100%

        DrumPatternParams dp;
        dp.source = DrumSource::Preset;
        dp.preset = DrumPreset::Funk16Beat;
        dp.kick_density = 50;
        dp.snare_density = 0;
        dp.hat_density = 50;
        dp.ghost_amount = 0;
        dp.fill_every_bars = 0;
        auto proc = std::make_unique<DrumPatternProcessor>(dp);
        proc->setCcBinding({50, "kick_density", CcMapMode::Linear, 0.0, 100.0, false, true});
        proc->setCcBinding({50, "hat_density", CcMapMode::Linear, 0.0, 100.0, false, true});
        blk.processors().add(std::move(proc));

        ProcessorContext ctx{120.0, 0, 0, ScaleType::Major};
        const auto rendered = blk.renderEffectiveEvents(ctx);
        int bar1_hits = 0;
        int bar2_hits = 0;
        for (const auto& n : rendered.notes) {
            if (n.start_tick < kPPQ * 4) ++bar1_hits;
            else ++bar2_hits;
        }
        CHECK(bar1_hits == 0);
        CHECK(bar2_hits > 8);
        CHECK(rendered.cc_events.empty());  // Dummy CC50 consumed
        const auto* orig = dynamic_cast<const DrumPatternProcessor*>(blk.processors().stage(0));
        CHECK(orig && orig->params().kick_density == 50 && orig->params().hat_density == 50);
    }

    // 3. ChordProgression cache invalidation: CC51 bumps base_octave at Bar 2
    {
        MidiBlock blk("CP1", "Prog Matrix", 0, kPPQ * 8, 4);
        blk.setCCEvent(0, 51, 2);           // Direct octave=2
        blk.setCCEvent(kPPQ * 4, 51, 4);    // Direct octave=4
        ChordProgressionParams cp;
        cp.trigger_mode = ProgressionTriggerMode::AutoGrid;
        cp.chord_ticks = kPPQ * 4;
        cp.base_octave = 3;
        auto proc = std::make_unique<ChordProgressionProcessor>(cp);
        proc->setCcBinding({51, "base_octave", CcMapMode::Direct, 1.0, 6.0, false, true});
        blk.processors().add(std::move(proc));

        const auto rendered = blk.renderEffectiveEvents({120.0, 0, 0, ScaleType::Major});
        int bar1_pitch = -1;
        int bar2_pitch = -1;
        for (const auto& n : rendered.notes) {
            if (n.start_tick < kPPQ * 4 && bar1_pitch < 0) bar1_pitch = n.pitch;
            if (n.start_tick >= kPPQ * 4 && bar2_pitch < 0) bar2_pitch = n.pitch;
        }
        CHECK(bar1_pitch >= 0 && bar2_pitch >= 0);
        if (bar1_pitch >= 0 && bar2_pitch >= 0) {
            CHECK(bar2_pitch >= bar1_pitch + 12);
        }
    }

    // 4. ScaleQuantizer: CC52 flips scale between Major (1) and PentatonicMinor (7)
    {
        MidiBlock blk("SQ1", "ScaleQ Matrix", 0, kPPQ * 4, 4);
        blk.addNote(0, 200, 61, 100);     // C#4 -> C4 (60) in C Major
        blk.addNote(kPPQ, 200, 64, 100);  // E4 -> Eb4 (63) in C PentatonicMinor
        blk.setCCEvent(0, 52, static_cast<uint8_t>(ScaleType::Major));
        blk.setCCEvent(kPPQ, 52, static_cast<uint8_t>(ScaleType::PentatonicMinor));
        ScaleQuantizerParams sp;
        sp.root_key = 0;
        sp.scale = ScaleType::Chromatic;
        sp.follow_song_scale = false;
        auto proc = std::make_unique<ScaleQuantizerProcessor>(sp);
        proc->setCcBinding({52, "scale", CcMapMode::Direct, 0.0, 8.0, false, true});
        blk.processors().add(std::move(proc));

        const auto rendered = blk.renderEffectiveEvents({120.0, 0, 0, ScaleType::Chromatic});
        CHECK(rendered.notes.size() == 2);
        if (rendered.notes.size() == 2) {
            CHECK(rendered.notes[0].pitch == 60);
            CHECK(rendered.notes[1].pitch == 63);
        }
    }

    // 5. BasslineGenerator & RhythmComp reflection + MidiModulator + MidiNoteEcho modulation
    {
        BasslineProcessor bl;
        CHECK(bl.applyModulatedParam("octave_shift", -2));
        CHECK(bl.params().octave_shift == -2);
        CHECK(bl.applyModulatedParam("density", 88));
        CHECK(bl.params().density == 88);

        RhythmCompProcessor rc;
        CHECK(rc.applyModulatedParam("strum_ticks", 45));
        CHECK(rc.params().strum_ticks == 45);
        CHECK(rc.applyModulatedParam("voicing_split", 2));
        CHECK(rc.params().voicing_split == RhythmVoicingSplit::GhostTopOnly);

        // MidiModulator: CC53 sets min_val & max_val to 90 at tick 0 -> emitted CC74 hits 90, CC53 consumed
        MidiBlock mblk("MM1", "Mod Matrix", 0, kPPQ * 2, 4);
        mblk.setCCEvent(0, 53, 90);
        MidiModulatorParams mp;
        mp.cc_number = 74;
        mp.trigger_mode = ModTriggerMode::Always;
        mp.min_val = 10;
        mp.max_val = 40;
        auto mproc = std::make_unique<MidiModulatorProcessor>(mp);
        mproc->setCcBinding({53, "min_val", CcMapMode::Direct, 0.0, 127.0, false, true});
        mproc->setCcBinding({53, "max_val", CcMapMode::Direct, 0.0, 127.0, false, true});
        mblk.processors().add(std::move(mproc));
        const auto mrend = mblk.renderEffectiveEvents({120.0, 0, 0, ScaleType::Major});
        bool saw_cc74_90 = false;
        bool saw_cc53 = false;
        for (const auto& ev : mrend.cc_events) {
            if (ev.cc_number == 74 && ev.value == 90) saw_cc74_90 = true;
            if (ev.cc_number == 53) saw_cc53 = true;
        }
        CHECK(saw_cc74_90);
        CHECK(!saw_cc53);

        // MidiNoteEcho: CC54 switches repeats=2 and pitch_step=12 mid-block
        MidiBlock eblk("ME1", "Echo Matrix", 0, kPPQ * 4, 4);
        eblk.addNote(0, 120, 60, 100);
        eblk.setCCEvent(0, 54, 2);
        eblk.setCCEvent(0, 55, 1);  // dry_through = false (<64)
        MidiNoteEchoParams ep;
        ep.delay_ticks = kPPQ / 2;
        ep.repeats = 1;
        ep.pitch_step = 12;
        ep.quantize_to_scale = false;
        ep.dry_through = true;
        auto eproc = std::make_unique<MidiNoteEchoProcessor>(ep);
        eproc->setCcBinding({54, "repeats", CcMapMode::Direct, 1.0, 8.0, false, true});
        eproc->setCcBinding({55, "dry_through", CcMapMode::Direct, 0.0, 1.0, false, true});
        eblk.processors().add(std::move(eproc));
        const auto erend = eblk.renderEffectiveEvents({120.0, 0, 0, ScaleType::Chromatic});
        CHECK(erend.notes.size() == 2);  // wet-only, 2 repeats at 72 & 84
        if (erend.notes.size() == 2) {
            CHECK(erend.notes[0].pitch == 72);
            CHECK(erend.notes[1].pitch == 84);
        }
    }

    // 6. Dynamic 4-beat chord switching within a single Block via CC50
    // Beat 1: 0 (Major {60,64,67}), Beat 2: 1 (Minor {60,63,67}),
    // Beat 3: 2 (Maj7 {60,64,67,71}), Beat 4: 4 (Dom7 {60,64,67,70})
    {
        MidiBlock cblk("CH4", "Dynamic 4 Chords", 0, kPPQ * 4, 4);
        for (int b = 0; b < 4; ++b) {
            cblk.addNote(b * kPPQ, kPPQ - 40, 60, 100);
        }
        cblk.setCCEvent(0, 50, static_cast<uint8_t>(ChordQuality::Major));
        cblk.setCCEvent(kPPQ, 50, static_cast<uint8_t>(ChordQuality::Minor));
        cblk.setCCEvent(2 * kPPQ, 50, static_cast<uint8_t>(ChordQuality::Maj7));
        cblk.setCCEvent(3 * kPPQ, 50, static_cast<uint8_t>(ChordQuality::Dom7));

        auto cg = std::make_unique<ChordGeneratorProcessor>();
        cg->setCcBinding({50, "quality", CcMapMode::Direct, 0.0, 24.0, false, true});
        cblk.processors().add(std::move(cg));

        const auto rend = cblk.renderEffectiveEvents({120.0, 0, 0, ScaleType::Major});
        auto beatPitches = [&](Tick tick) {
            std::vector<uint8_t> ps;
            for (const auto& n : rend.notes) {
                if (n.start_tick == tick) ps.push_back(n.pitch);
            }
            std::sort(ps.begin(), ps.end());
            return ps;
        };
        CHECK((beatPitches(0) == std::vector<uint8_t>{60, 64, 67}));
        CHECK((beatPitches(kPPQ) == std::vector<uint8_t>{60, 63, 67}));
        CHECK((beatPitches(2 * kPPQ) == std::vector<uint8_t>{60, 64, 67, 71}));
        CHECK((beatPitches(3 * kPPQ) == std::vector<uint8_t>{60, 64, 67, 70}));
        CHECK(rend.cc_events.empty());
    }
}

void testChordOptimizerProcessor() {
    using namespace midiseq;
    std::cout << "  [ChordOptimizer] testing Viterbi DP, bass modes, pools, LIL, loop wrap, KeepTop, chain & CC...\n";

    auto extractChords = [](const std::vector<NoteEvent>& notes) {
        std::map<Tick, std::vector<uint8_t>> by_tick;
        for (const auto& n : notes) {
            by_tick[n.start_tick].push_back(n.pitch);
        }
        std::vector<std::pair<Tick, std::vector<uint8_t>>> out;
        for (auto& kv : by_tick) {
            std::sort(kv.second.begin(), kv.second.end());
            out.push_back(std::move(kv));
        }
        return out;
    };
    auto pcSet = [](const std::vector<uint8_t>& pitches) {
        std::set<int> pcs;
        for (uint8_t p : pitches) pcs.insert(p % 12);
        return pcs;
    };
    auto avgSpread = [](const std::vector<std::pair<Tick, std::vector<uint8_t>>>& chords) {
        double sum = 0.0;
        int cnt = 0;
        for (const auto& kv : chords) {
            if (kv.second.size() >= 2) {
                sum += static_cast<double>(kv.second.back() - kv.second.front());
                ++cnt;
            }
        }
        return (cnt > 0) ? (sum / cnt) : 0.0;
    };

    // Build I-V-vi-IV progression with intentionally wide root jumps (C4, G2, A4, F2)
    std::vector<NoteEvent> jumpy;
    uint64_t nid = 1;
    auto pushChord = [&](Tick tick, std::initializer_list<uint8_t> ps, Tick dur = kPPQ * 4) {
        for (uint8_t p : ps) {
            jumpy.push_back({nid++, tick, dur, 0, p, 96, 0});
        }
    };
    pushChord(0, {60, 64, 67, 71});         // Cmaj7 (high)
    pushChord(kPPQ * 4, {43, 47, 50, 53});  // G7 (low, muddy!)
    pushChord(kPPQ * 8, {69, 72, 76, 79});  // Am7 (very high)
    pushChord(kPPQ * 12, {41, 45, 48, 52}); // Fmaj7 (very low, muddy!)

    // 1. Default BalancedPop: KeepRootBass, reduces motion, preserves PCs, respects range, fixes LIL
    {
        ChordOptimizerParams p = ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop);
        ChordOptStats stats;
        const auto opt = ChordOptimizerProcessor::optimizeBlockNotes(jumpy, p, {}, {}, kPPQ * 16, &stats);
        const auto in_c = extractChords(jumpy);
        const auto out_c = extractChords(opt);
        CHECK(stats.chord_count == 4);
        CHECK(out_c.size() == 4);
        CHECK(stats.output_motion_st < stats.input_motion_st);
        CHECK(stats.low_interval_fixes >= 1);
        for (size_t i = 0; i < 4; ++i) {
            CHECK(pcSet(in_c[i].second) == pcSet(out_c[i].second));
            CHECK((out_c[i].second.front() % 12) == (in_c[i].second.front() % 12)); // KeepRootBass
            CHECK(out_c[i].second.front() >= p.min_pitch);
            CHECK(out_c[i].second.back() <= p.max_pitch);
        }
    }

    // 2. Bass strategies: FreeInversion <= SmoothSlash / KeepRootBass motion
    {
        auto p_keep = ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop);
        p_keep.voicing_pool = ChordOptVoicingPool::CloseOnly;
        p_keep.bass_strategy = ChordOptBassStrategy::KeepRootBass;
        ChordOptStats s_keep;
        ChordOptimizerProcessor::optimizeBlockNotes(jumpy, p_keep, {}, {}, kPPQ * 16, &s_keep);

        auto p_free = p_keep;
        p_free.bass_strategy = ChordOptBassStrategy::FreeInversion;
        ChordOptStats s_free;
        ChordOptimizerProcessor::optimizeBlockNotes(jumpy, p_free, {}, {}, kPPQ * 16, &s_free);

        auto p_slash = p_keep;
        p_slash.bass_strategy = ChordOptBassStrategy::SmoothSlash;
        ChordOptStats s_slash;
        const auto out_slash = ChordOptimizerProcessor::optimizeBlockNotes(jumpy, p_slash, {}, {}, kPPQ * 16, &s_slash);
        CHECK(s_free.output_motion_st <= s_keep.output_motion_st);
        CHECK(s_slash.output_motion_st <= s_keep.output_motion_st);
        CHECK(!out_slash.empty());
    }

    // 3. Voicing pools spread ordering: CloseOnly < OpenSpread, PianoSplit >= CloseOnly
    {
        auto base = ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop);
        base.min_pitch = 36;
        base.max_pitch = 84;
        base.bass_strategy = ChordOptBassStrategy::KeepRootBass;

        auto p_close = base;
        p_close.voicing_pool = ChordOptVoicingPool::CloseOnly;
        p_close.openness_pct = 0;
        const auto close_c = extractChords(ChordOptimizerProcessor::optimizeBlockNotes(jumpy, p_close, {}, {}, kPPQ * 16));

        auto p_open = base;
        p_open.voicing_pool = ChordOptVoicingPool::OpenSpread;
        p_open.openness_pct = 100;
        const auto open_c = extractChords(ChordOptimizerProcessor::optimizeBlockNotes(jumpy, p_open, {}, {}, kPPQ * 16));

        auto p_drop = base;
        p_drop.voicing_pool = ChordOptVoicingPool::Drop2Drop3;
        const auto drop_c = extractChords(ChordOptimizerProcessor::optimizeBlockNotes(jumpy, p_drop, {}, {}, kPPQ * 16));

        auto p_split = base;
        p_split.voicing_pool = ChordOptVoicingPool::PianoSplit;
        const auto split_c = extractChords(ChordOptimizerProcessor::optimizeBlockNotes(jumpy, p_split, {}, {}, kPPQ * 16));

        CHECK(avgSpread(open_c) > avgSpread(close_c));
        CHECK(avgSpread(drop_c) >= avgSpread(close_c));
        CHECK(avgSpread(split_c) > avgSpread(close_c));
        // PianoSplit LH/RH separation >= 5 semitones
        for (const auto& kv : split_c) {
            CHECK(kv.second.size() >= 3);
            CHECK(static_cast<int>(kv.second[1]) - static_cast<int>(kv.second[0]) >= 5);
        }
    }

    // 4. Low-Interval Guard resolves muddy C2-E2-G2
    {
        std::vector<NoteEvent> muddy = {
            {1, 0, kPPQ * 4, 0, 36, 100, 0},
            {2, 0, kPPQ * 4, 0, 40, 100, 0},
            {3, 0, kPPQ * 4, 0, 43, 100, 0},
        };
        ChordOptimizerParams p = ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop);
        p.min_pitch = 36;
        p.max_pitch = 72;
        p.low_interval_guard = true;
        ChordOptStats stats;
        const auto out = ChordOptimizerProcessor::optimizeBlockNotes(muddy, p, {}, {}, kPPQ * 4, &stats);
        const auto out_c = extractChords(out);
        CHECK(out_c.size() == 1);
        CHECK(stats.low_interval_fixes == 1);
        CHECK(static_cast<int>(out_c[0].second[1]) - static_cast<int>(out_c[0].second[0]) >= 5);
    }

    // 5. Loop-aware cyclic wrap optimization
    {
        ChordOptimizerParams p = ChordOptimizerProcessor::presetParams(ChordOptPreset::TightComp);
        p.loop_aware = true;
        ChordOptStats stats;
        ChordOptimizerProcessor::optimizeBlockNotes(jumpy, p, {}, {}, kPPQ * 16, &stats);
        CHECK(stats.loop_output_motion_st < stats.loop_input_motion_st);
    }

    // 6. Keep Top Melody locks highest pitch of every chord
    {
        std::vector<NoteEvent> mel_chords;
        uint64_t id = 1;
        auto add = [&](Tick t, std::initializer_list<uint8_t> ps) {
            for (uint8_t x : ps) mel_chords.push_back({id++, t, kPPQ * 4, 0, x, 96, 0});
        };
        add(0, {48, 52, 55, 76});         // top = E5 (76)
        add(kPPQ * 4, {41, 45, 48, 72});  // top = C5 (72)
        add(kPPQ * 8, {43, 47, 50, 79});  // top = G5 (79)
        ChordOptimizerParams p = ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop);
        p.keep_top_melody = true;
        p.min_pitch = 48;
        p.max_pitch = 84;
        const auto opt = ChordOptimizerProcessor::optimizeBlockNotes(mel_chords, p, {}, {}, kPPQ * 12);
        const auto in_c = extractChords(mel_chords);
        const auto out_c = extractChords(opt);
        CHECK(out_c.size() == 3);
        for (size_t i = 0; i < 3; ++i) {
            CHECK(out_c[i].second.back() == in_c[i].second.back());
            CHECK(pcSet(out_c[i].second) == pcSet(in_c[i].second));
        }
    }

    // 7. Single-note pass-through untouched
    {
        std::vector<NoteEvent> mixed = jumpy;
        mixed.push_back({999, kPPQ * 16, kPPQ, 0, 81, 110, 0}); // isolated high note A5
        ChordOptimizerParams p = ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop);
        const auto opt = ChordOptimizerProcessor::optimizeBlockNotes(mixed, p, {}, {}, kPPQ * 20);
        bool found_solo = false;
        for (const auto& n : opt) {
            if (n.start_tick == kPPQ * 16 && n.pitch == 81 && n.velocity == 110) {
                found_solo = true;
            }
        }
        CHECK(found_solo);
    }

    // 8. Segmented ProcessorChain::renderEvents() + downstream RhythmComp + MidiModulator
    {
        ProcessorChain chain;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::PopAxis;
        chain.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Diatonic7th;
        cgp.follow_song_scale = true;
        chain.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        chain.add(std::make_unique<ChordOptimizerProcessor>(
            ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop)));
        RhythmCompParams rcp;
        rcp.preset = RhythmPreset::CityPopEP;
        chain.add(std::make_unique<RhythmCompProcessor>(rcp));
        MidiModulatorParams mp;
        mp.cc_number = 11;
        mp.waveform = ModWaveform::Sine;
        mp.rate_ticks = kPPQ * 4;
        chain.add(std::make_unique<MidiModulatorProcessor>(mp));

        const auto rendered = chain.renderEvents({}, kPPQ * 16, {120.0, 0, 0, ScaleType::Major});
        CHECK(!rendered.notes.empty());
        CHECK(!rendered.cc_messages.empty());
    }

    // 9. Dynamic Dummy-CC modulation mid-block on ChordOptimizer + CC consumption
    {
        MidiBlock blk;
        blk.id = "COCC";
        blk.length_ticks = kPPQ * 8;
        blk.default_channel = 0;
        blk.addNote(0, kPPQ * 4, 48, 96);
        blk.addNote(0, kPPQ * 4, 52, 96);
        blk.addNote(0, kPPQ * 4, 55, 96);
        blk.addNote(0, kPPQ * 4, 59, 96);
        blk.addNote(kPPQ * 4, kPPQ * 4, 48, 96);
        blk.addNote(kPPQ * 4, kPPQ * 4, 52, 96);
        blk.addNote(kPPQ * 4, kPPQ * 4, 55, 96);
        blk.addNote(kPPQ * 4, kPPQ * 4, 59, 96);
        // CC50=1 -> CloseOnly at tick 0; CC50=2 -> OpenSpread at bar 2
        blk.setCCEvent(0, 50, 1);
        blk.setCCEvent(kPPQ * 4, 50, 2);

        auto co = std::make_unique<ChordOptimizerProcessor>(
            ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop));
        auto p = co->params();
        p.min_pitch = 48;
        p.max_pitch = 84;
        co->setParams(p);
        co->setCcBinding({50, "voicing_pool", CcMapMode::Direct, 0.0, 4.0, false, true});
        blk.processors().add(std::move(co));

        const auto rend = blk.renderEffectiveEvents({120.0, 0, 0, ScaleType::Major});
        const auto chs = extractChords(rend.notes);
        CHECK(chs.size() == 2);
        const int sp0 = static_cast<int>(chs[0].second.back() - chs[0].second.front());
        const int sp1 = static_cast<int>(chs[1].second.back() - chs[1].second.front());
        CHECK(sp1 > sp0); // OpenSpread at bar 2 wider than CloseOnly at bar 1
        CHECK(rend.cc_events.empty()); // Dummy CC consumed
    }

    // 10. .mfx.json round-trip serialization
    {
        FxPresetData preset;
        preset.name = "CO Roundtrip";
        preset.category = "Pop";
        auto p = ChordOptimizerProcessor::presetParams(ChordOptPreset::JazzSmooth);
        p.keep_top_melody = true;
        p.openness_pct = 64;
        p.cluster_window_ticks = 30;
        preset.processors.add(std::make_unique<ChordOptimizerProcessor>(p));

        const std::string json = ProjectSerializer::toFxPresetJsonString(preset);
        FxPresetData loaded;
        std::string err;
        std::vector<std::string> skipped;
        CHECK(ProjectSerializer::fromFxPresetJsonString(json, loaded, &err, &skipped));
        CHECK(skipped.empty());
        CHECK(loaded.processors.size() == 1);
        const auto* co = dynamic_cast<const ChordOptimizerProcessor*>(loaded.processors.stage(0));
        CHECK(co != nullptr);
        if (co) {
            CHECK(co->params().preset == ChordOptPreset::JazzSmooth);
            CHECK(co->params().voicing_pool == ChordOptVoicingPool::Drop2Drop3);
            CHECK(co->params().bass_strategy == ChordOptBassStrategy::SmoothSlash);
            CHECK(co->params().keep_top_melody == true);
            CHECK(co->params().openness_pct == 64);
            CHECK(co->params().cluster_window_ticks == 30);
        }
    }
}

void testBlockCacheParallelAndAsyncCompiler() {
    using namespace midiseq;
    std::cout << "  [Perf Stage 1-3] testing persistent render cache, parallel pool equivalence, AsyncSongCompiler...\n";

    // Build a Song with 8 unique FX-heavy blocks (6 scale-following ChordOptimizer blocks + 2 fixed-drum blocks)
    Song song;
    song.bpm = 120.0;
    song.root_key = 0;
    song.scale = ScaleType::Major;

    for (int i = 0; i < 6; ++i) {
        const std::string bid = "FX" + std::to_string(i + 1);
        auto& blk = song.createBlock(bid, bid, static_cast<uint8_t>(i), kPPQ * 16, 4);
        ChordProgressionParams cpp;
        cpp.preset = static_cast<ProgressionPreset>(i % 4);
        cpp.follow_song_scale = true;
        blk.processors().add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Diatonic7th;
        cgp.follow_song_scale = true;
        blk.processors().add(std::make_unique<ChordGeneratorProcessor>(cgp));
        auto cop = ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop);
        cop.openness_pct = 20 + i * 12;
        blk.processors().add(std::make_unique<ChordOptimizerProcessor>(cop));
        song.addClip(static_cast<uint8_t>(i), bid, 0, kPPQ * 16);
    }
    for (int i = 0; i < 2; ++i) {
        const std::string bid = "DR" + std::to_string(i + 1);
        auto& blk = song.createBlock(bid, bid, 9, kPPQ * 16, 4);
        DrumPatternParams dp;
        dp.preset = (i == 0) ? DrumPreset::Rock : DrumPreset::Funk16Beat;
        dp.force_channel_10 = true;
        blk.processors().add(std::make_unique<DrumPatternProcessor>(dp));
        song.addClip(9, bid, static_cast<Tick>(i) * kPPQ * 16, kPPQ * 16);
    }

    // 1. Cold compile: all 8 miss; parallel kicks in when hardware_concurrency >= 2
    const SequenceData seq1 = song.compileToSequence(true);
    const auto st1 = song.lastCompileStats();
    CHECK(st1.last_unique_blocks == 8);
    CHECK(st1.last_cache_misses == 8);
    CHECK(st1.last_cache_hits == 0);
    if (std::thread::hardware_concurrency() >= 2) {
        CHECK(st1.last_parallel_used);
        CHECK(st1.last_worker_threads >= 2);
    }

    // 2. Warm compile after non-block edit (move clip + global volume): 8/8 cache hits!
    song.bpm = 132.0;
    song.setGlobalVolumeEvent(0, 80);
    const SequenceData seq2 = song.compileToSequence(true);
    const auto st2 = song.lastCompileStats();
    CHECK(st2.last_cache_hits == 8);
    CHECK(st2.last_cache_misses == 0);
    CHECK(!st2.last_parallel_used);
    CHECK(seq2.notes.size() == seq1.notes.size());
    for (size_t i = 0; i < seq1.notes.size(); ++i) {
        CHECK(seq2.notes[i].start_tick == seq1.notes[i].start_tick);
        CHECK(seq2.notes[i].pitch == seq1.notes[i].pitch);
        CHECK(seq2.notes[i].channel == seq1.notes[i].channel);
    }

    // 3. Edit 1 FX param in block FX3 -> 7 hits, 1 miss
    if (auto* blk3 = song.findBlock("FX3")) {
        auto* co = dynamic_cast<ChordOptimizerProcessor*>(blk3->processors().stage(2));
        CHECK(co != nullptr);
        if (co) {
            auto p = co->params();
            p.voicing_pool = ChordOptVoicingPool::PianoSplit;
            p.min_pitch = 36;
            p.max_pitch = 84;
            co->setParams(p);
        }
    }
    const SequenceData seq3 = song.compileToSequence(true);
    const auto st3 = song.lastCompileStats();
    CHECK(st3.last_cache_hits == 7);
    CHECK(st3.last_cache_misses == 1);
    CHECK(!seq3.notes.empty());

    // 4. Change global root_key -> only the 6 scale-following blocks miss; 2 DrumPattern blocks stay warm!
    song.root_key = 5;  // F
    const SequenceData seq4 = song.compileToSequence(true);
    const auto st4 = song.lastCompileStats();
    CHECK(st4.last_cache_hits == 2);
    CHECK(st4.last_cache_misses == 6);

    // 5. Block audition shares the exact same warm cache
    const auto aud = song.compileBlockAuditionSequence("FX1", true);
    CHECK(!aud.notes.empty());

    // 6. Parallel vs single-block sequential equivalence (bit-for-bit identical)
    std::vector<NoteEvent> seq_ref_notes;
    for (const auto& c : song.clips) {
        const auto* b = song.findBlock(c.block_id);
        CHECK(b != nullptr);
        if (!b) continue;
        const auto r = b->renderEffectiveEvents({song.bpm, 0, song.root_key, song.scale});
        const uint8_t out_ch = static_cast<uint8_t>(song.tracks[c.track].channel & 0x0F);
        for (const auto& n : r.notes) {
            if (n.start_tick < 0 || n.start_tick >= b->length_ticks) continue;
            NoteEvent out = n;
            out.start_tick += c.start_tick;
            out.channel = out_ch;
            seq_ref_notes.push_back(out);
        }
    }
    CHECK(seq4.notes.size() == seq_ref_notes.size());
    for (size_t i = 0; i < seq4.notes.size(); ++i) {
        CHECK(seq4.notes[i].start_tick == seq_ref_notes[i].start_tick);
        CHECK(seq4.notes[i].duration_tick == seq_ref_notes[i].duration_tick);
        CHECK(seq4.notes[i].channel == seq_ref_notes[i].channel);
        CHECK(seq4.notes[i].pitch == seq_ref_notes[i].pitch);
        CHECK(seq4.notes[i].velocity == seq_ref_notes[i].velocity);
    }

    // 7. Stage 3 AsyncSongCompiler: burst submit coalescing + latest-generation delivery + cancelPending
    {
        std::mutex res_mtx;
        uint64_t last_gen = 0;
        size_t last_note_count = 0;
        int deliveries = 0;
        AsyncSongCompiler compiler([&](uint64_t gen, SequenceData&& seq, const Song::CompileStats&) {
            std::lock_guard<std::mutex> lock(res_mtx);
            CHECK(gen >= last_gen);
            last_gen = gen;
            last_note_count = seq.notes.size();
            ++deliveries;
        });
        compiler.start();

        uint64_t expected_gen = 0;
        for (int k = 0; k < 25; ++k) {
            Song snap = song;
            snap.bpm = 100.0 + k;
            expected_gen = compiler.submitSong(std::move(snap), true);
        }
        compiler.waitIdle();

        CHECK(compiler.jobsSubmitted() == 25);
        CHECK(compiler.jobsCompiled() >= 1);
        CHECK(compiler.jobsCompiled() <= compiler.jobsSubmitted());
        {
            std::lock_guard<std::mutex> lock(res_mtx);
            CHECK(deliveries >= 1);
            CHECK(last_gen == expected_gen);
            CHECK(last_note_count == seq4.notes.size());
        }

        const int before_cancel = deliveries;
        compiler.applyWithOrderGuard([&] {
            // Simulates synchronous Play/Load override
        });
        compiler.waitIdle();
        {
            std::lock_guard<std::mutex> lock(res_mtx);
            CHECK(deliveries == before_cancel);
        }
        compiler.stop();
    }
}

void testStartupSysexCowAndWorkerPoolBound() {
    using namespace midiseq;
    Song orig;
    orig.appendStartupSysEx({0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7});
    Song copy = orig;
    // P2-8: Copying Song shares immutable startup_sysex buffer without deep copy
    CHECK(orig.startup_sysex != nullptr);
    CHECK(copy.startup_sysex.get() == orig.startup_sysex.get());
    copy.appendStartupSysEx({0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x7F, 0xF7});
    CHECK(copy.startup_sysex.get() != orig.startup_sysex.get());
    CHECK(orig.startupSysEx().size() == 1);
    CHECK(copy.startupSysEx().size() == 2);

    // P0-1: Default compile worker pool is bounded to <= 4 total threads (unless env overridden)
    Song multi;
    for (uint8_t ch = 0; ch < 8; ++ch) {
        const std::string id = "P" + std::to_string(ch);
        auto& blk = multi.createBlock(id, id, ch, kPPQ * 4, 4);
        blk.addNote(0, 480, static_cast<uint8_t>(60 + ch), 96);
        multi.addClip(ch, id, 0, kPPQ * 4);
    }
    (void)multi.compileToSequence(false);
    const auto stats = multi.lastCompileStats();
    CHECK(stats.last_worker_threads >= 1);
    CHECK(stats.last_worker_threads <= 4);
}

}  // namespace

int main() {
    testTrackerProjectionLosslessRoundTrip();
    testTrackerEditingOperations();
    testScaleQuantizer();
    testChordGenerator();
    testChordVariationVoicingsAndVoiceLeading();
    testChordOptimizerProcessor();
    testBlockCacheParallelAndAsyncCompiler();
    testStartupSysexCowAndWorkerPoolBound();
    testChordProgressionPipeline();
    testDrumPatternProcessor();
    testBasslineAndRhythmCompProcessors();
    testBatch2ChordExtensionsAndGrooveHumanizer();
    testBatch3ModulatorAndNoteEcho();
    testFxPresetSerializationAndStarters();
    testDummyCcFxMatrixStage1();
    testDummyCcFxMatrixStage2();
    testGlobalVolumeAndTempoCompilation();
    testArpeggiator();
    testProcessorChainNonDestructiveAndBake();
    testProcessorChainSlotOpsAndSummaries();
    testBatch2And3ProcessorRegressions();
    testSongMatrixCompilation();
    testSongClipsAndBlockPoolOps();
    testLiveMidiInArpeggiatorInEngine();
    testEngineDefaultMidiThru();
    testEngineLoopRangeAndRecordedMidiIn();
    testDemoSongAndAlsaDisconnect();

    if (g_failures == 0) {
        std::cout << "All Phase 2 tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " test assertion(s) failed.\n";
    return 1;
}
