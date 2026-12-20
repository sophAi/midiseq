#pragma once

#include "midiseq/Song.hpp"
#include "midiseq/Types.hpp"

#include <QWidget>
#include <cstdint>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QScrollArea;
class QUndoStack;

namespace midiseq::gui {

class PianoRollCanvas;
class VelocityLaneCanvas;

// Custom QPainter-based Piano Roll MDI Editor with:
// - Left piano keyboard / GM Drum Map gutter
// - Scale highlighting, sibling Ghost Notes, and Algorithmic Rendered overlay
// - Click/drag note create, move, resize, right-click delete
// - Horizontally synced Velocity editing lane
// - Shared QUndoStack cross-view synchronization
class PianoRollWidget : public QWidget {
    Q_OBJECT

public:
    using BlockEditedCallback = std::function<void(const QString&)>;

    explicit PianoRollWidget(Song& song,
                             QUndoStack* undo_stack,
                             BlockEditedCallback on_block_edited,
                             QWidget* parent = nullptr);

    void setContext(const QString& block_id, int step_idx = -1, int channel = -1);
    QString blockId() const noexcept { return block_id_; }
    void refreshFromBlock();
    void setPlayheadTick(Tick block_local_tick);

    // Programmatic editing helpers (shared by toolbar and automated tests).
    uint64_t addNoteProgrammatic(Tick start_tick,
                                 Tick duration_tick,
                                 uint8_t pitch,
                                 uint8_t velocity);
    bool deleteNoteProgrammatic(uint64_t note_id);
    void quantizeBlock();
    void transposeBlock(int semitones);
    void deleteSelectedNote();
    uint64_t selectedNoteId() const noexcept { return selected_note_id_; }

signals:
    void previewNoteRequested(uint8_t channel, uint8_t pitch, uint8_t velocity);

private:
    friend class PianoRollCanvas;
    friend class VelocityLaneCanvas;

    MidiBlock* currentBlock() noexcept;
    const MidiBlock* currentBlock() const noexcept;
    Tick snapGridTicks() const noexcept;
    Tick snapTick(Tick raw_tick) const noexcept;
    double pixelsPerTick() const noexcept;
    void commitEdit(MidiBlock before, const MidiBlock& after, const QString& description);
    void scrollToPitch(uint8_t pitch);
    void updateCanvasGeometry();

    Song& song_;
    QUndoStack* undo_stack_ = nullptr;
    BlockEditedCallback on_block_edited_;

    QString block_id_;
    int step_idx_ = -1;
    int channel_ = -1;
    Tick playhead_tick_ = -1;
    uint64_t selected_note_id_ = 0;

    // Toolbar controls
    QLabel* title_label_ = nullptr;
    QComboBox* snap_combo_ = nullptr;
    QComboBox* zoom_combo_ = nullptr;
    QCheckBox* scale_hl_check_ = nullptr;
    QCheckBox* ghost_check_ = nullptr;
    QCheckBox* alg_overlay_check_ = nullptr;

    // Scrollable custom canvases
    QScrollArea* note_scroll_ = nullptr;
    PianoRollCanvas* note_canvas_ = nullptr;
    QScrollArea* vel_scroll_ = nullptr;
    VelocityLaneCanvas* vel_canvas_ = nullptr;
};

}  // namespace midiseq::gui
