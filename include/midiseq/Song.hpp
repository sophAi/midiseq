#pragma once

#include "midiseq/MidiBlock.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/Pattern.hpp"
#include "midiseq/Types.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace midiseq {

struct TrackConfig {
    uint8_t channel = 0;       // 0..15
    std::string name;
    bool mute = false;
    bool solo = false;
    bool arm = false;
    int8_t transpose = 0;      // Semitones applied during compilation
};

struct SongStep {
    std::string label;
    Tick length_ticks = kPPQ * 4 * 4;  // Default 4 bars in 4/4
    std::array<std::string, kNumChannels> block_ids{};
};

// Tracker-style Song Matrix composing reusable / linked MidiBlock sub-components
// across 16 MIDI channels.
class Song {
public:
    Song();

    double bpm = 120.0;
    uint8_t root_key = 0;  // 0 = C
    ScaleType scale = ScaleType::Major;

    std::array<TrackConfig, kNumChannels> tracks{};
    std::unordered_map<std::string, MidiBlock> blocks;
    std::vector<SongStep> steps;

    // Embedded startup SysEx packets (e.g. syxg100-standalone transactional .syx batch)
    // sent via MIDI Out when a project is loaded (paced to avoid ALSA/pipe saturation).
    std::vector<std::vector<uint8_t>> startup_sysex;
    bool auto_send_startup_sysex = true;
    int sysex_pacing_ms = 3;

    MidiBlock& createBlock(const std::string& id,
                           const std::string& name = {},
                           uint8_t default_channel = 0,
                           Tick length_ticks = kPPQ * 4,
                           int lpb = 4);

    MidiBlock* findBlock(const std::string& id);
    const MidiBlock* findBlock(const std::string& id) const;

    // Clones an existing block (including its ProcessorChain) under a new ID
    // so a matrix cell can diverge independently (Tracker "Clone Unique").
    MidiBlock* cloneBlockUnique(const std::string& src_id, const std::string& new_id);

    size_t addStep(Tick length_ticks = kPPQ * 4 * 4, const std::string& label = {});
    bool setCell(size_t step_idx, uint8_t channel, const std::string& block_id);
    std::string getCell(size_t step_idx, uint8_t channel) const;

    Tick totalLengthTicks() const noexcept;

    // Compiles all steps, tiling blocks across step lengths and rendering
    // non-destructive ProcessorChains into a flat SequenceData for SequencerEngine.
    SequenceData compileToSequence(bool looping = true) const;
};

}  // namespace midiseq
