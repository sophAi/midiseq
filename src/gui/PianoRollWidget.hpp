#pragma once

#include "midiseq/Song.hpp"
#include "midiseq/Types.hpp"

#include <QWidget>
#include <cstdint>
#include <functional>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QScrollArea;
class QSettings;
class QSpinBox;
class QUndoStack;

namespace midiseq::gui {

class PianoRollCanvas;
class ControllerLaneCanvas;

enum class ControllerLaneMode : uint8_t {
    Velocity = 0,
    PitchBend,
    ControlChange,
};

enum class ControllerDrawMode : uint8_t {
    Freehand = 0,
    Linear,
    ExpEaseIn,
    LogFastApproach,
    SCurve,
    StepHold,
    Select
};

// Custom QPainter-based Piano Roll MDI Editor with:
// - Left piano keyboard / GM Drum Map gutter
// - Scale highlighting, sibling Ghost Notes, and Algorithmic Rendered overlay
// - Click/drag note create, move, resize, right-click delete
// - Horizontally synced switchable Velocity / Pitch Bend / CC lane
// - Shared QUndoStack cross-view synchronization
class PianoRollWidget : public QWidget {
    Q_OBJECT

public:
    using BlockEditedCallback = std::function<void(const QString&)>;

    explicit PianoRollWidget(Song& song,
                             QUndoStack* undo_stack,
                             BlockEditedCallback on_block_edited,
                             QWidget* parent = nullptr,
                             bool split_lane_toolbar = false);
    bool hasSplitLaneToolbar() const noexcept { return split_lane_toolbar_; }

    void setContext(const QString& block_id, int step_idx = -1, int channel = -1);
    void setClipContext(uint64_t clip_id);
    uint64_t clipId() const noexcept { return clip_id_; }
    Tick clipStartTick() const noexcept { return clip_start_tick_; }
    QString blockId() const noexcept { return block_id_; }
    QString titleText() const;
    void refreshFromBlock();
    void updateCanvasGeometry();
    void setPlayheadTick(Tick block_local_tick);
    Tick playheadTick() const noexcept { return playhead_tick_; }
    void setStepCursorTick(Tick tick);
    Tick stepCursorTick() const noexcept { return step_cursor_tick_; }
    void setSnapGridTicks(Tick ticks);
    Tick snapGridTicks() const noexcept;
    static constexpr double kDefaultZoomPpt = 0.08;
    int zoomLevelCount() const noexcept;
    double pixelsPerTick() const noexcept;
    void setZoomSettingsKey(const QString& key);
    QString zoomSettingsKey() const noexcept { return zoom_settings_key_; }
    void setZoomPixelsPerTick(double ppt, bool persist = false);
    void stepZoom(int delta, bool persist = false);
    void resetZoom(bool persist = false);
    void saveZoomSetting(QSettings& settings) const;
    void loadZoomSetting(QSettings& settings);

    // Remember last edited or Ctrl+C-captured note duration when drawing with mouse
    static bool rememberLastNoteLength();
    static void setRememberLastNoteLength(bool enabled, bool persist = true);
    static Tick rememberedNoteDurationTicks() noexcept;
    static void setRememberedNoteDurationTicks(Tick ticks) noexcept;
    static void resetRememberedNoteDuration() noexcept;
    bool captureSelectedNoteDuration();

    // Maximize / Restore toggle for parent layouts (TrackTimeline / BlockStudio / standalone).
    void setMaximized(bool maximized);
    bool isMaximized() const noexcept;
    void focusCanvas();
    QWidget* canvasWidget() const noexcept;

    // Control whether overlapping cross-channel Ghost notes are allowed (disabled in Melody view).
    void setGhostNotesAllowed(bool allowed);
    bool ghostNotesAllowed() const noexcept { return ghost_notes_allowed_; }

    // Programmatic editing helpers (shared by toolbar and automated tests).
    uint64_t addNoteProgrammatic(Tick start_tick,
                                 Tick duration_tick,
                                 uint8_t pitch,
                                 uint8_t velocity);
    bool resizeNoteProgrammatic(uint64_t note_id, Tick new_duration_tick);
    bool deleteNoteProgrammatic(uint64_t note_id);
    uint64_t selectedNoteId() const noexcept { return selected_note_id_; }
    bool hasRangeSelection() const noexcept { return has_range_sel_; }
    const std::vector<uint64_t>& selectedNoteIds() const noexcept { return selected_note_ids_; }
    void clearRangeSelection();
    void setRangeSelection(Tick anchor_tick, int anchor_pitch, Tick cursor_tick, int cursor_pitch);

    // Full-keyboard grid cursor & dual-mode editing API
    static int qwertyKeyToSemitoneOffset(int qt_key) noexcept;
    void setBaseOctave(int oct);
    int baseOctave() const noexcept { return base_octave_; }
    void setFollowNoteOnInput(bool follow);
    bool followNoteOnInput() const noexcept { return follow_note_on_input_; }
    void followEnteredNote(Tick tick, uint8_t pitch);
    Tick cursorTick() const noexcept { return cursor_tick_; }
    int cursorPitch() const noexcept { return cursor_pitch_; }
    bool isNoteEditMode() const noexcept { return note_edit_mode_; }
    QString lengthInputBuffer() const noexcept { return len_num_buf_; }
    bool isMouseNoteSelected() const noexcept { return mouse_note_selected_; }
    void setKeyboardCursor(Tick tick, int pitch);
    bool adjustBlockLengthBars(int delta_bars);
    bool handleKeyInput(int qt_key, Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    // Controller lane API (Velocity / Pitch Bend / CC 0..127).
    static double evalControllerCurve(ControllerDrawMode mode, double u, double tension) noexcept;
    static double defaultTensionForCurve(ControllerDrawMode mode) noexcept;
    void setControllerLaneMode(ControllerLaneMode mode, uint8_t cc_number = 1);
    void selectCcLane(uint8_t cc_number);
    ControllerLaneMode controllerLaneMode() const noexcept { return lane_mode_; }
    uint8_t activeCcNumber() const noexcept;
    bool isBoundDummyCc(uint8_t cc_number) const noexcept;
    int activeCcMaxValue() const noexcept;
    QString activeCcValueLabel(uint8_t cc_val) const;
    void setControllerDrawMode(ControllerDrawMode mode);
    ControllerDrawMode controllerDrawMode() const noexcept { return draw_mode_; }
    void setControllerLaneResolution(Tick res_ticks);
    Tick controllerLaneResolution() const noexcept { return lane_res_ticks_; }
    Tick effectiveControllerStepTicks() const noexcept;
    void setControllerMinDelta(int delta);
    int controllerMinDelta() const noexcept;
    int ccMinDelta() const noexcept { return cc_min_delta_; }
    int pbMinDelta() const noexcept { return pb_min_delta_; }
    void setControllerCurveTension(double tension);
    double controllerCurveTension() const noexcept { return curve_tension_; }
    void selectControllerEventsInRange(Tick start_tick, Tick end_tick, int min_val, int max_val);
    const std::vector<Tick>& selectedControllerEventTicks() const noexcept { return selected_lane_ticks_; }
    void clearControllerSelection();
    bool nudgeSelectedControllerEvents(Tick delta_ticks, int delta_value);
    bool deleteSelectedControllerEvents();
    QWidget* controllerLaneCanvasWidget() const noexcept;
    void drawControllerRampProgrammatic(Tick start_tick,
                                        int start_val,
                                        Tick end_tick,
                                        int end_val,
                                        Tick step_ticks = 0);
    void clearActiveControllerLane();

signals:
    void previewNoteRequested(uint8_t channel, uint8_t pitch, uint8_t velocity);
    void seekRequested(Tick song_tick);
    void maximizeToggled(bool maximized);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    friend class PianoRollCanvas;
    friend class ControllerLaneCanvas;

    MidiBlock* currentBlock() noexcept;
    const MidiBlock* currentBlock() const noexcept;
    Tick snapTick(Tick raw_tick) const noexcept;
    Tick snapTickNearest(Tick raw_tick) const noexcept;
    Tick keyboardStepTicks() const noexcept;
    uint64_t findNoteAtCell(Tick tick, int pitch) const noexcept;
    uint64_t findNoteStartingAtCell(Tick tick, int pitch) const noexcept;
    void scrollToNote(Tick tick, uint8_t pitch);
    bool rangeBounds(Tick& lo_tick, Tick& hi_tick_excl, int& lo_pitch, int& hi_pitch) const noexcept;
    std::vector<uint64_t> findNotesInRange() const;
    bool isNoteSelected(uint64_t note_id) const noexcept;
    void ensureCursorVisible();
    bool commitLengthInputBuffer(bool keep_mouse_selected = false);
    void commitKeyboardNoteEdit();
    void cancelKeyboardNoteEdit();
    void updateKeyboardReadout();
    bool adjustLaneValuesForNotes(MidiBlock& target_blk,
                                  const std::vector<uint64_t>& note_ids,
                                  int dir,
                                  bool fine,
                                  uint8_t fallback_ch,
                                  QString* readout_out = nullptr) const;
    void commitEdit(MidiBlock before,
                    const MidiBlock& after,
                    const QString& description,
                    int merge_id = -1,
                    uint64_t merge_key = 0);
    void scrollToPitch(uint8_t pitch);
    void syncLaneViewportMargin();
    void updateLaneBadges();
    void updateLaneControlsState();
    void pruneControllerSelection();
    void drawControllerCurveInternal(Tick start_tick,
                                     int start_val,
                                     Tick end_tick,
                                     int end_val,
                                     Tick step_ticks,
                                     ControllerDrawMode curve_mode,
                                     double tension);
    void setLaneReadout(const QString& text);
    void onLaneComboChanged(int index);
    void ensureAlgCache() const;
    void ensureGhostCache() const;
    void invalidateOverlayCaches() const noexcept;

    Song& song_;
    QUndoStack* undo_stack_ = nullptr;
    BlockEditedCallback on_block_edited_;

    QString block_id_;
    uint64_t clip_id_ = 0;
    Tick clip_start_tick_ = 0;
    int step_idx_ = -1;
    int channel_ = -1;
    Tick playhead_tick_ = -1;
    Tick step_cursor_tick_ = -1;
    uint64_t selected_note_id_ = 0;
    std::vector<uint64_t> selected_note_ids_;
    bool has_range_sel_ = false;
    Tick sel_anchor_tick_ = 0;
    int sel_anchor_pitch_ = 60;
    Tick cursor_tick_ = 0;
    int cursor_pitch_ = 60;
    int base_octave_ = 4;
    bool follow_note_on_input_ = true;
    bool note_edit_mode_ = false;
    bool kbd_edit_dirty_ = false;
    QString len_num_buf_;
    bool mouse_note_selected_ = false;
    MidiBlock kbd_edit_before_;
    ControllerLaneMode lane_mode_ = ControllerLaneMode::Velocity;
    ControllerDrawMode draw_mode_ = ControllerDrawMode::Linear;
    Tick lane_res_ticks_ = kPPQ / 4;  // 1/16 default
    int cc_min_delta_ = 2;
    int pb_min_delta_ = 32;
    double curve_tension_ = 1.0;
    std::vector<Tick> selected_lane_ticks_;
    uint8_t custom_cc_number_ = 16;
    bool ghost_notes_allowed_ = true;
    bool split_lane_toolbar_ = false;
    QString zoom_settings_key_ = QStringLiteral("ui/piano_roll_zoom_ppt");

    struct CachedGhostNote {
        Tick start = 0;
        Tick end = 0;
        uint8_t pitch = 60;
    };
    mutable std::vector<NoteEvent> cached_alg_notes_;
    mutable std::vector<CachedGhostNote> cached_ghost_notes_;
    mutable bool alg_cache_dirty_ = true;
    mutable bool ghost_cache_dirty_ = true;
    mutable uint8_t cached_key_ = 0;
    mutable ScaleType cached_scale_ = ScaleType::Major;
    mutable double cached_bpm_ = 120.0;

    // Toolbar controls
    QLabel* title_label_ = nullptr;
    QComboBox* snap_combo_ = nullptr;
    QComboBox* zoom_combo_ = nullptr;
    QCheckBox* scale_hl_check_ = nullptr;
    QCheckBox* ghost_check_ = nullptr;
    QCheckBox* alg_overlay_check_ = nullptr;
    QSpinBox* oct_spin_ = nullptr;
    QCheckBox* follow_note_check_ = nullptr;
    QPushButton* max_btn_ = nullptr;

    // Bottom controller lane controls
    QComboBox* lane_combo_ = nullptr;
    QSpinBox* custom_cc_spin_ = nullptr;
    QComboBox* draw_mode_combo_ = nullptr;
    QComboBox* lane_res_combo_ = nullptr;
    QSpinBox* min_delta_spin_ = nullptr;
    QPushButton* center_zero_btn_ = nullptr;
    QPushButton* clear_lane_btn_ = nullptr;
    QLabel* lane_readout_label_ = nullptr;

    // Scrollable custom canvases
    QScrollArea* note_scroll_ = nullptr;
    PianoRollCanvas* note_canvas_ = nullptr;
    QScrollArea* lane_scroll_ = nullptr;
    ControllerLaneCanvas* lane_canvas_ = nullptr;
};

}  // namespace midiseq::gui
