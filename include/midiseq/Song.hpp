#pragma once

#include "midiseq/MidiBlock.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/Pattern.hpp"
#include "midiseq/Types.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace midiseq {

inline constexpr uint8_t kMaxLanesPerTrack = 8;

struct TrackConfig {
    uint8_t channel = 0;       // 0..15
    std::string name;
    bool mute = false;
    bool solo = false;
    bool arm = false;
    int8_t transpose = 0;      // Semitones applied during compilation
    uint8_t lane_count = 1;    // 1..kMaxLanesPerTrack (Main + Sub-Lanes)
    uint8_t lane_mute_mask = 0; // Bit lane = muted (used for sub-lanes lane >= 1)
    int8_t initial_volume = -1; // -1 = unset ('-', keep external synth), 0..127 = CC7
    int8_t initial_pan = -1;    // -1 = unset ('-', keep external synth), 0..127 = CC10
};

struct SongStep {
    std::string label;
    Tick length_ticks = kPPQ * 4 * 4;  // Default 4 bars in 4/4
    std::array<std::string, kNumChannels> block_ids{};
};

// Free-placement Cakewalk-style MIDI Clip referencing a shared MidiBlock by ID.
// length_ticks == 0 means "use the referenced block's natural length_ticks".
struct TrackClip {
    uint64_t id = 0;
    uint8_t track = 0;          // 0..15 track index
    uint8_t lane = 0;           // 0 = Main lane, 1..7 = Sub-Lane 1..7
    std::string block_id;
    Tick start_tick = 0;
    Tick length_ticks = 0;      // 0 = natural block length; >0 tiles/trims block
};

// Tracker-style Song Matrix & free-placement Clip Timeline composing reusable /
// linked MidiBlock sub-components across 16 MIDI channels.
class Song {
public:
    Song();

    double bpm = 120.0;
    uint8_t root_key = 0;  // 0 = C
    ScaleType scale = ScaleType::Major;

    std::array<TrackConfig, kNumChannels> tracks{};
    std::unordered_map<std::string, MidiBlock> blocks;
    std::vector<std::string> block_order;  // Stable 1-based display order for Clip Library & Timeline IDs
    std::vector<SongStep> steps;
    std::vector<TrackClip> clips;
    std::vector<TimelineMarker> markers;

    // Merged Marker / Bookmark / Vertical Divider Line API
    uint64_t upsertMarker(Tick tick,
                          const std::string& name,
                          uint32_t color_rgb = 0,
                          bool show_vertical_line = true);
    bool removeMarkerAtTick(Tick tick);
    bool removeMarkerById(uint64_t id);
    bool toggleVerticalLineAtTick(Tick tick, uint32_t default_color_rgb = 0);
    const TimelineMarker* findMarkerAtTick(Tick tick) const noexcept;
    const TimelineMarker* findActiveNamedMarkerAtTick(Tick tick) const noexcept;
    std::pair<Tick, Tick> sectionBoundsAtTick(Tick tick) const noexcept;
    void normalizeMarkers();

    // Loop range for timeline audition & arrangement cycling.
    bool loop_range_enabled = false;
    Tick loop_start_tick = 0;
    Tick loop_end_tick = kPPQ * 4 * 4;

    // Embedded startup SysEx packets (e.g. hybridsynths transactional .syx batch)
    // stored copy-on-write so AsyncSongCompiler snapshots copy only a shared_ptr.
    using SysExPacketList = std::vector<std::vector<uint8_t>>;
    std::shared_ptr<const SysExPacketList> startup_sysex;
    bool auto_send_startup_sysex = true;
    int sysex_pacing_ms = 3;

    bool hasStartupSysEx() const noexcept {
        return startup_sysex && !startup_sysex->empty();
    }
    const SysExPacketList& startupSysEx() const noexcept {
        static const SysExPacketList kEmpty;
        return startup_sysex ? *startup_sysex : kEmpty;
    }
    void setStartupSysEx(SysExPacketList packets) {
        if (packets.empty()) {
            startup_sysex.reset();
        } else {
            startup_sysex = std::make_shared<const SysExPacketList>(std::move(packets));
        }
    }
    void appendStartupSysEx(std::vector<uint8_t> packet) {
        SysExPacketList next;
        if (startup_sysex) {
            next = *startup_sysex;
        }
        next.push_back(std::move(packet));
        startup_sysex = std::make_shared<const SysExPacketList>(std::move(next));
    }
    void clearStartupSysEx() noexcept { startup_sysex.reset(); }

    // Opaque HybridSynths full state JSON object (Format F1) stored copy-on-write
    // so AsyncSongCompiler snapshots copy only a shared_ptr and unknown fields round-trip losslessly.
    std::shared_ptr<const std::string> hybridsynths_state_json;

    bool hasHybridSynthsState() const noexcept {
        return hybridsynths_state_json && !hybridsynths_state_json->empty();
    }
    const std::string& hybridSynthsStateJson() const noexcept {
        static const std::string kEmpty;
        return hybridsynths_state_json ? *hybridsynths_state_json : kEmpty;
    }
    void setHybridSynthsStateJson(std::string json_obj) {
        if (json_obj.empty()) {
            hybridsynths_state_json.reset();
        } else {
            hybridsynths_state_json = std::make_shared<const std::string>(std::move(json_obj));
        }
    }
    void clearHybridSynthsState() noexcept { hybridsynths_state_json.reset(); }

    // Song-wide automation curves
    std::vector<TempoEvent> tempo_events;  // Legacy discrete tempo events (fallback when tempo_nodes is empty)
    std::vector<TempoNode> tempo_nodes;    // Primary SVG-style vector tempo curve nodes
    std::vector<GlobalVolumeEvent> global_volume_events;
    GlobalVolumeMode global_volume_mode = GlobalVolumeMode::CC11Expression;

    // SVG-style vector Tempo node helpers
    static double evalTempoSegmentCurve(double u, double tension) noexcept;
    size_t upsertTempoNode(const TempoNode& node);
    bool removeTempoNodeAt(size_t index);
    void clearTempoNodes() noexcept {
        tempo_nodes.clear();
        tempo_events.clear();
    }
    void promoteLegacyTempoEventsToNodes();
    double evaluateTempoAtTick(Tick tick) const noexcept;
    std::vector<TempoEvent> compileTempoEvents(Tick sample_step_ticks = kPPQ / 4,
                                               double min_delta_bpm = 0.5) const;

    // Global Tempo map helpers (legacy discrete API retained for compatibility)
    void setTempoEvent(Tick tick, double bpm_val);
    void eraseTempoRange(Tick from_tick, Tick to_tick);
    void thinTempoEvents(double min_delta_bpm = 1.0);
    void clearTempoEvents() noexcept { tempo_events.clear(); }
    double effectiveBpmAtTick(Tick tick) const noexcept;

    // Global Volume (%) curve helpers & 4-layer CC7 base resolution
    void setGlobalVolumeEvent(Tick tick, uint8_t percent);
    void eraseGlobalVolumeRange(Tick from_tick, Tick to_tick);
    void thinGlobalVolumeEvents(int min_delta_pct = 2);
    void clearGlobalVolumeEvents() noexcept { global_volume_events.clear(); }
    uint8_t globalVolumePercentAtTick(Tick tick) const noexcept;
    std::array<int8_t, kNumChannels> extractStartupSysExVolumes() const noexcept;
    uint8_t resolveCc7BaseVolume(uint8_t ch,
                                 const std::array<int8_t, kNumChannels>& syx_vols) const noexcept;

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

    // Free-placement Clip Timeline API (preferred when !clips.empty()).
    bool hasClips() const noexcept { return !clips.empty(); }
    uint64_t addClip(uint8_t track,
                     const std::string& block_id,
                     Tick start_tick,
                     Tick length_ticks = 0,
                     uint8_t lane = 0);
    uint64_t insertClipWithId(const TrackClip& clip);
    bool removeClip(uint64_t clip_id);
    TrackClip* findClip(uint64_t clip_id) noexcept;
    const TrackClip* findClip(uint64_t clip_id) const noexcept;
    bool moveResizeClip(uint64_t clip_id,
                        uint8_t new_track,
                        Tick new_start_tick,
                        Tick new_length_ticks,
                        int new_lane = -1);
    uint64_t splitClip(uint64_t clip_id, Tick split_tick);
    TrackClip* cloneClipUnique(uint64_t clip_id, const std::string& new_block_id);
    void syncClipsFromSteps();

    // Channel Sub-Lane management API.
    uint8_t addSubLane(uint8_t track);
    bool removeSubLane(uint8_t track, uint8_t lane);
    bool isLaneMuted(uint8_t track, uint8_t lane) const noexcept;
    void setLaneMuted(uint8_t track, uint8_t lane, bool muted) noexcept;

    // Block Pool management API.
    void ensureBlockOrderConsistent();
    int displayIdForBlock(const std::string& block_id) const;
    std::string blockIdForDisplayId(int display_id) const;
    bool moveBlockOrder(const std::string& block_id, int delta);
    size_t countBlockUsage(const std::string& block_id) const noexcept;
    std::vector<std::string> unusedBlockIds() const;
    bool renameBlock(const std::string& old_id, const std::string& new_id);
    bool deleteBlock(const std::string& block_id);
    MidiBlock* renderBlockToNew(const std::string& src_id, const std::string& new_id);
    std::string generateUniqueBlockId(const std::string& prefix) const;

    Tick totalLengthTicks() const noexcept;

    // Compiles all clips (if !clips.empty()) or legacy steps, tiling blocks
    // and rendering non-destructive ProcessorChains into a flat SequenceData.
    SequenceData compileToSequence(bool looping = true) const;

    // Compiles a single block (with its ProcessorChain, CC, and Pitch Bend) for
    // Block Studio audition playback.
    SequenceData compileBlockAuditionSequence(const std::string& block_id, bool looping = true) const;

    // Compilation & per-block render cache telemetry (Stage 1 & Stage 2).
    struct CompileStats {
        size_t last_unique_blocks = 0;
        size_t last_cache_hits = 0;
        size_t last_cache_misses = 0;
        bool last_parallel_used = false;
        size_t last_worker_threads = 1;
        int64_t last_compile_us = 0;
        uint64_t total_compiles = 0;
        uint64_t total_cache_hits = 0;
        uint64_t total_cache_misses = 0;
    };
    struct BlockRenderCache;
    CompileStats lastCompileStats() const noexcept;
    void clearRenderCache() const noexcept;

private:
    uint64_t next_clip_id_ = 1;
    uint64_t next_marker_id_ = 1;
    mutable std::shared_ptr<BlockRenderCache> render_cache_;
};

}  // namespace midiseq
