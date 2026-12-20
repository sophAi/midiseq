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

void testProjectJsonRoundTrip() {
    using namespace midiseq;
    Song orig = buildDefaultDemoSong(132.5);
    orig.root_key = 2;  // D
    orig.scale = ScaleType::Dorian;
    orig.tracks[0].transpose = 3;
    orig.tracks[1].mute = true;
    orig.auto_send_startup_sysex = true;
    orig.sysex_pacing_ms = 4;
    orig.startup_sysex.push_back(buildSysExReset(SysExResetType::XG));
    orig.startup_sysex.push_back({0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x01, 0x01, 0xF7});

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
    CHECK(loaded.startup_sysex.size() == 2);
    CHECK(loaded.startup_sysex[0] == orig.startup_sysex[0]);
    CHECK(loaded.startup_sysex[1] == orig.startup_sysex[1]);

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

    CHECK(loaded.compileToSequence(false).notes.size() == orig.compileToSequence(false).notes.size());

    const std::string tmp_path = "/tmp/midiseq_test_project.msq.json";
    CHECK(ProjectSerializer::saveToFile(tmp_path, orig, &err));
    Song from_file;
    CHECK(ProjectSerializer::loadFromFile(tmp_path, from_file, &err));
    CHECK(from_file.blocks.size() == orig.blocks.size());
    CHECK(from_file.startup_sysex.size() == 2);
}

void testSmfExportAndImportRoundTrip() {
    using namespace midiseq;
    const Song orig = buildDefaultDemoSong(128.0);
    const auto expected_seq = orig.compileToSequence(false);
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
    CHECK(imp_single.compileToSequence(false).notes.size() == expected_seq.notes.size());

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
    // Construct a simulated SYXG100 transactional batch including two ~2.35 KB VST2 chunks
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

int main() {
    testNoUnsolicitedToneOverwrite();
    testProjectJsonRoundTrip();
    testSmfExportAndImportRoundTrip();
    testSyxBatchAndEmbeddedProjectRoundTrip();
    testSysExBuilders();

    if (g_failures == 0) {
        std::cout << "All Phase 5 tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " Phase 5 test assertion(s) failed.\n";
    return 1;
}
