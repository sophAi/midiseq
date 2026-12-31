#include "midiseq/AlsaMidiBackend.hpp"
#include "midiseq/DemoSong.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/ProjectSerializer.hpp"
#include "midiseq/SmfIo.hpp"
#include "midiseq/SysEx.hpp"

#include <cmath>
#include <iostream>
#include <string>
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

void testNoUnsolicitedToneOverwrite() {
    using namespace midiseq;
    const Song demo = buildDefaultDemoSong(120.0);
    const SequenceData seq = demo.compileToSequence(false);
    CHECK(!seq.notes.empty());
    for (const auto& ev : seq.extra_events) {
        CHECK(ev.msg.type != MidiEventType::ProgramChange);
        if (ev.msg.type == MidiEventType::ControlChange) {
            CHECK(ev.msg.data1 != 7);
            CHECK(ev.msg.data1 != 10);
        }
    }
}

void testControllerLaneModelHelpers() {
    using namespace midiseq;
    MidiBlock blk("CTRL", "CtrlTest", 0, kPPQ * 4, 4);

    // CC upsert, sort, thin, erase, clear
    blk.setCCEvent(480, 74, 80);
    blk.setCCEvent(0, 74, 40);
    blk.setCCEvent(240, 74, 40);  // duplicate value to thin
    blk.setCCEvent(480, 74, 96);  // upsert replaces 80 -> 96
    blk.setCCEvent(120, 1, 64);   // other CC must be preserved
    CHECK(blk.hasCC(74));
    CHECK(blk.hasCC(1));
    CHECK(!blk.hasCC(91));
    CHECK(blk.ccEvents().size() == 4);
    CHECK(blk.ccEvents()[0].tick == 0 && blk.ccEvents()[0].cc_number == 74);
    CHECK(blk.ccEvents()[3].tick == 480 && blk.ccEvents()[3].value == 96);

    blk.thinCC(74);
    CHECK(blk.ccEvents().size() == 3);  // (0,74,40), (120,1,64), (480,74,96)
    blk.eraseCCRange(74, 100, 500);
    CHECK(blk.ccEvents().size() == 2);  // (0,74,40), (120,1,64)
    blk.clearCC(74);
    CHECK(!blk.hasCC(74));
    CHECK(blk.hasCC(1));

    // Pitch Bend upsert, clamp, sort, thin, erase, clear
    blk.setPitchBendEvent(480, 10000);   // clamps to 8191
    blk.setPitchBendEvent(0, -10000);    // clamps to -8192
    blk.setPitchBendEvent(240, -8192);   // duplicate value to thin
    blk.setPitchBendEvent(480, 4096);    // upsert
    CHECK(blk.hasPitchBend());
    CHECK(blk.pitchBendEvents().size() == 3);
    CHECK(blk.pitchBendEvents()[0].tick == 0 && blk.pitchBendEvents()[0].value == -8192);
    CHECK(blk.pitchBendEvents()[2].tick == 480 && blk.pitchBendEvents()[2].value == 4096);

    blk.thinPitchBend();
    CHECK(blk.pitchBendEvents().size() == 2);
    blk.erasePitchBendRange(200, 600);
    CHECK(blk.pitchBendEvents().size() == 1);
    blk.clearPitchBend();
    CHECK(!blk.hasPitchBend());

    // min_delta thinning keeps exact endpoints while dropping small interior deltas
    {
        MidiBlock tb("THIN", "ThinDelta", 0, kPPQ * 4, 4);
        tb.setCCEvent(0, 74, 0);
        tb.setCCEvent(240, 74, 1);
        tb.setCCEvent(480, 74, 2);
        tb.setCCEvent(720, 74, 3);
        tb.setCCEvent(960, 74, 4);
        tb.setCCEvent(1200, 74, 5);
        tb.thinCC(74, 2);
        CHECK(tb.ccEvents().size() == 4);  // 0, 2, 4, 5 (endpoint preserved)
        CHECK(tb.ccEvents().front().value == 0);
        CHECK(tb.ccEvents().back().value == 5);

        tb.setPitchBendEvent(0, 0);
        tb.setPitchBendEvent(240, 10);
        tb.setPitchBendEvent(480, 20);
        tb.setPitchBendEvent(720, 35);
        tb.setPitchBendEvent(960, 45);
        tb.thinPitchBend(32);
        CHECK(tb.pitchBendEvents().size() == 3);  // 0, 35, 45 (endpoint preserved)
        CHECK(tb.pitchBendEvents().front().value == 0);
        CHECK(tb.pitchBendEvents().back().value == 45);
    }
}

void testProjectJsonRoundTrip() {
    using namespace midiseq;
    Song orig = buildDefaultDemoSong(132.5);
    orig.root_key = 2;  // D
    orig.scale = ScaleType::Dorian;
    orig.tracks[0].transpose = 3;
    orig.tracks[1].mute = true;
    orig.auto_send_startup_sysex = true;
    orig.sysex_pacing_ms = 4;
    orig.appendStartupSysEx(buildSysExReset(SysExResetType::XG));
    orig.appendStartupSysEx({0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x01, 0x01, 0xF7});

    if (auto* bs1 = orig.findBlock("BS1")) {
        bs1->setCCEvent(0, 74, 32);
        bs1->setCCEvent(480, 74, 110);
        bs1->setCCEvent(240, 1, 64);
        bs1->setPitchBendEvent(0, -4096);
        bs1->setPitchBendEvent(240, 0);
        bs1->setPitchBendEvent(480, 8191);
    }

    const std::string json = ProjectSerializer::toJsonString(orig);
    CHECK(!json.empty());

    Song loaded;
    std::string err;
    CHECK(ProjectSerializer::fromJsonString(json, loaded, &err));
    if (!err.empty()) {
        std::cerr << "JSON error: " << err << "\n";
    }

    CHECK(loaded.bpm == orig.bpm);
    CHECK(loaded.root_key == 2);
    CHECK(loaded.scale == ScaleType::Dorian);
    CHECK(loaded.tracks[0].transpose == 3);
    CHECK(loaded.tracks[1].mute == true);
    CHECK(loaded.steps.size() == orig.steps.size());
    CHECK(loaded.blocks.size() == orig.blocks.size());
    CHECK(loaded.auto_send_startup_sysex == true);
    CHECK(loaded.sysex_pacing_ms == 4);
    CHECK(loaded.startupSysEx().size() == 2);
    CHECK(loaded.startupSysEx()[0] == orig.startupSysEx()[0]);
    CHECK(loaded.startupSysEx()[1] == orig.startupSysEx()[1]);

    // Verify UTF-8 \uXXXX decoding preserves non-ASCII track names
    const std::string utf8_json =
        R"({"bpm":120,"tracks":[{"channel":0,"name":"\u92FC\u7434 Track"}]})";
    Song utf8_song;
    CHECK(ProjectSerializer::fromJsonString(utf8_json, utf8_song, &err));
    CHECK(utf8_song.tracks[0].name == "\xE9\x8B\xBC\xE7\x90\xB4 Track");

    const auto* arp = loaded.findBlock("ARP2");
    CHECK(arp != nullptr);
    if (arp) {
        CHECK(arp->processors().size() == 2);
        const auto* ap = dynamic_cast<const ArpeggiatorProcessor*>(arp->processors().stage(1));
        CHECK(ap != nullptr);
        if (ap) {
            CHECK(ap->params().mode == ArpMode::DownUp);
            CHECK(ap->params().step_mask == 0xEBEB);
            CHECK(ap->params().octaves == 2);
        }
    }

    const auto* bs1_loaded = loaded.findBlock("BS1");
    CHECK(bs1_loaded != nullptr);
    if (bs1_loaded) {
        CHECK(bs1_loaded->ccEvents().size() == 3);
        CHECK(bs1_loaded->ccEvents()[0].tick == 0 && bs1_loaded->ccEvents()[0].cc_number == 74 &&
              bs1_loaded->ccEvents()[0].value == 32);
        CHECK(bs1_loaded->ccEvents()[1].tick == 240 && bs1_loaded->ccEvents()[1].cc_number == 1 &&
              bs1_loaded->ccEvents()[1].value == 64);
        CHECK(bs1_loaded->ccEvents()[2].tick == 480 && bs1_loaded->ccEvents()[2].cc_number == 74 &&
              bs1_loaded->ccEvents()[2].value == 110);
        CHECK(bs1_loaded->pitchBendEvents().size() == 3);
        CHECK(bs1_loaded->pitchBendEvents()[0].tick == 0 && bs1_loaded->pitchBendEvents()[0].value == -4096);
        CHECK(bs1_loaded->pitchBendEvents()[1].tick == 240 && bs1_loaded->pitchBendEvents()[1].value == 0);
        CHECK(bs1_loaded->pitchBendEvents()[2].tick == 480 && bs1_loaded->pitchBendEvents()[2].value == 8191);
    }

    CHECK(loaded.compileToSequence(false).notes.size() == orig.compileToSequence(false).notes.size());

    const std::string tmp_path = "/tmp/midiseq_test_project.msq.json";
    CHECK(ProjectSerializer::saveToFile(tmp_path, orig, &err));
    Song from_file;
    CHECK(ProjectSerializer::loadFromFile(tmp_path, from_file, &err));
    CHECK(from_file.blocks.size() == orig.blocks.size());
    CHECK(from_file.startupSysEx().size() == 2);
}

void testSmfExportAndImportRoundTrip() {
    using namespace midiseq;
    Song orig = buildDefaultDemoSong(128.0);
    if (auto* bs1 = orig.findBlock("BS1")) {
        bs1->setCCEvent(0, 74, 24);
        bs1->setCCEvent(480, 74, 120);
        bs1->setPitchBendEvent(0, -4096);
        bs1->setPitchBendEvent(240, 0);
        bs1->setPitchBendEvent(480, 8191);
    }
    const auto expected_seq = orig.compileToSequence(false);
    size_t expected_pb = 0;
    size_t expected_cc74 = 0;
    for (const auto& ev : expected_seq.extra_events) {
        if (ev.msg.type == MidiEventType::PitchBend) ++expected_pb;
        if (ev.msg.type == MidiEventType::ControlChange && ev.msg.data1 == 74) ++expected_cc74;
    }
    CHECK(expected_pb > 0);
    CHECK(expected_cc74 > 0);
    const auto bytes = SmfIo::exportSongToBytes(orig);

    CHECK(bytes.size() > 64);
    CHECK(bytes[0] == 'M' && bytes[1] == 'T' && bytes[2] == 'h' && bytes[3] == 'd');

    Song imp_single;
    SmfImportOptions opts_single;
    opts_single.bars_per_step = 0;
    std::string err;
    CHECK(SmfIo::importBytesToSong(bytes, imp_single, opts_single, &err));
    CHECK(imp_single.steps.size() == 1);
    CHECK(std::abs(imp_single.bpm - 128.0) < 0.5);
    const auto imp_seq = imp_single.compileToSequence(false);
    CHECK(imp_seq.notes.size() == expected_seq.notes.size());

    size_t imp_pb = 0;
    size_t imp_cc74 = 0;
    bool saw_neg = false;
    bool saw_zero = false;
    bool saw_max = false;
    for (const auto& ev : imp_seq.extra_events) {
        if (ev.msg.type == MidiEventType::PitchBend) {
            ++imp_pb;
            if (ev.msg.pitch_bend == -4096) saw_neg = true;
            if (ev.msg.pitch_bend == 0) saw_zero = true;
            if (ev.msg.pitch_bend == 8191) saw_max = true;
        }
        if (ev.msg.type == MidiEventType::ControlChange && ev.msg.data1 == 74) {
            ++imp_cc74;
        }
    }
    CHECK(imp_pb == expected_pb);
    CHECK(imp_cc74 == expected_cc74);
    CHECK(saw_neg && saw_zero && saw_max);

    Song imp_matrix;
    SmfImportOptions opts_matrix;
    opts_matrix.bars_per_step = 4;
    CHECK(SmfIo::importBytesToSong(bytes, imp_matrix, opts_matrix, &err));
    CHECK(imp_matrix.steps.size() == 3);
    CHECK(imp_matrix.compileToSequence(false).notes.size() == expected_seq.notes.size());

    const std::string tmp_mid = "/tmp/midiseq_test_export.mid";
    CHECK(SmfIo::exportSongToFile(tmp_mid, orig, &err));
    Song from_mid;
    CHECK(SmfIo::importFileToSong(tmp_mid, from_mid, opts_matrix, &err));
    CHECK(from_mid.steps.size() == 3);
}

void testSyxBatchAndEmbeddedProjectRoundTrip() {
    using namespace midiseq;
    // Construct a simulated HybridSynths SYXG transactional batch including two ~2.35 KB VST2 chunks
    std::vector<std::vector<uint8_t>> batch;
    batch.push_back({0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x01, 0x01, 0xF7});
    for (int c = 0; c < 2; ++c) {
        std::vector<uint8_t> chunk;
        chunk.reserve(2360);
        chunk.insert(chunk.end(), {0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x20,
                                   0x00, static_cast<uint8_t>(c)});
        for (int i = 0; i < 2340; ++i) {
            chunk.push_back(static_cast<uint8_t>(i & 0x7F));
        }
        chunk.push_back(0xF7);
        batch.push_back(std::move(chunk));
    }
    batch.push_back({0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x7F, 0xF7});

    const std::string syx_path = "/tmp/midiseq_test_syxg.syx";
    std::string err;
    CHECK(saveSyxFile(syx_path, batch, &err));
    std::vector<std::vector<uint8_t>> loaded;
    CHECK(loadSyxFile(syx_path, loaded, &err));
    CHECK(loaded == batch);

    AlsaMidiBackend backend;
    if (backend.open("midiseq_syx_test", &err)) {
        size_t last_sent = 0;
        size_t last_total = 0;
        CHECK(backend.sendSysExBatch(
            loaded, 2,
            [&](size_t s, size_t t) {
                last_sent = s;
                last_total = t;
            },
            &err));
        CHECK(last_sent == batch.size());
        CHECK(last_total == batch.size());
        backend.close();
    }
}

void testProjectJsonClipsRoundTrip() {
    using namespace midiseq;
    Song orig = buildDefaultDemoSong(124.0);
    orig.loop_range_enabled = true;
    orig.loop_start_tick = kPPQ * 4;
    orig.loop_end_tick = kPPQ * 16;
    const uint64_t free_clip_id = orig.addClip(9, "DR1", kPPQ * 3, kPPQ * 5);
    CHECK(free_clip_id != 0);
    // Add a Sub-Lane clip on Ch 1 lane 1 and mute it to verify JSON round-trip
    const uint8_t sub_lane = orig.addSubLane(0);
    CHECK(sub_lane == 1);
    orig.setLaneMuted(0, 1, true);
    const uint64_t sub_clip_id = orig.addClip(0, "BS1", 0, kPPQ * 4, 1);
    CHECK(sub_clip_id != 0);

    // Attach ChordVariationProcessor with non-default params to verify full 12-field JSON round-trip.
    {
        auto& cv_blk = orig.createBlock("CV_TEST", "Chord Var Block", 2, kPPQ * 4, 4);
        cv_blk.addNote(0, 960, 60, 90);
        cv_blk.addNote(0, 960, 64, 90);
        cv_blk.addNote(0, 960, 67, 90);
        cv_blk.addNote(0, 960, 71, 90);
        ChordVariationParams cvp;
        cvp.style = VoicingStyle::GuitarFretboard;
        cvp.voice_leading = VoiceLeadingMode::SmoothKeepBass;
        cvp.variation_mode = VariationMode::SeededRandom;
        cvp.inversion_offset = -2;
        cvp.min_pitch = 45;
        cvp.max_pitch = 76;
        cvp.guitar_min_fret = 2;
        cvp.guitar_max_fret = 7;
        cvp.cluster_window_ticks = 20;
        cvp.strum_ticks = 15;
        cvp.strum_down = true;
        cvp.random_seed = 987654;
        auto cv_proc = std::make_unique<ChordVariationProcessor>(cvp);
        cv_proc->setEnabled(false);
        cv_blk.processors().add(std::move(cv_proc));

        // Attach ChordProgressionProcessor with non-default params to verify 14-field JSON round-trip.
        auto& cp_blk = orig.createBlock("CP_TEST", "Chord Prog Block", 3, kPPQ * 16, 4);
        ChordProgressionParams cpp;
        cpp.source = ProgressionSource::Custom;
        cpp.trigger_mode = ProgressionTriggerMode::StepOnInput;
        cpp.preset = ProgressionPreset::RoyalRoad;
        cpp.root_key = 5;
        cpp.scale = ScaleType::Dorian;
        cpp.follow_song_scale = false;
        cpp.chord_ticks = kPPQ * 2;
        cpp.gate = 0.75;
        cpp.base_octave = 4;
        cpp.velocity = 108;
        cpp.markov_length = 8;
        cpp.markov_tension = 65;
        cpp.random_seed = 246810;
        cpp.custom_degrees = "1 b7 4 -";
        auto cp_proc = std::make_unique<ChordProgressionProcessor>(cpp);
        cp_proc->setEnabled(false);
        cp_blk.processors().add(std::move(cp_proc));
    }

    const std::string json = ProjectSerializer::toJsonString(orig);
    CHECK(!json.empty());

    Song loaded;
    std::string err;
    CHECK(ProjectSerializer::fromJsonString(json, loaded, &err));
    CHECK(loaded.hasClips());
    CHECK(loaded.loop_range_enabled == true);
    CHECK(loaded.loop_start_tick == kPPQ * 4);
    CHECK(loaded.loop_end_tick == kPPQ * 16);
    CHECK(loaded.clips.size() == orig.clips.size());
    CHECK(loaded.tracks[0].lane_count == 2);
    CHECK(loaded.isLaneMuted(0, 1) == true);
    const auto* sc = loaded.findClip(sub_clip_id);
    CHECK(sc != nullptr && sc->track == 0 && sc->lane == 1);
    const auto* c = loaded.findClip(free_clip_id);
    CHECK(c != nullptr);
    if (c) {
        CHECK(c->track == 9);
        CHECK(c->block_id == "DR1");
        CHECK(c->start_tick == kPPQ * 3);
        CHECK(c->length_ticks == kPPQ * 5);
    }
    CHECK(loaded.compileToSequence(false).notes.size() == orig.compileToSequence(false).notes.size());

    // Verify ChordVariationProcessor 12-field round-trip
    const auto* loaded_cv_blk = loaded.findBlock("CV_TEST");
    CHECK(loaded_cv_blk != nullptr && loaded_cv_blk->processors().size() == 1);
    if (loaded_cv_blk && loaded_cv_blk->processors().size() == 1) {
        const auto* cv = dynamic_cast<const ChordVariationProcessor*>(loaded_cv_blk->processors().stage(0));
        CHECK(cv != nullptr);
        if (cv) {
            CHECK(!cv->isEnabled());
            CHECK(cv->params().style == VoicingStyle::GuitarFretboard);
            CHECK(cv->params().voice_leading == VoiceLeadingMode::SmoothKeepBass);
            CHECK(cv->params().variation_mode == VariationMode::SeededRandom);
            CHECK(cv->params().inversion_offset == -2);
            CHECK(cv->params().min_pitch == 45);
            CHECK(cv->params().max_pitch == 76);
            CHECK(cv->params().guitar_min_fret == 2);
            CHECK(cv->params().guitar_max_fret == 7);
            CHECK(cv->params().cluster_window_ticks == 20);
            CHECK(cv->params().strum_ticks == 15);
            CHECK(cv->params().strum_down == true);
            CHECK(cv->params().random_seed == 987654u);
        }
    }

    // Verify ChordProgressionProcessor 14-field round-trip
    const auto* loaded_cp_blk = loaded.findBlock("CP_TEST");
    CHECK(loaded_cp_blk != nullptr && loaded_cp_blk->processors().size() == 1);
    if (loaded_cp_blk && loaded_cp_blk->processors().size() == 1) {
        const auto* cp = dynamic_cast<const ChordProgressionProcessor*>(loaded_cp_blk->processors().stage(0));
        CHECK(cp != nullptr);
        if (cp) {
            CHECK(!cp->isEnabled());
            CHECK(cp->params().source == ProgressionSource::Custom);
            CHECK(cp->params().trigger_mode == ProgressionTriggerMode::StepOnInput);
            CHECK(cp->params().preset == ProgressionPreset::RoyalRoad);
            CHECK(cp->params().root_key == 5);
            CHECK(cp->params().scale == ScaleType::Dorian);
            CHECK(cp->params().follow_song_scale == false);
            CHECK(cp->params().chord_ticks == kPPQ * 2);
            CHECK(std::abs(cp->params().gate - 0.75) < 1e-6);
            CHECK(cp->params().base_octave == 4);
            CHECK(cp->params().velocity == 108);
            CHECK(cp->params().markov_length == 8);
            CHECK(cp->params().markov_tension == 65);
            CHECK(cp->params().random_seed == 246810u);
            CHECK(cp->params().custom_degrees == "1 b7 4 -");
        }
    }

    // Legacy JSON without "clips" must auto-migrate from "steps".
    const std::string legacy_json =
        R"({"bpm":120,"blocks":[{"id":"L1","name":"Legacy","default_channel":0,"length_ticks":3840,"lpb":4,"notes":[{"id":1,"start_tick":0,"duration_tick":480,"channel":0,"pitch":60,"velocity":100,"off_velocity":0}]}],"steps":[{"label":"Intro","length_ticks":3840,"block_ids":["L1"]}]})";
    Song legacy_song;
    CHECK(ProjectSerializer::fromJsonString(legacy_json, legacy_song, &err));
    CHECK(legacy_song.hasClips());
    CHECK(legacy_song.clips.size() == 1);
    CHECK(legacy_song.clips[0].block_id == "L1");
}

void testSysExBuilders() {
    using namespace midiseq;
    const auto gm = buildSysExReset(SysExResetType::GM);
    const auto gs = buildSysExReset(SysExResetType::GS);
    const auto xg = buildSysExReset(SysExResetType::XG);
    CHECK(gm.size() == 6 && gm.front() == 0xF0 && gm.back() == 0xF7);
    CHECK(gs.size() == 11 && gs.front() == 0xF0 && gs.back() == 0xF7);
    CHECK(xg.size() == 9 && xg.front() == 0xF0 && xg.back() == 0xF7);

    std::vector<uint8_t> parsed;
    std::string err;
    CHECK(parseSysExHex("F0 7E 7F, 09 0x01 F7", parsed, &err));
    CHECK(parsed == gm);
    CHECK(!parseSysExHex("7E 7F 09 01", parsed, &err));
    CHECK(formatSysExHex(gm) == "F0 7E 7F 09 01 F7");
}

}  // namespace

void testBlockOrderAndMelodyFlagRoundTrip() {
    using namespace midiseq;
    Song src;
    auto& a = src.createBlock("BLK_A", "Alpha", 0, kPPQ * 4, 4);
    a.is_melody = false;
    auto& b = src.createBlock("BLK_B", "Beta Mel", 1, kPPQ * 4, 4);
    b.is_melody = true;
    auto& c = src.createBlock("BLK_C", "Gamma", 2, kPPQ * 4, 4);
    c.is_melody = false;

    CHECK(src.displayIdForBlock("BLK_A") == 1);
    CHECK(src.displayIdForBlock("BLK_B") == 2);
    CHECK(src.displayIdForBlock("BLK_C") == 3);
    CHECK(src.moveBlockOrder("BLK_C", -2));
    CHECK(src.displayIdForBlock("BLK_C") == 1);
    CHECK(src.displayIdForBlock("BLK_A") == 2);
    CHECK(src.displayIdForBlock("BLK_B") == 3);
    CHECK(src.blockIdForDisplayId(1) == "BLK_C");
    CHECK(src.blockIdForDisplayId(3) == "BLK_B");

    const std::string json = ProjectSerializer::toJsonString(src);
    Song dst;
    std::string err;
    CHECK(ProjectSerializer::fromJsonString(json, dst, &err));
    CHECK(dst.displayIdForBlock("BLK_C") == 1);
    CHECK(dst.displayIdForBlock("BLK_A") == 2);
    CHECK(dst.displayIdForBlock("BLK_B") == 3);
    CHECK(dst.findBlock("BLK_B") != nullptr && dst.findBlock("BLK_B")->is_melody);
    CHECK(dst.findBlock("BLK_A") != nullptr && !dst.findBlock("BLK_A")->is_melody);
}

void testBankProgramOrderAndRoundTrip() {
    using namespace midiseq;
    Song src;
    src.bpm = 120.0;
    auto& blk = src.createBlock("BPC1", "BankPC Test", 0, 4 * kPPQ, 4);
    blk.setBankProgramEvent(0, 64, 2, 19);    // MSB=64, LSB=2, PC=19
    blk.setBankProgramEvent(kPPQ, -1, 5, 48); // MSB omitted, LSB=5, PC=48
    blk.setBankProgramEvent(2 * kPPQ, -1, -1, 0);
    blk.setCCEvent(0, 74, 90);
    blk.addNote(0, kPPQ, 60, 100);
    src.addClip(0, "BPC1", 0, 4 * kPPQ);

    // 1. Compiled sequence obeys strict CC0 -> CC32 -> PC -> CC74 -> NoteOn at tick 0
    const auto compiled = CompiledPlaybackBuffer::compile(src.compileToSequence(false));
    std::vector<MidiMessage> t0;
    for (const auto& ev : compiled.events) {
        if (ev.tick == 0) t0.push_back(ev.msg);
    }
    CHECK(t0.size() == 5);
    CHECK(t0[0].type == MidiEventType::ControlChange && t0[0].data1 == 0 && t0[0].data2 == 64);
    CHECK(t0[1].type == MidiEventType::ControlChange && t0[1].data1 == 32 && t0[1].data2 == 2);
    CHECK(t0[2].type == MidiEventType::ProgramChange && t0[2].data1 == 19);
    CHECK(t0[3].type == MidiEventType::ControlChange && t0[3].data1 == 74 && t0[3].data2 == 90);
    CHECK(t0[4].type == MidiEventType::NoteOn && t0[4].data1 == 60);

    // 2. JSON round-trip preserves bank_msb=-1 / bank_lsb=-1 / program=0..127
    const std::string json = ProjectSerializer::toJsonString(src);
    Song from_json;
    std::string err;
    CHECK(ProjectSerializer::fromJsonString(json, from_json, &err));
    const auto* jblk = from_json.findBlock("BPC1");
    CHECK(jblk != nullptr && jblk->bankProgramEvents().size() == 3);
    CHECK(jblk->bankProgramEvents()[0].bank_msb == 64 &&
          jblk->bankProgramEvents()[0].bank_lsb == 2 &&
          jblk->bankProgramEvents()[0].program == 19);
    CHECK(jblk->bankProgramEvents()[1].bank_msb == -1 &&
          jblk->bankProgramEvents()[1].bank_lsb == 5 &&
          jblk->bankProgramEvents()[1].program == 48);
    CHECK(jblk->bankProgramEvents()[2].bank_msb == -1 &&
          jblk->bankProgramEvents()[2].bank_lsb == -1 &&
          jblk->bankProgramEvents()[2].program == 0);

    // 3. SMF export/import round-trip merges CC0+CC32+PC back into BankProgramEvent
    const auto smf = SmfIo::exportSongToBytes(src);
    CHECK(!smf.empty());
    Song from_smf;
    SmfImportOptions opts;
    opts.bars_per_step = 0;
    CHECK(SmfIo::importBytesToSong(smf, from_smf, opts, &err));
    const auto sblk_it = from_smf.blocks.begin();
    CHECK(sblk_it != from_smf.blocks.end());
    if (sblk_it != from_smf.blocks.end()) {
        const auto& sblk = sblk_it->second;
        CHECK(sblk.bankProgramEvents().size() == 3);
        CHECK(sblk.bankProgramEvents()[0].tick == 0 &&
              sblk.bankProgramEvents()[0].bank_msb == 64 &&
              sblk.bankProgramEvents()[0].bank_lsb == 2 &&
              sblk.bankProgramEvents()[0].program == 19);
        CHECK(sblk.bankProgramEvents()[1].tick == kPPQ &&
              sblk.bankProgramEvents()[1].bank_msb == -1 &&
              sblk.bankProgramEvents()[1].bank_lsb == 5 &&
              sblk.bankProgramEvents()[1].program == 48);
        CHECK(sblk.bankProgramEvents()[2].tick == 2 * kPPQ &&
              sblk.bankProgramEvents()[2].bank_msb == -1 &&
              sblk.bankProgramEvents()[2].bank_lsb == -1 &&
              sblk.bankProgramEvents()[2].program == 0);
        // Standalone CC74 remains in ccEvents()
        CHECK(sblk.ccEvents().size() == 1 && sblk.ccEvents()[0].cc_number == 74 &&
              sblk.ccEvents()[0].value == 90);
    }
}

void testBatch4HardeningRegressions() {
    using namespace midiseq;
    std::string err;

    // 1. JSON deep nesting (> 64 levels) rejected
    {
        std::string deep(80, '[');
        deep += std::string(80, ']');
        Song dst;
        CHECK(!ProjectSerializer::fromJsonString(deep, dst, &err));
    }

    // 2. JSON NaN / non-finite number rejected
    {
        Song dst;
        CHECK(!ProjectSerializer::fromJsonString(R"({"bpm":NaN})", dst, &err));
        CHECK(!ProjectSerializer::fromJsonString(R"({"bpm":1e500})", dst, &err));
    }

    // 3. Explicit empty "clips": [] alongside legacy "steps" must NOT resurrect legacy steps
    {
        const std::string json =
            R"({"bpm":120,"blocks":[{"id":"L1","name":"Legacy","default_channel":0,"length_ticks":3840,"lpb":4,"notes":[{"id":1,"start_tick":0,"duration_tick":480,"channel":0,"pitch":60,"velocity":100,"off_velocity":0}]}],"clips":[],"steps":[{"label":"Intro","length_ticks":3840,"block_ids":["L1"]}]})";
        Song dst;
        CHECK(ProjectSerializer::fromJsonString(json, dst, &err));
        CHECK(dst.clips.empty());
    }

    // 4. SMF 32-bit hdr_len wrap-around (0xFFFFFFF8) rejected
    {
        const std::vector<uint8_t> wrap_smf = {
            'M', 'T', 'h', 'd',
            0xFF, 0xFF, 0xFF, 0xF8,  // 8 + hdr_len wraps uint32_t to 0
            0x00, 0x01, 0x00, 0x01, 0x01, 0xE0
        };
        Song dst;
        SmfImportOptions opts;
        opts.bars_per_step = 0;
        CHECK(!SmfIo::importBytesToSong(wrap_smf, dst, opts, &err));
    }

    // 5. SMF huge VLQ delta beyond kMaxImportTicks rejected
    {
        const std::vector<uint8_t> huge_vlq_smf = {
            'M', 'T', 'h', 'd', 0x00, 0x00, 0x00, 0x06,
            0x00, 0x00, 0x00, 0x01, 0x01, 0xE0,  // fmt 0, 1 track, 480 PPQ
            'M', 'T', 'r', 'k', 0x00, 0x00, 0x00, 0x0B,
            0x8F, 0xFF, 0xFF, 0x7F,              // VLQ = 33,554,431 ticks (> 10,000 bars = 19,200,000)
            0x90, 0x3C, 0x64,                    // Note On
            0x00, 0xFF, 0x2F, 0x00               // End of Track
        };
        Song dst;
        SmfImportOptions opts;
        opts.bars_per_step = 0;
        CHECK(!SmfIo::importBytesToSong(huge_vlq_smf, dst, opts, &err));
    }

    // 6. parseSyxBytes rejects nested 0xF0, truncated packet without 0xF7, and >= 0x80 payload
    {
        std::vector<std::vector<uint8_t>> pkts;
        CHECK(!parseSyxBytes({0xF0, 0x7E, 0xF0, 0x7E, 0xF7}, pkts, &err));
        CHECK(!parseSyxBytes({0xF0, 0x7E, 0x7F, 0x09}, pkts, &err));
        CHECK(!parseSyxBytes({0xF0, 0x7E, 0x80, 0xF7}, pkts, &err));
    }

    // 7. parseSysExHex rejects "+1" and >= 0x80 payload byte
    {
        std::vector<uint8_t> pkt;
        CHECK(!parseSysExHex("F0 +1 F7", pkt, &err));
        CHECK(!parseSysExHex("F0 80 F7", pkt, &err));
    }
}

void testDrumPatternJsonRoundTrip() {
    using namespace midiseq;
    Song src;
    auto& blk = src.createBlock("DP_RT", "Drum RT", 9, static_cast<Tick>(kPPQ) * 16, 4);
    DrumPatternParams p;
    p.source = DrumSource::Euclidean;
    p.preset = DrumPreset::BossaNova;
    p.time_feel = DrumTimeFeel::Triplet12;
    p.input_mode = DrumInputMode::Replace;
    p.force_channel_10 = false;
    p.voice_pitches = {35, 40, 37, 44, 46, 53};
    p.voice_muted = {false, true, false, false, true, false};
    p.kick_density = 72;
    p.snare_density = 41;
    p.hat_density = 88;
    p.euclidean = {{{7, 3, 2}, {12, 5, 1}, {32, 9, 4}, {2, 1, 0}, {16, 2, 7}, {11, 4, 3}}};
    p.custom_grid[0][0] = 3;
    p.custom_grid[1][4] = 1;
    p.custom_grid[3][11] = 2;
    p.ghost_amount = 63;
    p.fill_every_bars = 8;
    p.fill_intensity = 77;
    p.crash_after_fill = false;
    p.hihat_choke = false;
    p.swing_pct = 62;
    p.humanize_ticks = 14;
    p.humanize_vel = 11;
    p.base_velocity = 112;
    p.random_seed = 654321u;
    p.crash_pitch = 57;
    p.tom_hi_pitch = 48;
    p.tom_mid_pitch = 45;
    p.tom_low_pitch = 41;

    auto proc = std::make_unique<DrumPatternProcessor>(p);
    proc->setEnabled(false);
    blk.processors().add(std::move(proc));

    const std::string json = ProjectSerializer::toJsonString(src);
    Song dst;
    std::string err;
    CHECK(ProjectSerializer::fromJsonString(json, dst, &err));
    const auto* lblk = dst.findBlock("DP_RT");
    CHECK(lblk != nullptr && lblk->processors().size() == 1);
    if (lblk && lblk->processors().size() == 1) {
        const auto* dp = dynamic_cast<const DrumPatternProcessor*>(lblk->processors().stage(0));
        CHECK(dp != nullptr);
        if (dp) {
            CHECK(!dp->isEnabled());
            const auto& q = dp->params();
            CHECK(q.source == DrumSource::Euclidean);
            CHECK(q.preset == DrumPreset::BossaNova);
            CHECK(q.time_feel == DrumTimeFeel::Triplet12);
            CHECK(q.input_mode == DrumInputMode::Replace);
            CHECK(!q.force_channel_10);
            CHECK(q.voice_pitches == p.voice_pitches);
            CHECK(q.voice_muted == p.voice_muted);
            CHECK(q.kick_density == 72 && q.snare_density == 41 && q.hat_density == 88);
            for (size_t v = 0; v < kNumDrumVoices; ++v) {
                CHECK(q.euclidean[v].steps == p.euclidean[v].steps);
                CHECK(q.euclidean[v].pulses == p.euclidean[v].pulses);
                CHECK(q.euclidean[v].rotation == p.euclidean[v].rotation);
            }
            CHECK(q.custom_grid[0][0] == 3);
            CHECK(q.custom_grid[1][4] == 1);
            CHECK(q.custom_grid[3][11] == 2);
            CHECK(q.ghost_amount == 63);
            CHECK(q.fill_every_bars == 8 && q.fill_intensity == 77);
            CHECK(!q.crash_after_fill && !q.hihat_choke);
            CHECK(q.swing_pct == 62);
            CHECK(q.humanize_ticks == 14 && q.humanize_vel == 11);
            CHECK(q.base_velocity == 112);
            CHECK(q.random_seed == 654321u);
            CHECK(q.crash_pitch == 57 && q.tom_hi_pitch == 48 &&
                  q.tom_mid_pitch == 45 && q.tom_low_pitch == 41);
        }
    }
}

void testGlobalAutomationJsonAndSmfRoundTrip() {
    using namespace midiseq;
    Song src;
    src.bpm = 128.0;
    src.global_volume_mode = GlobalVolumeMode::CC7Volume;
    src.tracks[0].initial_volume = 92;
    src.tracks[0].initial_pan = 40;
    src.tracks[1].initial_volume = -1;
    src.tracks[1].initial_pan = -1;
    src.setTempoEvent(0, 120.0);
    src.setTempoEvent(kPPQ * 4, 145.5);
    src.setTempoEvent(kPPQ * 8, 96.0);
    src.setGlobalVolumeEvent(0, 0);
    src.setGlobalVolumeEvent(kPPQ * 4, 100);
    src.setGlobalVolumeEvent(kPPQ * 8, 35);
    auto& blk = src.createBlock("T1", "Tune", 0, kPPQ * 8, 4);
    blk.addNote(0, 480, 60, 100);
    src.addClip(0, "T1", 0, kPPQ * 8);

    // JSON round-trip
    const std::string json = ProjectSerializer::toJsonString(src);
    Song from_json;
    std::string err;
    CHECK(ProjectSerializer::fromJsonString(json, from_json, &err));
    CHECK(from_json.global_volume_mode == GlobalVolumeMode::CC7Volume);
    CHECK(from_json.tracks[0].initial_volume == 92 && from_json.tracks[0].initial_pan == 40);
    CHECK(from_json.tracks[1].initial_volume == -1 && from_json.tracks[1].initial_pan == -1);
    CHECK(from_json.tempo_events.size() == 3);
    CHECK(std::abs(from_json.tempo_events[1].bpm - 145.5) < 1e-3);
    CHECK(from_json.global_volume_events.size() == 3);
    CHECK(from_json.global_volume_events[2].percent == 35);

    // SMF multi-tempo export/import round-trip
    const auto smf = SmfIo::exportSongToBytes(src);
    CHECK(!smf.empty());
    Song from_smf;
    SmfImportOptions opts;
    opts.bars_per_step = 0;
    CHECK(SmfIo::importBytesToSong(smf, from_smf, opts, &err));
    CHECK(from_smf.tempo_events.size() == 3);
    if (from_smf.tempo_events.size() == 3) {
        CHECK(std::abs(from_smf.tempo_events[0].bpm - 120.0) < 0.2);
        CHECK(from_smf.tempo_events[1].tick == kPPQ * 4 &&
              std::abs(from_smf.tempo_events[1].bpm - 145.5) < 0.2);
        CHECK(from_smf.tempo_events[2].tick == kPPQ * 8 &&
              std::abs(from_smf.tempo_events[2].bpm - 96.0) < 0.2);
    }

    // Vector TempoNode lossless JSON round-trip & SMF export
    Song vec_song;
    vec_song.bpm = 110.0;
    vec_song.upsertTempoNode(TempoNode{0, 110.0, -1.0, 0.55, false});
    vec_song.upsertTempoNode(TempoNode{kPPQ * 4, 150.0, 95.0, 0.0, true});
    vec_song.upsertTempoNode(TempoNode{kPPQ * 8, 128.0, -1.0, 0.0, false});
    auto& vblk = vec_song.createBlock("V1", "Vec", 0, kPPQ * 8, 4);
    vblk.addNote(0, 480, 64, 100);
    vec_song.addClip(0, "V1", 0, kPPQ * 8);

    const std::string vjson = ProjectSerializer::toJsonString(vec_song);
    Song v_from_json;
    CHECK(ProjectSerializer::fromJsonString(vjson, v_from_json, &err));
    CHECK(v_from_json.tempo_nodes.size() == 3);
    if (v_from_json.tempo_nodes.size() == 3) {
        CHECK(std::abs(v_from_json.tempo_nodes[0].curve_tension - 0.55) < 1e-4);
        CHECK(std::abs(v_from_json.tempo_nodes[1].bpm - 150.0) < 1e-3);
        CHECK(std::abs(v_from_json.tempo_nodes[1].out_bpm - 95.0) < 1e-3);
        CHECK(v_from_json.tempo_nodes[1].step_hold);
        CHECK(std::abs(v_from_json.tempo_nodes[2].bpm - 128.0) < 1e-3);
    }
    const auto vsmf = SmfIo::exportSongToBytes(vec_song);
    CHECK(!vsmf.empty());
    Song v_from_smf;
    CHECK(SmfIo::importBytesToSong(vsmf, v_from_smf, opts, &err));
    CHECK(v_from_smf.tempo_events.size() >= 3);
    if (!v_from_smf.tempo_events.empty()) {
        CHECK(std::abs(v_from_smf.tempo_events.front().bpm - 110.0) < 0.2);
        CHECK(std::abs(v_from_smf.tempo_events.back().bpm - 128.0) < 0.2);
    }
}

void testBlockDescriptionAndTagsRoundTrip() {
    using namespace midiseq;
    Song s;
    auto& b1 = s.createBlock("MD1", "Rhodes Comp", 15, kPPQ * 4, 4);
    b1.description = "ii-V-I rootless voicing for verse";
    b1.tags = {"jazz", "comp", "Rhodes"};
    b1.addNote(0, 480, 60, 96);

    auto& b2 = s.createBlock("MD2", "Plain Block", 0, kPPQ * 4, 4);
    b2.addNote(0, 480, 64, 90);

    const std::string json = ProjectSerializer::toJsonString(s);
    CHECK(json.find("\"description\": \"ii-V-I rootless voicing for verse\"") != std::string::npos);
    CHECK(json.find("\"tags\":") != std::string::npos);

    Song loaded;
    std::string err;
    CHECK(ProjectSerializer::fromJsonString(json, loaded, &err));
    const auto* lb1 = loaded.findBlock("MD1");
    CHECK(lb1 != nullptr);
    if (lb1) {
        CHECK(lb1->description == "ii-V-I rootless voicing for verse");
        CHECK(lb1->tags.size() == 3);
        CHECK(lb1->tags[0] == "jazz" && lb1->tags[1] == "comp" && lb1->tags[2] == "Rhodes");
        CHECK(lb1->default_channel == 15);
    }
    const auto* lb2 = loaded.findBlock("MD2");
    CHECK(lb2 != nullptr);
    if (lb2) {
        CHECK(lb2->description.empty());
        CHECK(lb2->tags.empty());
    }

    // Legacy JSON without description/tags still loads cleanly and deduplicates tags if present
    const std::string legacy_with_dups =
        R"({"bpm":120,"blocks":[{"id":"LG1","name":"Legacy","default_channel":2,"length_ticks":3840,"lpb":4,"tags":[" #Jazz ","jazz","FUNK",""],"notes":[]}],"clips":[],"steps":[]})";
    Song l2;
    CHECK(ProjectSerializer::fromJsonString(legacy_with_dups, l2, &err));
    const auto* lg = l2.findBlock("LG1");
    CHECK(lg != nullptr);
    if (lg) {
        CHECK(lg->description.empty());
        CHECK(lg->tags.size() == 2);
        CHECK(lg->tags[0] == "Jazz" && lg->tags[1] == "FUNK");
    }
}

void testTimelineMarkersJsonAndSmfExport() {
    using namespace midiseq;
    Song s;
    auto& blk = s.createBlock("M1", "Main", 0, kPPQ * 4 * 8, 4);
    blk.addNote(0, kPPQ * 4, 60, 100);
    s.addClip(0, "M1", 0, kPPQ * 4 * 8);

    const Tick bar1 = 0;
    const Tick bar3 = kPPQ * 4 * 2;
    const Tick bar5 = kPPQ * 4 * 4;
    const Tick bar7 = kPPQ * 4 * 6;

    const uint64_t id_intro = s.upsertMarker(bar1, "Intro", 0xFFB74D, true);
    s.toggleVerticalLineAtTick(bar3, 0x4DD0E1);  // pure vertical line
    const uint64_t id_chorus = s.upsertMarker(bar5, "Chorus", 0x66BB6A, false);
    CHECK(id_intro != 0 && id_chorus != 0 && id_intro != id_chorus);
    CHECK(s.markers.size() == 3);

    // [Mark1, Mark2) interval semantics (pure vertical line at bar3 does NOT shadow Intro!)
    CHECK(s.findActiveNamedMarkerAtTick(0)->name == "Intro");
    CHECK(s.findActiveNamedMarkerAtTick(kPPQ * 4)->name == "Intro");
    CHECK(s.findActiveNamedMarkerAtTick(bar3)->name == "Intro");
    CHECK(s.findActiveNamedMarkerAtTick(bar5 - 1)->name == "Intro");
    CHECK(s.findActiveNamedMarkerAtTick(bar5)->name == "Chorus");
    CHECK(s.findActiveNamedMarkerAtTick(bar7)->name == "Chorus");

    // sectionBoundsAtTick includes vertical divider lines as section boundaries
    const auto [s0, s1] = s.sectionBoundsAtTick(kPPQ * 4);
    CHECK(s0 == bar1 && s1 == bar3);
    const auto [s2, s3] = s.sectionBoundsAtTick(bar3);
    CHECK(s2 == bar3 && s3 == bar5);

    // Toggle vertical line on named marker flips flag; on pure line removes it
    CHECK(s.toggleVerticalLineAtTick(bar5));
    CHECK(s.findMarkerAtTick(bar5)->show_vertical_line == true);
    CHECK(s.toggleVerticalLineAtTick(bar3));
    CHECK(s.findMarkerAtTick(bar3) == nullptr);
    s.toggleVerticalLineAtTick(bar3, 0x4DD0E1);

    // .msq.json round-trip
    const std::string json = ProjectSerializer::toJsonString(s);
    Song loaded;
    std::string err;
    CHECK(ProjectSerializer::fromJsonString(json, loaded, &err));
    CHECK(loaded.markers.size() == 3);
    CHECK(loaded.findMarkerAtTick(bar1) != nullptr);
    CHECK(loaded.findMarkerAtTick(bar1)->name == "Intro");
    CHECK(loaded.findMarkerAtTick(bar1)->color_rgb == 0xFFB74D);
    CHECK(loaded.findMarkerAtTick(bar3) != nullptr);
    CHECK(loaded.findMarkerAtTick(bar3)->name.empty());
    CHECK(loaded.findMarkerAtTick(bar5) != nullptr);
    CHECK(loaded.findMarkerAtTick(bar5)->name == "Chorus");
    CHECK(loaded.findMarkerAtTick(bar5)->color_rgb == 0x66BB6A);
    CHECK(loaded.findMarkerAtTick(bar5)->show_vertical_line == true);

    // SMF export writes standard Marker Meta Event (0xFF 0x06) for named markers, skips empty pure line
    const auto bytes = SmfIo::exportSongToBytes(loaded);
    auto containsSeq = [&](const std::string& marker_name) {
        std::vector<uint8_t> needle = {0xFF, 0x06, static_cast<uint8_t>(marker_name.size())};
        needle.insert(needle.end(), marker_name.begin(), marker_name.end());
        return std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end()) != bytes.end();
    };
    CHECK(containsSeq("Intro"));
    CHECK(containsSeq("Chorus"));
    const std::vector<uint8_t> empty_marker = {0xFF, 0x06, 0x00};
    CHECK(std::search(bytes.begin(), bytes.end(), empty_marker.begin(), empty_marker.end()) == bytes.end());
}

void testPiMutexAndTrySendSysEx() {
    using namespace midiseq;
    PiMutex mtx;
#if defined(__linux__)
    CHECK(mtx.piEnabled());
#endif
    mtx.lock();
    CHECK(!mtx.try_lock());
    mtx.unlock();
    CHECK(mtx.try_lock());
    mtx.unlock();

    AlsaMidiBackend backend;
    std::string err;
    if (backend.open("midiseq_pi_test", &err)) {
#if defined(__linux__)
        CHECK(backend.seqMutexPriorityInheritanceEnabled());
#endif
        CHECK(backend.trySendSysEx({0x01, 0x02}, true) == SysExSendResult::Error);
        const auto res = backend.trySendSysEx({0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7}, true);
        CHECK(res == SysExSendResult::Sent || res == SysExSendResult::DrainPending);
        backend.close();
    }
}

void testHybridSynthsStateCowAndRoundTrip() {
    using namespace midiseq;
    Song orig;
    orig.bpm = 126.0;
    const std::string hs_json =
        R"({"engines":["syxg100","vst3"],"instances":2,"outputGain":0.875,"parts":[{"name":"鋼琴 Lead"}],"vst3States":["AQIDBA=="]})";
    orig.setHybridSynthsStateJson(hs_json);

    // CoW: copying Song shares immutable string buffer
    Song copy = orig;
    CHECK(orig.hybridsynths_state_json != nullptr);
    CHECK(copy.hybridsynths_state_json.get() == orig.hybridsynths_state_json.get());
    copy.setHybridSynthsStateJson(R"({"instances":1})");
    CHECK(copy.hybridsynths_state_json.get() != orig.hybridsynths_state_json.get());
    CHECK(orig.hybridSynthsStateJson() == hs_json);

    // ProjectSerializer round-trip preserves hybridsynths_state object losslessly
    const std::string project_json = ProjectSerializer::toJsonString(orig);
    CHECK(project_json.find("\"hybridsynths_state\"") != std::string::npos);

    Song loaded;
    std::string err;
    CHECK(ProjectSerializer::fromJsonString(project_json, loaded, &err));
    CHECK(loaded.hasHybridSynthsState());
    CHECK(loaded.hybridSynthsStateJson().find("\"instances\":2") != std::string::npos);
    CHECK(loaded.hybridSynthsStateJson().find("\"outputGain\":0.875") != std::string::npos);
    CHECK(loaded.hybridSynthsStateJson().find("AQIDBA==") != std::string::npos);
    CHECK(loaded.hybridSynthsStateJson().find("\xE9\x8B\xBC\xE7\x90\xB4 Lead") != std::string::npos);
}

int main() {
    testNoUnsolicitedToneOverwrite();
    testControllerLaneModelHelpers();
    testProjectJsonRoundTrip();
    testProjectJsonClipsRoundTrip();
    testBlockOrderAndMelodyFlagRoundTrip();
    testBankProgramOrderAndRoundTrip();
    testSmfExportAndImportRoundTrip();
    testSyxBatchAndEmbeddedProjectRoundTrip();
    testPiMutexAndTrySendSysEx();
    testHybridSynthsStateCowAndRoundTrip();
    testSysExBuilders();
    testBatch4HardeningRegressions();
    testDrumPatternJsonRoundTrip();
    testGlobalAutomationJsonAndSmfRoundTrip();
    testBlockDescriptionAndTagsRoundTrip();
    testTimelineMarkersJsonAndSmfExport();

    if (g_failures == 0) {
        std::cout << "All Phase 5 tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " Phase 5 test assertion(s) failed.\n";
    return 1;
}
