#include "midiseq/AlsaMidiBackend.hpp"
#include "midiseq/DemoSong.hpp"
#include "midiseq/MidiBlock.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/Pattern.hpp"
#include "midiseq/ProjectSerializer.hpp"
#include "midiseq/SequencerEngine.hpp"
#include "midiseq/SmfIo.hpp"
#include "midiseq/Song.hpp"
#include "midiseq/SysEx.hpp"
#include "midiseq/TrackerProjection.hpp"
#include "midiseq/Types.hpp"

#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

volatile std::sig_atomic_t g_should_exit = 0;

void handleSignal(int) {
    g_should_exit = 1;
}

void printUsage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "Options:\n"
              << "  --list                  List available ALSA MIDI input/output ports\n"
              << "  --connect <client:port> Connect MIDI Out to destination port (e.g. 128:0)\n"
              << "  --in <client:port>      Connect source port to MIDI In\n"
              << "  --bpm <value>           Tempo in BPM (20.0 - 400.0, default: 120.0)\n"
              << "  --duration <seconds>    Stop automatically after N seconds (0 = infinite)\n"
              << "  --no-clock              Disable MIDI Clock (0xF8/0xFA/0xFC) output\n"
              << "  --thru                  Echo incoming MIDI In messages to MIDI Out\n"
              << "  --dump-tracker          Print ASCII Tracker view of demo blocks and exit\n"
              << "  --live-chord            Apply live Diatonic/Major Chord Generator to MIDI In\n"
              << "  --live-arp              Apply live 16th-note Up Arpeggiator to MIDI In\n"
              << "  --load <file.msq.json>  Load project JSON instead of demo song\n"
              << "  --export-mid <out.mid>  Export compiled song as SMF Type 1 MIDI and exit\n"
              << "  --syx <file.syx>        Send paced .syx batch (e.g. HybridSynths setup) before playback\n"
              << "  --sysex-reset <gm|gs|xg> Send SysEx reset before playback\n"
              << "  --help                  Show this help message\n";
}

// Note: shared 3-step demo song lives in midiseq::buildDefaultDemoSong()

std::string describeMidiMessage(const midiseq::MidiMessage& msg) {
    using midiseq::MidiEventType;
    switch (msg.type) {
        case MidiEventType::NoteOn:
            return "NoteOn ch=" + std::to_string(msg.channel + 1) +
                   " note=" + std::to_string(msg.data1) +
                   " vel=" + std::to_string(msg.data2);
        case MidiEventType::NoteOff:
            return "NoteOff ch=" + std::to_string(msg.channel + 1) +
                   " note=" + std::to_string(msg.data1);
        case MidiEventType::ControlChange:
            return "CC ch=" + std::to_string(msg.channel + 1) +
                   " cc=" + std::to_string(msg.data1) +
                   " val=" + std::to_string(msg.data2);
        case MidiEventType::ProgramChange:
            return "PC ch=" + std::to_string(msg.channel + 1) +
                   " pgm=" + std::to_string(msg.data1);
        case MidiEventType::PitchBend:
            return "PB ch=" + std::to_string(msg.channel + 1) +
                   " val=" + std::to_string(msg.pitch_bend);
        case MidiEventType::ChannelPressure:
            return "CP ch=" + std::to_string(msg.channel + 1) +
                   " val=" + std::to_string(msg.data1);
        default:
            return "System";
    }
}

void printPorts(const midiseq::AlsaMidiBackend& backend) {
    std::cout << "Output destinations (writable MIDI ports):\n";
    const auto outs = backend.listOutputDestinations();
    if (outs.empty()) {
        std::cout << "  (none)\n";
    }
    for (const auto& p : outs) {
        std::cout << "  " << std::setw(6) << p.address() << "  "
                  << p.client_name << " / " << p.port_name << "\n";
    }

    std::cout << "\nInput sources (readable MIDI ports):\n";
    const auto ins = backend.listInputSources();
    if (ins.empty()) {
        std::cout << "  (none)\n";
    }
    for (const auto& p : ins) {
        std::cout << "  " << std::setw(6) << p.address() << "  "
                  << p.client_name << " / " << p.port_name << "\n";
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    bool list_only = false;
    bool dump_tracker = false;
    bool send_clock = true;
    bool midi_thru = true;
    bool live_chord = false;
    bool live_arp = false;
    double bpm = 120.0;
    bool bpm_override = false;
    double duration_sec = 0.0;
    std::string connect_out;
    std::string connect_in;
    std::string load_project_path;
    std::string export_mid_path;
    std::string syx_file_path;
    std::string sysex_reset_str;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--list") {
            list_only = true;
        } else if (arg == "--dump-tracker") {
            dump_tracker = true;
        } else if (arg == "--no-clock") {
            send_clock = false;
        } else if (arg == "--thru") {
            midi_thru = true;
        } else if (arg == "--no-thru") {
            midi_thru = false;
        } else if (arg == "--live-chord") {
            live_chord = true;
        } else if (arg == "--live-arp") {
            live_arp = true;
        } else if (arg == "--connect" && i + 1 < argc) {
            connect_out = argv[++i];
        } else if (arg == "--in" && i + 1 < argc) {
            connect_in = argv[++i];
        } else if (arg == "--bpm" && i + 1 < argc) {
            const double parsed = std::strtod(argv[++i], nullptr);
            if (!std::isfinite(parsed)) {
                std::cerr << "Invalid --bpm value (must be finite number)\n";
                return 1;
            }
            bpm = parsed;
            bpm_override = true;
        } else if (arg == "--duration" && i + 1 < argc) {
            duration_sec = std::strtod(argv[++i], nullptr);
        } else if (arg == "--load" && i + 1 < argc) {
            load_project_path = argv[++i];
        } else if (arg == "--export-mid" && i + 1 < argc) {
            export_mid_path = argv[++i];
        } else if (arg == "--syx" && i + 1 < argc) {
            syx_file_path = argv[++i];
        } else if (arg == "--sysex-reset" && i + 1 < argc) {
            sysex_reset_str = argv[++i];
        } else {
            std::cerr << "Unknown or incomplete option: " << arg << "\n";
            printUsage(argv[0]);
            return 1;
        }
    }

    if (!export_mid_path.empty()) {
        midiseq::Song song = midiseq::buildDefaultDemoSong(bpm);
        std::string io_err;
        if (!load_project_path.empty() &&
            !midiseq::ProjectSerializer::loadFromFile(load_project_path, song, &io_err)) {
            std::cerr << "Error loading project: " << io_err << "\n";
            return 1;
        }
        if (!midiseq::SmfIo::exportSongToFile(export_mid_path, song, &io_err)) {
            std::cerr << "Error exporting MIDI: " << io_err << "\n";
            return 1;
        }
        std::cout << "Exported SMF Type 1 MIDI to " << export_mid_path << "\n";
        return 0;
    }

    if (dump_tracker) {
        const auto song = midiseq::buildDefaultDemoSong(bpm);
        std::cout << "=== Block [DR1] (1-bar GM Drums, LPB=4) ===\n";
        if (const auto* dr = song.findBlock("DR1")) {
            std::cout << midiseq::TrackerProjection::formatGridAscii(
                midiseq::TrackerProjection::fromBlock(*dr));
        }
        std::cout << "\n=== Block [CHG] Source Trigger (4-bar, LPB=1) ===\n";
        if (const auto* chg = song.findBlock("CHG")) {
            std::cout << midiseq::TrackerProjection::formatGridAscii(
                midiseq::TrackerProjection::fromBlock(*chg));
            midiseq::MidiBlock baked = *chg;
            midiseq::ProcessorContext ctx{song.bpm, 0, song.root_key, song.scale};
            baked.bakeProcessorsInPlace(ctx);
            baked.length_ticks = midiseq::kPPQ * 4;  // Show bar 1 strummed chord voicing clearly
            baked.setLpb(4);
            std::cout << "\n=== Block [CHG] Baked Bar 1 (Diatonic7th + 30t Strum, LPB=4) ===\n";
            std::cout << midiseq::TrackerProjection::formatGridAscii(
                midiseq::TrackerProjection::fromBlock(baked));
        }
        return 0;
    }

    midiseq::AlsaMidiBackend backend;
    std::string error;
    if (!backend.open("midiseq", &error)) {
        std::cerr << "Error opening ALSA sequencer: " << error << "\n";
        return 1;
    }

    std::cout << "midiseq ALSA client " << backend.clientId()
              << " (Out " << backend.clientId() << ":" << backend.outputPortId()
              << ", In " << backend.clientId() << ":" << backend.inputPortId() << ")\n";

    if (list_only) {
        std::cout << "\n";
        printPorts(backend);
        return 0;
    }

    if (!connect_out.empty()) {
        int c = 0;
        int p = 0;
        if (!midiseq::AlsaMidiBackend::parsePortAddress(connect_out, c, p)) {
            std::cerr << "Invalid --connect address: " << connect_out << " (expected client:port)\n";
            return 1;
        }
        if (!backend.connectOutputTo(c, p, &error)) {
            std::cerr << "Error connecting MIDI Out: " << error << "\n";
            return 1;
        }
        std::cout << "Connected MIDI Out -> " << c << ":" << p << "\n";
    } else {
        midiseq::AlsaPortInfo matched;
        if (backend.connectDefaultOutput(midiseq::kDefaultSynthClientName,
                                         midiseq::kDefaultSynthPortName,
                                         &matched)) {
            std::cout << "Auto-connected MIDI Out -> " << matched.address()
                      << " (" << matched.client_name << " / " << matched.port_name << ")\n";
        } else {
            std::cout << "Default output " << midiseq::kDefaultSynthClientName << " / "
                      << midiseq::kDefaultSynthPortName
                      << " not found (use --connect <client:port> to pick another device).\n";
        }
    }

    if (!connect_in.empty()) {
        int c = 0;
        int p = 0;
        if (!midiseq::AlsaMidiBackend::parsePortAddress(connect_in, c, p)) {
            std::cerr << "Invalid --in address: " << connect_in << " (expected client:port)\n";
            return 1;
        }
        if (!backend.connectInputFrom(c, p, &error)) {
            std::cerr << "Error connecting MIDI In: " << error << "\n";
            return 1;
        }
        std::cout << "Connected MIDI In <- " << c << ":" << p << "\n";
    }

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    midiseq::Song song = midiseq::buildDefaultDemoSong(bpm);
    if (!load_project_path.empty()) {
        if (!midiseq::ProjectSerializer::loadFromFile(load_project_path, song, &error)) {
            std::cerr << "Error loading project: " << error << "\n";
            return 1;
        }
        std::cout << "Loaded project: " << load_project_path << "\n";
    }

    if (!syx_file_path.empty()) {
        std::vector<std::vector<uint8_t>> pkts;
        if (!midiseq::loadSyxFile(syx_file_path, pkts, &error)) {
            std::cerr << "Error loading .syx file: " << error << "\n";
            return 1;
        }
        if (!backend.sendSysExBatch(pkts, song.sysex_pacing_ms, nullptr, &error)) {
            std::cerr << "Error sending .syx batch: " << error << "\n";
            return 1;
        }
        std::cout << "Sent .syx batch: " << pkts.size() << " packets from " << syx_file_path << "\n";
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    } else if (song.auto_send_startup_sysex && song.hasStartupSysEx()) {
        const auto& syx_pkts = song.startupSysEx();
        if (!backend.sendSysExBatch(syx_pkts, song.sysex_pacing_ms, nullptr, &error)) {
            std::cerr << "Error sending embedded startup SysEx: " << error << "\n";
            return 1;
        }
        std::cout << "Sent embedded startup SysEx: " << syx_pkts.size() << " packets\n";
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (!sysex_reset_str.empty()) {
        midiseq::SysExResetType rtype = midiseq::SysExResetType::GM;
        if (sysex_reset_str == "gs" || sysex_reset_str == "GS") rtype = midiseq::SysExResetType::GS;
        else if (sysex_reset_str == "xg" || sysex_reset_str == "XG") rtype = midiseq::SysExResetType::XG;
        const auto bytes = midiseq::buildSysExReset(rtype);
        if (backend.sendSysEx(bytes, true)) {
            std::cout << "Sent SysEx reset: " << midiseq::sysExResetName(rtype)
                      << " (" << bytes.size() << " bytes)\n";
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    midiseq::SequencerEngine engine(backend);
    engine.setBpm(bpm_override ? bpm : song.bpm);
    engine.setSongKeyScale(song.root_key, song.scale);
    engine.setSendMidiClock(send_clock);
    engine.setMidiThru(midi_thru);
    for (int ch = 0; ch < midiseq::kNumChannels; ++ch) {
        engine.setChannelMute(static_cast<uint8_t>(ch), song.tracks[static_cast<size_t>(ch)].mute);
        engine.setChannelSolo(static_cast<uint8_t>(ch), song.tracks[static_cast<size_t>(ch)].solo);
    }
    engine.setLoopRange(song.loop_range_enabled, song.loop_start_tick, song.loop_end_tick);
    engine.setSequence(song.compileToSequence(true));

    if (live_chord || live_arp) {
        auto live_chain = std::make_unique<midiseq::ProcessorChain>();
        if (live_chord) {
            midiseq::ChordParams cp;
            cp.quality = midiseq::ChordQuality::Diatonic7th;
            cp.follow_song_scale = true;
            live_chain->add(std::make_unique<midiseq::ChordGeneratorProcessor>(cp));
        }
        if (live_arp) {
            midiseq::ArpParams ap;
            ap.mode = midiseq::ArpMode::Up;
            ap.step_ticks = midiseq::kPPQ / 4;
            ap.octaves = 2;
            ap.gate = 0.7;
            live_chain->add(std::make_unique<midiseq::ArpeggiatorProcessor>(ap));
        }
        engine.setLiveProcessorChain(std::move(live_chain));
        engine.setLiveInputEnabled(true);
    }

    engine.startThread();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    std::cout << "Playing Phase 2 Algorithmic Song (Ch1 ChordGen+Strum, Ch2 Bass, Ch3 ChordGen->Arp, Ch10 Drums) at "
              << engine.bpm() << " BPM"
              << " | Clock: " << (send_clock ? "ON" : "OFF")
              << " | Thru: " << (midi_thru ? "ON" : "OFF")
              << " | LiveChord: " << (live_chord ? "ON" : "OFF")
              << " | LiveArp: " << (live_arp ? "ON" : "OFF")
              << " | RT SCHED_FIFO: " << (engine.rtPriorityAcquired() ? "YES" : "NO")
              << "\nPress Ctrl+C to stop.\n";

    engine.play();

    const auto start_wall = std::chrono::steady_clock::now();
    auto last_print = start_wall;

    while (!g_should_exit) {
        midiseq::MidiMessage in_msg;
        while (engine.popMidiInMessage(in_msg)) {
            std::cout << "\n[MIDI IN] " << describeMidiMessage(in_msg) << "\n";
        }

        const auto now = std::chrono::steady_clock::now();
        if (duration_sec > 0.0) {
            const double elapsed = std::chrono::duration<double>(now - start_wall).count();
            if (elapsed >= duration_sec) {
                break;
            }
        }

        if (now - last_print >= std::chrono::milliseconds(100)) {
            last_print = now;
            const auto bbt = midiseq::formatBarBeatTick(engine.currentTick());
            std::cout << "\rPos " << bbt
                      << " | ActiveNotes " << std::setw(2) << engine.activeNoteCount()
                      << " | ChMask 0x" << std::hex << std::setw(4) << std::setfill('0')
                      << engine.activeChannelMask() << std::dec << std::setfill(' ')
                      << std::flush;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    std::cout << "\nStopping...\n";
    engine.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    engine.stopThread();

    std::cout << "Stopped cleanly. Remaining active notes: " << engine.activeNoteCount() << "\n";
    return (engine.activeNoteCount() == 0) ? 0 : 2;
}
