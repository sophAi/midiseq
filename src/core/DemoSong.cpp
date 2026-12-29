#include "midiseq/DemoSong.hpp"

#include "midiseq/MidiProcessor.hpp"
#include "midiseq/Types.hpp"

#include <memory>
#include <vector>

namespace midiseq {

Song buildDefaultDemoSong(double bpm) {
    Song song;
    song.bpm = bpm;
    song.root_key = 0;  // C
    song.scale = ScaleType::Major;

    // Configure 16-channel sequencer track metadata (voices/mix owned by syxg100-standalone)
    song.tracks[0] = {0, "Piano Chords (Alg)", false, false, false, 0};
    song.tracks[1] = {1, "Finger Bass", false, false, false, 0};
    song.tracks[2] = {2, "Arp Lead (Alg)", false, false, false, 0};
    song.tracks[9] = {9, "GM Drums", false, false, false, 0};

    constexpr Tick kBarTicks = 4 * kPPQ;        // 3840
    constexpr Tick k4BarTicks = 4 * kBarTicks;  // 15360

    // Root trigger block (4 root notes: C - A - F - G)
    auto& prog_roots = song.createBlock("CHG", "Chord Trigger (Diatonic7th)", 0, k4BarTicks, 1);
    prog_roots.addNote(0 * kBarTicks, kBarTicks - 40, 60, 82);  // C4 -> Cmaj7
    prog_roots.addNote(1 * kBarTicks, kBarTicks - 40, 57, 80);  // A3 -> Am7
    prog_roots.addNote(2 * kBarTicks, kBarTicks - 40, 53, 84);  // F3 -> Fmaj7
    prog_roots.addNote(3 * kBarTicks, kBarTicks - 40, 55, 86);  // G3 -> G7
    ChordParams cp;
    cp.quality = ChordQuality::Diatonic7th;
    cp.follow_song_scale = true;
    cp.strum_ticks = 30;
    prog_roots.processors().add(std::make_unique<ChordGeneratorProcessor>(cp));

    // Variation B chords: cloned unique with Drop-2 voicing & 1st inversion
    if (auto* chg2 = song.cloneBlockUnique("CHG", "CHG2")) {
        chg2->name = "Chord Trigger (Drop-2 Inv1)";
        chg2->processors().clear();
        ChordParams cp2;
        cp2.quality = ChordQuality::Diatonic7th;
        cp2.follow_song_scale = true;
        cp2.inversion = 1;
        cp2.drop2 = true;
        cp2.strum_ticks = 20;
        chg2->processors().add(std::make_unique<ChordGeneratorProcessor>(cp2));
    }

    // Ch3 Arpeggiator: ChordGen -> Arp(UpDown, 1/16, 2 oct)
    if (auto* arp_block = song.cloneBlockUnique("CHG", "ARP")) {
        arp_block->name = "Arp (Diatonic7th -> UpDown 1/16)";
        arp_block->default_channel = 2;
        for (auto& n : arp_block->notesMutable()) {
            n.channel = 2;
        }
        arp_block->processors().clear();
        ChordParams arp_cp;
        arp_cp.quality = ChordQuality::Diatonic7th;
        arp_cp.follow_song_scale = true;
        arp_cp.strum_ticks = 0;
        ArpParams ap;
        ap.mode = ArpMode::UpDown;
        ap.step_ticks = kPPQ / 4;  // 16th note
        ap.octaves = 2;
        ap.gate = 0.7;
        ap.step_mask = 0xFFFF;
        arp_block->processors().add(std::make_unique<ChordGeneratorProcessor>(arp_cp));
        arp_block->processors().add(std::make_unique<ArpeggiatorProcessor>(ap));
    }

    // Variation B Arp: cloned unique with DownUp + syncopated step mask 0xEBEB
    if (auto* arp2 = song.cloneBlockUnique("ARP", "ARP2")) {
        arp2->name = "Arp (DownUp Syncopated)";
        arp2->processors().clear();
        ChordParams arp_cp;
        arp_cp.quality = ChordQuality::Diatonic7th;
        arp_cp.follow_song_scale = true;
        arp_cp.strum_ticks = 0;
        ArpParams ap2;
        ap2.mode = ArpMode::DownUp;
        ap2.step_ticks = kPPQ / 4;
        ap2.octaves = 2;
        ap2.gate = 0.6;
        ap2.step_mask = 0xEBEB;
        arp2->processors().add(std::make_unique<ChordGeneratorProcessor>(arp_cp));
        arp2->processors().add(std::make_unique<ArpeggiatorProcessor>(ap2));
    }

    // Bass block (4 bars)
    auto& bass = song.createBlock("BS1", "Finger Bassline", 1, k4BarTicks, 2);
    const std::vector<uint8_t> bass_roots = {36, 33, 29, 31};
    for (int bar = 0; bar < 4; ++bar) {
        const Tick b = bar * kBarTicks;
        const uint8_t r = bass_roots[static_cast<size_t>(bar)];
        bass.addNote(b, kPPQ - 40, r, 104);
        bass.addNote(b + kPPQ, kPPQ / 2 - 20, r, 86);
        bass.addNote(b + kPPQ * 3 / 2, kPPQ / 2 - 20, static_cast<uint8_t>(r + 7), 92);
        bass.addNote(b + kPPQ * 2, kPPQ - 40, r, 100);
        bass.addNote(b + kPPQ * 3, kPPQ / 2 - 20, static_cast<uint8_t>(r + 12), 88);
        bass.addNote(b + kPPQ * 7 / 2, kPPQ / 2 - 20, static_cast<uint8_t>(r + 7), 90);
    }

    // 1-bar drum block (automatically tiled 4x across 4-bar steps)
    auto& drums = song.createBlock("DR1", "Basic Rock Groove", 9, kBarTicks, 4);
    for (int beat = 0; beat < 4; ++beat) {
        const Tick bt = beat * kPPQ;
        if (beat == 0 || beat == 2) {
            drums.addNote(bt, 120, 36, 112);  // Kick
        }
        if (beat == 1 || beat == 3) {
            drums.addNote(bt, 120, 38, 100);  // Snare
        }
        drums.addNote(bt, 100, 42, 76);
        if (beat == 3) {
            drums.addNote(bt + kPPQ / 2, 220, 46, 84);  // Open Hat
        } else {
            drums.addNote(bt + kPPQ / 2, 100, 42, 62);  // Closed Hat
        }
    }

    // Variation B drum groove with extra snare turnaround fill
    if (auto* dr2 = song.cloneBlockUnique("DR1", "DR2")) {
        dr2->name = "Rock Groove + Fill";
        dr2->addNote(kPPQ * 3 + kPPQ / 2, 100, 38, 90);
        dr2->addNote(kPPQ * 3 + (kPPQ * 3) / 4, 100, 38, 110);
        dr2->addNote(kPPQ * 3 + (kPPQ * 3) / 4, 100, 45, 96);  // Low Tom
    }

    // Step 0: Intro (4 bars)
    const size_t s0 = song.addStep(k4BarTicks, "Intro");
    song.setCell(s0, 0, "CHG");
    song.setCell(s0, 1, "BS1");
    song.setCell(s0, 9, "DR1");

    // Step 1: Main A (4 bars, CHG is a linked alias to Intro)
    const size_t s1 = song.addStep(k4BarTicks, "Main A");
    song.setCell(s1, 0, "CHG");
    song.setCell(s1, 1, "BS1");
    song.setCell(s1, 2, "ARP");
    song.setCell(s1, 9, "DR1");

    // Step 2: Var B (4 bars, unique variations)
    const size_t s2 = song.addStep(k4BarTicks, "Var B");
    song.setCell(s2, 0, "CHG2");
    song.setCell(s2, 1, "BS1");
    song.setCell(s2, 2, "ARP2");
    song.setCell(s2, 9, "DR2");

    song.syncClipsFromSteps();
    song.loop_start_tick = 0;
    song.loop_end_tick = k4BarTicks;
    return song;
}

}  // namespace midiseq
