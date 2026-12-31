#pragma once

#include "midiseq/Song.hpp"
#include "midiseq/Types.hpp"

#include <QWidget>

namespace midiseq::gui {

enum class OverviewTarget : uint8_t {
    ClipTimeline = 0,
    GlobalAutomation = 1,
};

// Scheme B: Full-song interactive Minimap & Pos Overview strip.
// Displays 16-track mini clip blocks across the whole song length,
// read-only Global Volume & Tempo curve previews, the active loop range,
// the dual-target viewport rectangle (Clip Timeline or Global Automation),
// and the red Pos line (click outside viewport or click without dragging to seek Pos).
// Accepts Tab focus (never steals focus on mouse click) for keyboard box control.
class SongOverviewWidget : public QWidget {
    Q_OBJECT

public:
    explicit SongOverviewWidget(const Song& song, QWidget* parent = nullptr);

    void setViewportRange(Tick start_tick, Tick end_tick, Tick total_ticks);
    void setPlayheadTick(Tick tick);
    void setOverviewTarget(OverviewTarget target);
    OverviewTarget overviewTarget() const noexcept { return target_; }
    void setKeyboardPanStepTicks(Tick step_ticks) noexcept;
    Tick keyboardPanStepTicks() const noexcept { return kbd_pan_step_ticks_; }
    void setShowMarkerRegionFill(bool show);
    bool showMarkerRegionFill() const noexcept { return show_marker_region_fill_; }
    void refreshFromSong();

    bool handleKeyInput(int qt_key, Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    Tick totalTicks() const noexcept { return total_ticks_; }
    Tick viewportStartTick() const noexcept { return vis_start_tick_; }
    Tick viewportEndTick() const noexcept { return vis_end_tick_; }
    Tick playheadTick() const noexcept { return playhead_tick_; }

    int tickToX(Tick tick) const noexcept;
    Tick xToTick(int x) const noexcept;
    static int computeBarLabelStep(int total_bars, int pixel_width, int min_label_px) noexcept;

signals:
    void seekRequested(Tick raw_tick);
    void viewportPanRequested(Tick start_tick);
    void viewportRangeRequested(Tick start_tick, Tick end_tick);
    void keyboardPanRequested(Tick delta_ticks);
    void keyboardZoomLengthRequested(int delta_sign, bool coarse);

protected:
    bool event(QEvent* ev) override;
    void keyPressEvent(QKeyEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    enum class DragMode {
        None,
        PanPending,
        Pan,
        ResizeLeft,
        ResizeRight,
        Seek,
    };

    void updateHoverCursor(int x);

    const Song& song_;
    OverviewTarget target_ = OverviewTarget::ClipTimeline;
    Tick kbd_pan_step_ticks_ = 4 * kPPQ;
    Tick total_ticks_ = 16 * 4 * kPPQ;
    Tick vis_start_tick_ = 0;
    Tick vis_end_tick_ = 16 * 4 * kPPQ;
    Tick playhead_tick_ = 0;
    bool show_marker_region_fill_ = true;

    DragMode drag_mode_ = DragMode::None;
    int last_hover_bar_ = -1;
    int press_x_ = 0;
    Tick press_tick_ = 0;
    Tick drag_start_vis_ = 0;
    Tick drag_end_vis_ = 0;
};

}  // namespace midiseq::gui
