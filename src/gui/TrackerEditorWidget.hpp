#pragma once

#include "midiseq/Song.hpp"
#include "midiseq/TrackerProjection.hpp"
#include "midiseq/Types.hpp"

#include <QWidget>
#include <cstdint>
#include <functional>

class QLabel;
class QScrollArea;
class QSpinBox;
class QUndoStack;

namespace midiseq::gui {

class TrackerGridCanvas;

// Custom QPainter keyboard-first Tracker Editor sharing the exact same MidiBlock
// as PianoRollWidget via lossless TrackerProjection (multi-column + delay ticks).
class TrackerEditorWidget : public QWidget {
    Q_OBJECT

public:
    using BlockEditedCallback = std::function<void(const QString&)>;

    explicit TrackerEditorWidget(Song& song,
                                 QUndoStack* undo_stack,
                                 BlockEditedCallback on_block_edited,
                                 QWidget* parent = nullptr);

    void setBlock(const QString& block_id);
    QString blockId() const noexcept { return block_id_; }
    void refreshFromBlock();
    void setPlayheadTick(Tick block_local_tick);

    // Keyboard & cursor API (shared by QKeyEvent handler and headless tests).
    bool handleKeyInput(int qt_key, Qt::KeyboardModifiers mods = Qt::NoModifier);
    void setCursor(int row, int col, bool extend_selection = false);
    int cursorRow() const noexcept { return cursor_row_; }
    int cursorCol() const noexcept { return cursor_col_; }
    int rowCount() const noexcept { return grid_.num_rows; }
    int columnCount() const noexcept { return grid_.num_columns; }

    void setBaseOctave(int oct);
    int baseOctave() const noexcept { return base_octave_; }
    void setEditStep(int step);
    int editStep() const noexcept { return edit_step_; }

    void insertNoteOffAtCursor();
    void clearCursorCell();
    void nudgeCursorDelay(int delta_ticks);
    void transposeSelection(int semitones);
    void interpolateSelectionVelocity(uint8_t start_vel, uint8_t end_vel);

signals:
    void previewNoteRequested(uint8_t channel, uint8_t pitch, uint8_t velocity);

private:
    friend class TrackerGridCanvas;

    MidiBlock* currentBlock() noexcept;
    const MidiBlock* currentBlock() const noexcept;
    void commitEdit(MidiBlock before, const MidiBlock& after, const QString& description);
    void ensureCursorVisible();
    void updateCanvasGeometry();
    int selectionStartRow() const noexcept;
    int selectionEndRow() const noexcept;
    static int qwertyKeyToSemitoneOffset(int qt_key) noexcept;

    Song& song_;
    QUndoStack* undo_stack_ = nullptr;
    BlockEditedCallback on_block_edited_;

    QString block_id_;
    TrackerGrid grid_;
    int min_columns_ = 2;
    int cursor_row_ = 0;
    int cursor_col_ = 0;
    int sel_anchor_row_ = 0;
    int playhead_row_ = -1;
    int base_octave_ = 4;
    int edit_step_ = 1;
    uint8_t default_velocity_ = 100;

    // Toolbar widgets
    QLabel* title_label_ = nullptr;
    QSpinBox* oct_spin_ = nullptr;
    QSpinBox* step_spin_ = nullptr;
    QSpinBox* vel_spin_ = nullptr;

    QScrollArea* scroll_area_ = nullptr;
    TrackerGridCanvas* canvas_ = nullptr;
};

}  // namespace midiseq::gui
