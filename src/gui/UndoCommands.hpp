#pragma once

#include "midiseq/MidiBlock.hpp"
#include "midiseq/Song.hpp"

#include <QString>
#include <QUndoCommand>
#include <QUndoStack>

#include <functional>
#include <string>
#include <utility>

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
                     ApplyCallback on_applied)
        : QUndoCommand(description),
          song_(song),
          block_id_(block_id.toStdString()),
          before_(std::move(before)),
          after_(std::move(after)),
          on_applied_(std::move(on_applied)) {}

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
};

// Note: QUndoStack::push() immediately executes redo().
inline void pushBlockEdit(QUndoStack* stack,
                          Song& song,
                          const QString& block_id,
                          MidiBlock before,
                          MidiBlock after,
                          const QString& description,
                          BlockEditCommand::ApplyCallback on_applied) {
    if (stack) {
        stack->push(new BlockEditCommand(song, block_id, std::move(before), std::move(after),
                                         description, std::move(on_applied)));
    } else if (auto* blk = song.findBlock(block_id.toStdString())) {
        *blk = std::move(after);
        if (on_applied) {
            on_applied(block_id);
        }
    }
}

}  // namespace midiseq::gui
