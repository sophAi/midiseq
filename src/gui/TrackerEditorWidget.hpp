#pragma once

#include "midiseq/Song.hpp"
#include "midiseq/TrackerProjection.hpp"
#include "midiseq/Types.hpp"

#include <QFont>
#include <QWidget>
#include <cstdint>
#include <functional>
#include <vector>

class QLabel;
class QPushButton;
class QScrollArea;
class QSettings;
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
    QString titleText() const;
    void refreshFromBlock();
    void setPlayheadTick(Tick block_local_tick);
    int playheadRow() const noexcept { return playhead_row_; }
    void focusCanvas();
    QWidget* canvasWidget() const noexcept;

    // Keyboard & cursor API (shared by QKeyEvent handler and headless tests).
    bool handleKeyInput(int qt_key, Qt::KeyboardModifiers mods = Qt::NoModifier);
    void setCursor(int row, int col, bool extend_selection = false);
    void setCursorFromTick(Tick block_local_tick);
    int cursorRow() const noexcept { return cursor_row_; }
    int cursorCol() const noexcept { return cursor_col_; }
    int rowCount() const noexcept { return grid_.num_rows; }
    int columnCount() const noexcept { return grid_.num_columns; }
    static constexpr int kMinFontPx = 10;
    static constexpr int kMaxFontPx = 22;
    static constexpr int kDefaultFontPx = 13;
    int fontSizePx() const noexcept { return font_px_; }
    int rowHeightPx() const noexcept { return row_height_; }
    int colWidthPx() const noexcept { return col_width_; }
    void setFontSettingsKey(const QString& key);
    QString fontSettingsKey() const noexcept { return font_settings_key_; }
    void setFontSizePx(int px, bool persist = false);
    void resetFontSize(bool persist = false);
    void saveFontSize(QSettings& settings) const;
    void loadFontSize(QSettings& settings);
    bool hasRangeSelection() const noexcept;
    bool isLockedTransformMode() const noexcept { return lock_mode_; }
    const std::vector<uint64_t>& lockedNoteIds() const noexcept { return locked_note_ids_; }
    void clearRangeSelection();
    void setRangeSelection(int anchor_row, int anchor_col, int cursor_row, int cursor_col);
    int selectionStartRow() const noexcept;
    int selectionEndRow() const noexcept;
    int selectionStartCol() const noexcept;
    int selectionEndCol() const noexcept;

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

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    friend class TrackerGridCanvas;

    MidiBlock* currentBlock() noexcept;
    const MidiBlock* currentBlock() const noexcept;
    void commitEdit(MidiBlock before, const MidiBlock& after, const QString& description);
    void ensureCursorVisible();
    void updateCanvasGeometry();
    void applyFontSize();
    std::vector<uint64_t> collectNoteIdsInSelection() const;
    bool isNoteLocked(uint64_t note_id) const noexcept;
    void commitLockedTransform();
    void cancelLockedTransform();
    void clearSelectionRange();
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
    int sel_anchor_col_ = 0;
    bool has_range_sel_ = false;
    bool lock_mode_ = false;
    bool lock_dirty_ = false;
    MidiBlock lock_before_;
    std::vector<uint64_t> locked_note_ids_;
    int playhead_row_ = -1;
    int base_octave_ = 4;
    int edit_step_ = 1;
    uint8_t default_velocity_ = 100;

    // Toolbar widgets
    int font_px_ = kDefaultFontPx;
    QFont mono_font_;
    int row_height_ = 20;
    int header_height_ = 24;
    int row_num_width_ = 44;
    int col_width_ = 112;
    QString font_settings_key_ = QStringLiteral("ui/tracker_font_px");
    QLabel* title_label_ = nullptr;
    QSpinBox* oct_spin_ = nullptr;
    QSpinBox* step_spin_ = nullptr;
    QSpinBox* vel_spin_ = nullptr;
    QPushButton* font_dec_btn_ = nullptr;
    QPushButton* font_inc_btn_ = nullptr;

    QScrollArea* scroll_area_ = nullptr;
    TrackerGridCanvas* canvas_ = nullptr;
};

}  // namespace midiseq::gui
