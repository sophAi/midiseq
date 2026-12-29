#pragma once

#include "PianoRollWidget.hpp"
#include "midiseq/Song.hpp"
#include "midiseq/Types.hpp"

#include <QWidget>

#include <cstdint>
#include <vector>

class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QUndoStack;

namespace midiseq::gui {

class GlobalAutomationCanvas;
struct GlobalAutomationSnapshot;

enum class GlobalAutoLane : uint8_t {
    Volume = 0,  // 0..100% (scaled per-channel CC11 or CC7) — Scheme B curve drawing
    Tempo = 1,   // Display 40..240 BPM (data clamped 20..400) — SVG-style vector node curve
};

// Expandable Global Volume (%) & Tempo (BPM) automation editor positioned
// directly below SongOverviewWidget.
// - Global Volume (%) uses Scheme B curve drawing (Linear/Exp/Log/S-Curve/Step/Free/Select).
// - Tempo (BPM) uses SVG-style vector nodes with curvature tension handles & split/step jumps.
class GlobalAutomationWidget : public QWidget {
    Q_OBJECT

public:
    explicit GlobalAutomationWidget(Song& song,
                                    QUndoStack* undo_stack,
                                    QWidget* parent = nullptr);

    void setSongTotalTicks(Tick total_ticks);
    Tick totalTicks() const noexcept { return total_ticks_; }
    void setPlayheadTick(Tick tick);
    void refreshFromSong();

    // Independent continuous viewport API (synced 1:1 with SongOverviewWidget red box when expanded)
    void setViewportRange(Tick start_tick, Tick end_tick);
    void panViewportTo(Tick start_tick);
    void panViewportBy(Tick delta_ticks);
    void adjustViewportLength(int delta_sign, bool coarse);
    void stepZoom(int delta);  // >0 zoom in, <0 zoom out, 0 reset full song
    Tick viewportStartTick() const noexcept { return vis_start_tick_; }
    Tick viewportEndTick() const noexcept { return vis_end_tick_; }

    // Lane & curve controls
    void setActiveLane(GlobalAutoLane lane);
    GlobalAutoLane activeLane() const noexcept { return lane_; }
    void setGlobalVolumeMode(GlobalVolumeMode mode);
    GlobalVolumeMode globalVolumeMode() const noexcept { return song_.global_volume_mode; }
    void setDrawMode(ControllerDrawMode mode);
    ControllerDrawMode drawMode() const noexcept { return draw_mode_; }
    void setResolutionTicks(Tick res_ticks);
    Tick resolutionTicks() const noexcept { return res_ticks_; }
    void setMinDelta(int delta);
    int minDelta() const noexcept;
    int volumeMinDelta() const noexcept { return vol_min_delta_; }
    int tempoMinDelta() const noexcept { return tempo_min_delta_; }
    void setCurveTension(double tension);
    double curveTension() const noexcept { return curve_tension_; }

    // Programmatic editing & selection API (Global Volume + Tempo events)
    void drawCurveProgrammatic(Tick start_tick,
                               double start_val,
                               Tick end_tick,
                               double end_val,
                               Tick step_ticks = 0);
    void clearActiveLane();
    void initUnsetTrackVolumes();
    void selectEventsInRange(Tick start_tick, Tick end_tick, double min_val, double max_val);
    const std::vector<Tick>& selectedEventTicks() const noexcept { return selected_ticks_; }
    void clearSelection();
    bool nudgeSelectedEvents(Tick delta_ticks, double delta_val);
    bool deleteSelectedEvents();

    // Programmatic SVG-style vector Tempo node API
    size_t addTempoNodeProgrammatic(Tick tick,
                                    double bpm,
                                    double tension = 0.0,
                                    bool step_hold = false,
                                    double out_bpm = -1.0);
    bool setTempoNodeTensionProgrammatic(size_t index, double tension);
    bool splitTempoNodeProgrammatic(size_t index, double new_out_bpm);
    bool toggleTempoNodeStepHoldProgrammatic(size_t index, bool hold);
    bool removeTempoNodeProgrammatic(size_t index);
    bool nudgeSelectedTempoNode(Tick delta_ticks, double delta_bpm);
    bool handleTempoKeyInput(int qt_key, Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    int selectedTempoNodeIndex() const noexcept { return selected_tempo_node_idx_; }
    bool isSelectedTempoSplitExit() const noexcept { return selected_tempo_split_exit_; }
    void setSelectedTempoNodeIndex(int index, bool split_exit = false);

    QWidget* canvasWidget() const noexcept;

signals:
    void automationChanged();
    void viewportRangeChanged(Tick start_tick, Tick end_tick, Tick total_ticks);

private:
    friend class GlobalAutomationCanvas;

    void buildUi();
    void updateControlsState();
    void updateCc7WarningLabel();
    void pruneSelection();
    void commitSongAutomationEdit(GlobalAutomationSnapshot before,
                                  const QString& description);
    void addTempoNodeAtPlayhead();
    void toggleSplitOnSelectedTempoNode();
    void toggleHoldOnSelectedTempoNode();
    void resetSelectedTempoSegmentLinear();
    void drawCurveInternal(Tick start_tick,
                           double start_val,
                           Tick end_tick,
                           double end_val,
                           Tick step_ticks,
                           ControllerDrawMode curve_mode,
                           double tension);
    void setReadout(const QString& text);
    bool hasUnsetActiveCc7Track() const noexcept;

    Song& song_;
    QUndoStack* undo_stack_ = nullptr;

    Tick total_ticks_ = 16 * 4 * kPPQ;
    Tick vis_start_tick_ = 0;
    Tick vis_end_tick_ = 16 * 4 * kPPQ;
    Tick playhead_tick_ = 0;

    GlobalAutoLane lane_ = GlobalAutoLane::Volume;
    ControllerDrawMode draw_mode_ = ControllerDrawMode::Linear;
    Tick res_ticks_ = kPPQ / 4;  // 1/16 default
    int vol_min_delta_ = 2;      // 2% default
    int tempo_min_delta_ = 1;    // 1 BPM default
    double curve_tension_ = 1.0;
    std::vector<Tick> selected_ticks_;
    int selected_tempo_node_idx_ = -1;
    bool selected_tempo_split_exit_ = false;

    // Toolbar widgets
    QComboBox* lane_combo_ = nullptr;
    QComboBox* vol_mode_combo_ = nullptr;
    QPushButton* init_vol_btn_ = nullptr;
    QLabel* cc7_warn_label_ = nullptr;
    QLabel* draw_label_ = nullptr;
    QComboBox* draw_combo_ = nullptr;
    QComboBox* res_combo_ = nullptr;
    QSpinBox* min_delta_spin_ = nullptr;
    QPushButton* tempo_add_node_btn_ = nullptr;
    QPushButton* tempo_split_btn_ = nullptr;
    QPushButton* tempo_hold_btn_ = nullptr;
    QPushButton* tempo_linear_btn_ = nullptr;
    QPushButton* clear_btn_ = nullptr;
    QLabel* readout_label_ = nullptr;
    GlobalAutomationCanvas* canvas_ = nullptr;
};

}  // namespace midiseq::gui
