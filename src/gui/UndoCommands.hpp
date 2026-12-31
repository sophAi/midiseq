#pragma once

#include "midiseq/MidiBlock.hpp"
#include "midiseq/Song.hpp"

#include <QString>
#include <QUndoCommand>
#include <QUndoStack>

#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace midiseq::gui {

// Snapshot-based undoable command for any mutation to a MidiBlock
// (Piano Roll edits, Tracker edits, Bake, Quantize, Transpose, etc.).
class BlockEditCommand final : public QUndoCommand {
public:
    using ApplyCallback = std::function<void(const QString&)>;

    BlockEditCommand(Song& song,
                     const QString& block_id,
                     MidiBlock before,
                     MidiBlock after,
                     const QString& description,
                     ApplyCallback on_applied,
                     int merge_id = -1,
                     uint64_t merge_key = 0)
        : QUndoCommand(description),
          song_(song),
          block_id_(block_id.toStdString()),
          before_(std::move(before)),
          after_(std::move(after)),
          on_applied_(std::move(on_applied)),
          merge_id_(merge_id),
          merge_key_(merge_key) {}

    int id() const override { return merge_id_; }

    bool mergeWith(const QUndoCommand* other) override {
        if (merge_id_ < 0 || !other || other->id() != merge_id_) {
            return false;
        }
        const auto* o = static_cast<const BlockEditCommand*>(other);
        if (o->block_id_ != block_id_ || o->merge_key_ != merge_key_) {
            return false;
        }
        after_ = o->after_;
        setText(o->text());
        return true;
    }

    void undo() override {
        if (auto* blk = song_.findBlock(block_id_)) {
            *blk = before_;
            if (on_applied_) {
                on_applied_(QString::fromStdString(block_id_));
            }
        }
    }

    void redo() override {
        if (auto* blk = song_.findBlock(block_id_)) {
            *blk = after_;
            if (on_applied_) {
                on_applied_(QString::fromStdString(block_id_));
            }
        }
    }

private:
    Song& song_;
    std::string block_id_;
    MidiBlock before_;
    MidiBlock after_;
    ApplyCallback on_applied_;
    int merge_id_ = -1;
    uint64_t merge_key_ = 0;
};

// Note: QUndoStack::push() immediately executes redo().
inline void pushBlockEdit(QUndoStack* stack,
                          Song& song,
                          const QString& block_id,
                          MidiBlock before,
                          MidiBlock after,
                          const QString& description,
                          BlockEditCommand::ApplyCallback on_applied,
                          int merge_id = -1,
                          uint64_t merge_key = 0) {
    if (stack) {
        stack->push(new BlockEditCommand(song, block_id, std::move(before), std::move(after),
                                         description, std::move(on_applied), merge_id, merge_key));
    } else if (auto* blk = song.findBlock(block_id.toStdString())) {
        *blk = std::move(after);
        if (on_applied) {
            on_applied(block_id);
        }
    }
}

// Snapshot-based undoable command for clip placement/move/resize/split/delete on Song::clips.
class TimelineClipsCommand final : public QUndoCommand {
public:
    using ApplyCallback = std::function<void()>;

    TimelineClipsCommand(Song& song,
                         std::vector<TrackClip> before,
                         std::vector<TrackClip> after,
                         const QString& description,
                         ApplyCallback on_applied)
        : QUndoCommand(description),
          song_(song),
          before_(std::move(before)),
          after_(std::move(after)),
          on_applied_(std::move(on_applied)) {}

    void undo() override {
        song_.clips = before_;
        if (on_applied_) on_applied_();
    }

    void redo() override {
        song_.clips = after_;
        if (on_applied_) on_applied_();
    }

private:
    Song& song_;
    std::vector<TrackClip> before_;
    std::vector<TrackClip> after_;
    ApplyCallback on_applied_;
};

inline void pushTimelineClipsEdit(QUndoStack* stack,
                                  Song& song,
                                  std::vector<TrackClip> before,
                                  std::vector<TrackClip> after,
                                  const QString& description,
                                  TimelineClipsCommand::ApplyCallback on_applied) {
    if (stack) {
        stack->push(new TimelineClipsCommand(song, std::move(before), std::move(after),
                                             description, std::move(on_applied)));
    } else {
        song.clips = std::move(after);
        if (on_applied) on_applied();
    }
}

// Snapshot-based undoable command for timeline operations that also mutate Song::blocks
// (e.g., "+ New Clip" or "Clone Unique").
class TimelineFullCommand final : public QUndoCommand {
public:
    using ApplyCallback = std::function<void()>;

    TimelineFullCommand(Song& song,
                        std::vector<TrackClip> before_clips,
                        std::unordered_map<std::string, MidiBlock> before_blocks,
                        std::vector<std::string> before_order,
                        std::vector<TrackClip> after_clips,
                        std::unordered_map<std::string, MidiBlock> after_blocks,
                        std::vector<std::string> after_order,
                        const QString& description,
                        ApplyCallback on_applied)
        : QUndoCommand(description),
          song_(song),
          before_clips_(std::move(before_clips)),
          before_blocks_(std::move(before_blocks)),
          before_order_(std::move(before_order)),
          after_clips_(std::move(after_clips)),
          after_blocks_(std::move(after_blocks)),
          after_order_(std::move(after_order)),
          on_applied_(std::move(on_applied)) {}

    void undo() override {
        song_.clips = before_clips_;
        song_.blocks = before_blocks_;
        song_.block_order = before_order_;
        song_.ensureBlockOrderConsistent();
        if (on_applied_) on_applied_();
    }

    void redo() override {
        song_.clips = after_clips_;
        song_.blocks = after_blocks_;
        song_.block_order = after_order_;
        song_.ensureBlockOrderConsistent();
        if (on_applied_) on_applied_();
    }

private:
    Song& song_;
    std::vector<TrackClip> before_clips_;
    std::unordered_map<std::string, MidiBlock> before_blocks_;
    std::vector<std::string> before_order_;
    std::vector<TrackClip> after_clips_;
    std::unordered_map<std::string, MidiBlock> after_blocks_;
    std::vector<std::string> after_order_;
    ApplyCallback on_applied_;
};

inline void pushTimelineFullEdit(QUndoStack* stack,
                                 Song& song,
                                 std::vector<TrackClip> before_clips,
                                 std::unordered_map<std::string, MidiBlock> before_blocks,
                                 std::vector<TrackClip> after_clips,
                                 std::unordered_map<std::string, MidiBlock> after_blocks,
                                 const QString& description,
                                 TimelineFullCommand::ApplyCallback on_applied,
                                 std::vector<std::string> before_order = {},
                                 std::vector<std::string> after_order = {}) {
    if (before_order.empty()) {
        before_order = song.block_order;
    }
    if (after_order.empty()) {
        after_order = song.block_order;
    }
    if (stack) {
        stack->push(new TimelineFullCommand(song, std::move(before_clips), std::move(before_blocks),
                                            std::move(before_order),
                                            std::move(after_clips), std::move(after_blocks),
                                            std::move(after_order),
                                            description, std::move(on_applied)));
    } else {
        song.clips = std::move(after_clips);
        song.blocks = std::move(after_blocks);
        song.block_order = std::move(after_order);
        song.ensureBlockOrderConsistent();
        if (on_applied) on_applied();
    }
}

// Snapshot-based undoable command for reordering Song::block_order (1-based Clip Library IDs).
class BlockOrderCommand final : public QUndoCommand {
public:
    using ApplyCallback = std::function<void()>;

    BlockOrderCommand(Song& song,
                      std::vector<std::string> before,
                      std::vector<std::string> after,
                      const QString& description,
                      ApplyCallback on_applied)
        : QUndoCommand(description),
          song_(song),
          before_(std::move(before)),
          after_(std::move(after)),
          on_applied_(std::move(on_applied)) {}

    void undo() override {
        song_.block_order = before_;
        song_.ensureBlockOrderConsistent();
        if (on_applied_) on_applied_();
    }

    void redo() override {
        song_.block_order = after_;
        song_.ensureBlockOrderConsistent();
        if (on_applied_) on_applied_();
    }

private:
    Song& song_;
    std::vector<std::string> before_;
    std::vector<std::string> after_;
    ApplyCallback on_applied_;
};

inline void pushBlockOrderEdit(QUndoStack* stack,
                               Song& song,
                               std::vector<std::string> before,
                               std::vector<std::string> after,
                               const QString& description,
                               BlockOrderCommand::ApplyCallback on_applied) {
    if (stack) {
        stack->push(new BlockOrderCommand(song, std::move(before), std::move(after),
                                          description, std::move(on_applied)));
    } else {
        song.block_order = std::move(after);
        song.ensureBlockOrderConsistent();
        if (on_applied) on_applied();
    }
}

// Snapshot-based undoable command for Sub-Lane add/remove operations that mutate
// both Song::tracks (lane_count / lane_mute_mask) and Song::clips.
class TimelineTracksClipsCommand final : public QUndoCommand {
public:
    using ApplyCallback = std::function<void()>;

    TimelineTracksClipsCommand(Song& song,
                               std::array<TrackConfig, kNumChannels> before_tracks,
                               std::vector<TrackClip> before_clips,
                               std::array<TrackConfig, kNumChannels> after_tracks,
                               std::vector<TrackClip> after_clips,
                               const QString& description,
                               ApplyCallback on_applied)
        : QUndoCommand(description),
          song_(song),
          before_tracks_(std::move(before_tracks)),
          before_clips_(std::move(before_clips)),
          after_tracks_(std::move(after_tracks)),
          after_clips_(std::move(after_clips)),
          on_applied_(std::move(on_applied)) {}

    void undo() override {
        song_.tracks = before_tracks_;
        song_.clips = before_clips_;
        if (on_applied_) on_applied_();
    }

    void redo() override {
        song_.tracks = after_tracks_;
        song_.clips = after_clips_;
        if (on_applied_) on_applied_();
    }

private:
    Song& song_;
    std::array<TrackConfig, kNumChannels> before_tracks_;
    std::vector<TrackClip> before_clips_;
    std::array<TrackConfig, kNumChannels> after_tracks_;
    std::vector<TrackClip> after_clips_;
    ApplyCallback on_applied_;
};

inline void pushTimelineTracksClipsEdit(QUndoStack* stack,
                                        Song& song,
                                        std::array<TrackConfig, kNumChannels> before_tracks,
                                        std::vector<TrackClip> before_clips,
                                        std::array<TrackConfig, kNumChannels> after_tracks,
                                        std::vector<TrackClip> after_clips,
                                        const QString& description,
                                        TimelineTracksClipsCommand::ApplyCallback on_applied) {
    if (stack) {
        stack->push(new TimelineTracksClipsCommand(
            song, std::move(before_tracks), std::move(before_clips),
            std::move(after_tracks), std::move(after_clips),
            description, std::move(on_applied)));
    } else {
        song.tracks = std::move(after_tracks);
        song.clips = std::move(after_clips);
        if (on_applied) on_applied();
    }
}

// Snapshot-based undoable command for Song-level Tempo / Global Volume automation
// and Tracks Vol/Pan initial settings.
struct GlobalAutomationSnapshot {
    std::vector<TempoEvent> tempo_events;
    std::vector<TempoNode> tempo_nodes;
    std::vector<GlobalVolumeEvent> global_volume_events;
    GlobalVolumeMode global_volume_mode = GlobalVolumeMode::CC11Expression;
    std::array<TrackConfig, kNumChannels> tracks{};

    static GlobalAutomationSnapshot capture(const Song& song) {
        return {song.tempo_events, song.tempo_nodes, song.global_volume_events,
                song.global_volume_mode, song.tracks};
    }

    void applyTo(Song& song) const {
        song.tempo_events = tempo_events;
        song.tempo_nodes = tempo_nodes;
        song.global_volume_events = global_volume_events;
        song.global_volume_mode = global_volume_mode;
        song.tracks = tracks;
    }
};

class GlobalAutomationCommand final : public QUndoCommand {
public:
    using ApplyCallback = std::function<void()>;

    GlobalAutomationCommand(Song& song,
                            GlobalAutomationSnapshot before,
                            GlobalAutomationSnapshot after,
                            const QString& description,
                            ApplyCallback on_applied)
        : QUndoCommand(description),
          song_(song),
          before_(std::move(before)),
          after_(std::move(after)),
          on_applied_(std::move(on_applied)) {}

    void undo() override {
        before_.applyTo(song_);
        if (on_applied_) on_applied_();
    }

    void redo() override {
        after_.applyTo(song_);
        if (on_applied_) on_applied_();
    }

private:
    Song& song_;
    GlobalAutomationSnapshot before_;
    GlobalAutomationSnapshot after_;
    ApplyCallback on_applied_;
};

inline void pushGlobalAutomationEdit(QUndoStack* stack,
                                     Song& song,
                                     GlobalAutomationSnapshot before,
                                     GlobalAutomationSnapshot after,
                                     const QString& description,
                                     GlobalAutomationCommand::ApplyCallback on_applied) {
    if (stack) {
        stack->push(new GlobalAutomationCommand(
            song, std::move(before), std::move(after), description, std::move(on_applied)));
    } else {
        after.applyTo(song);
        if (on_applied) on_applied();
    }
}

// Snapshot-based undoable command for Song::markers (Markers & Vertical Divider Lines).
class SongMarkersCommand final : public QUndoCommand {
public:
    using ApplyCallback = std::function<void()>;

    SongMarkersCommand(Song& song,
                       std::vector<TimelineMarker> before,
                       std::vector<TimelineMarker> after,
                       const QString& description,
                       ApplyCallback on_applied)
        : QUndoCommand(description),
          song_(song),
          before_(std::move(before)),
          after_(std::move(after)),
          on_applied_(std::move(on_applied)) {}

    void undo() override {
        song_.markers = before_;
        song_.normalizeMarkers();
        if (on_applied_) on_applied_();
    }

    void redo() override {
        song_.markers = after_;
        song_.normalizeMarkers();
        if (on_applied_) on_applied_();
    }

private:
    Song& song_;
    std::vector<TimelineMarker> before_;
    std::vector<TimelineMarker> after_;
    ApplyCallback on_applied_;
};

inline void pushSongMarkersEdit(QUndoStack* stack,
                                Song& song,
                                std::vector<TimelineMarker> before,
                                std::vector<TimelineMarker> after,
                                const QString& description,
                                SongMarkersCommand::ApplyCallback on_applied) {
    if (stack) {
        stack->push(new SongMarkersCommand(
            song, std::move(before), std::move(after), description, std::move(on_applied)));
    } else {
        song.markers = std::move(after);
        song.normalizeMarkers();
        if (on_applied) on_applied();
    }
}

}  // namespace midiseq::gui
