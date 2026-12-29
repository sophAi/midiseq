#include "GlobalAutomationWidget.hpp"

#include "UiThemeManager.hpp"
#include "UndoCommands.hpp"

#include <QColor>
#include <QComboBox>
#include <QFont>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPolygon>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <utility>

namespace midiseq::gui {

namespace {

constexpr Tick kBarTicks = 4 * kPPQ;
constexpr Tick kMinSpanTicks = kBarTicks;
constexpr int kGutterWidth = 58;
constexpr int kCanvasHeight = 86;
constexpr double kTempoMinDisplay = 40.0;
constexpr double kTempoMaxDisplay = 240.0;

QString formatBarBeatShort(Tick tick) {
    const Tick safe = std::max<Tick>(0, tick);
    const int bar = static_cast<int>(safe / kBarTicks) + 1;
    const int beat = static_cast<int>((safe % kBarTicks) / kPPQ) + 1;
    return QStringLiteral("Bar %1.%2").arg(bar).arg(beat);
}

QString formatExactPos(Tick tick) {
    return QString::fromStdString(formatBarBeatTick(std::max<Tick>(0, tick)));
}

double tensionFromMidpointBpm(double start_bpm, double end_bpm, double drag_bpm) noexcept {
    const double delta = end_bpm - start_bpm;
    if (std::fabs(delta) < 0.05) {
        return 0.0;
    }
    const double f = std::clamp((drag_bpm - start_bpm) / delta, 0.08, 0.92);
    const double p = std::log(f) / std::log(0.5);
    if (p <= 0.0) {
        return 0.0;
    }
    return std::clamp(-std::log(p) / 2.2, -1.0, 1.0);
}

}  // namespace

class GlobalAutomationCanvas : public QWidget {
public:
    explicit GlobalAutomationCanvas(GlobalAutomationWidget* owner, QWidget* parent = nullptr)
        : QWidget(parent), owner_(owner) {
        setMinimumHeight(kCanvasHeight);
        setMaximumHeight(kCanvasHeight);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), QColor(24, 28, 34));

        const int w = width();
        const int h = height();
        const auto lane = owner_->activeLane();
        const bool is_vol = (lane == GlobalAutoLane::Volume);
        const QColor accent = UiThemeManager::instance().focusAccentColor();

        // Left gutter
        p.fillRect(0, 0, kGutterWidth, h, QColor(20, 23, 28));
        QFont f = p.font();
        f.setPointSize(7);
        f.setBold(true);
        p.setFont(f);
        p.setPen(is_vol ? QColor(56, 217, 169) : QColor(255, 183, 77));
        p.drawText(4, h / 2 + 3, is_vol ? QStringLiteral("Vol%") : QStringLiteral("BPM"));

        QFont sf = p.font();
        sf.setPointSize(6);
        sf.setBold(false);
        p.setFont(sf);
        p.setPen(QColor(140, 150, 165));
        if (is_vol) {
            p.drawText(26, 10, QStringLiteral("100%"));
            p.drawText(30, h / 2 + 3, QStringLiteral("50%"));
            p.drawText(34, h - 4, QStringLiteral("0%"));
        } else {
            p.drawText(32, 10, QStringLiteral("240"));
            p.drawText(32, h / 2 + 3, QStringLiteral("140"));
            p.drawText(38, h - 4, QStringLiteral("40"));
        }
        p.setPen(QColor(46, 52, 64));
        p.drawLine(kGutterWidth - 1, 0, kGutterWidth - 1, h);

        // Horizontal guides
        p.setPen(QColor(40, 46, 56));
        for (int pct : {25, 50, 75}) {
            const int gy = h - 4 - ((h - 8) * pct) / 100;
            p.drawLine(kGutterWidth, gy, w, gy);
        }

        // Bar lines across visible window
        const Tick vs = owner_->vis_start_tick_;
        const Tick ve = std::max<Tick>(vs + kMinSpanTicks, owner_->vis_end_tick_);
        const int plot_w = std::max(1, w - kGutterWidth);
        const int vis_bars = std::max(1, static_cast<int>((ve - vs + kBarTicks - 1) / kBarTicks));
        int step_bars = 1;
        while (step_bars * (plot_w / std::max(1, vis_bars)) < 36 && step_bars < vis_bars) {
            step_bars *= 2;
        }
        const Tick first_bar = (vs / kBarTicks) * kBarTicks;
        for (Tick bt = first_bar; bt <= ve; bt += static_cast<Tick>(step_bars) * kBarTicks) {
            if (bt < vs) continue;
            const int x = tickToX(bt);
            p.setPen(QColor(48, 55, 68));
            p.drawLine(x, 0, x, h);
            p.setPen(QColor(112, 124, 142));
            p.drawText(x + 3, 10, QString::number(bt / kBarTicks + 1));
        }

        // Clip curve drawing to plot area
        p.save();
        p.setClipRect(kGutterWidth, 0, plot_w, h);

        if (is_vol) {
            paintVolumeLane(p, w, h, accent);
        } else {
            paintTempoVectorLane(p, w, h, accent);
        }

        p.restore();

        // Playhead
        if (owner_->playhead_tick_ >= vs && owner_->playhead_tick_ <= ve) {
            const int px = tickToX(owner_->playhead_tick_);
            p.setPen(QPen(QColor(255, 23, 68), 2));
            p.drawLine(px, 0, px, h);
        }
    }

    bool event(QEvent* ev) override {
        if (ev->type() == QEvent::ShortcutOverride) {
            const bool has_vol_sel = (owner_->activeLane() == GlobalAutoLane::Volume &&
                                      !owner_->selected_ticks_.empty());
            const bool has_tempo_sel = (owner_->activeLane() == GlobalAutoLane::Tempo &&
                                        owner_->selected_tempo_node_idx_ >= 0);
            if (has_vol_sel || has_tempo_sel) {
                auto* ke = static_cast<QKeyEvent*>(ev);
                const bool ctrl = (ke->modifiers() & Qt::ControlModifier) != 0;
                const bool alt = (ke->modifiers() & Qt::AltModifier) != 0;
                const bool keypad = (ke->modifiers() & Qt::KeypadModifier) != 0;
                const int k = ke->key();
                const bool tempo_only = has_tempo_sel && (k == Qt::Key_S || k == Qt::Key_H);
                const bool is_kp_arrow =
                    keypad && (k == Qt::Key_4 || k == Qt::Key_6 || k == Qt::Key_8 || k == Qt::Key_2);
                if (!ctrl && !alt &&
                    (tempo_only || is_kp_arrow ||
                     k == Qt::Key_Left || k == Qt::Key_Right ||
                     k == Qt::Key_Up || k == Qt::Key_Down ||
                     k == Qt::Key_Delete || k == Qt::Key_Backspace ||
                     k == Qt::Key_Escape)) {
                    ke->accept();
                    return true;
                }
            }
        }
        return QWidget::event(ev);
    }

    void keyPressEvent(QKeyEvent* ev) override {
        if (owner_->activeLane() == GlobalAutoLane::Tempo) {
            if (owner_->handleTempoKeyInput(ev->key(), ev->modifiers())) {
                ev->accept();
                return;
            }
            QWidget::keyPressEvent(ev);
            return;
        }

        const bool ctrl = (ev->modifiers() & Qt::ControlModifier) != 0;
        const bool alt = (ev->modifiers() & Qt::AltModifier) != 0;
        const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
        if (ctrl || alt) {
            QWidget::keyPressEvent(ev);
            return;
        }

        // Global Volume lane keyboard navigation
        if (owner_->selected_ticks_.empty()) {
            QWidget::keyPressEvent(ev);
            return;
        }
        const Tick tstep = shift ? std::max<Tick>(15, owner_->resolutionTicks()) : 30;
        const double vstep = shift ? 5.0 : 1.0;
        switch (ev->key()) {
            case Qt::Key_Left:
                owner_->nudgeSelectedEvents(-tstep, 0.0);
                ev->accept();
                return;
            case Qt::Key_Right:
                owner_->nudgeSelectedEvents(tstep, 0.0);
                ev->accept();
                return;
            case Qt::Key_Up:
                owner_->nudgeSelectedEvents(0, vstep);
                ev->accept();
                return;
            case Qt::Key_Down:
                owner_->nudgeSelectedEvents(0, -vstep);
                ev->accept();
                return;
            case Qt::Key_Delete:
            case Qt::Key_Backspace:
                owner_->deleteSelectedEvents();
                ev->accept();
                return;
            case Qt::Key_Escape:
                owner_->clearSelection();
                ev->accept();
                return;
            default:
                break;
        }
        QWidget::keyPressEvent(ev);
    }

    void wheelEvent(QWheelEvent* ev) override {
        const int dy = ev->angleDelta().y();
        if (dy == 0) {
            QWidget::wheelEvent(ev);
            return;
        }
        if (owner_->activeLane() == GlobalAutoLane::Volume && drag_mode_ == DragMode::Ramp) {
            const double step = (dy > 0) ? 0.25 : -0.25;
            drag_tension_ = std::clamp(drag_tension_ + step, 0.25, 5.0);
            owner_->curve_tension_ = drag_tension_;
            updateReadout(ramp_v2_, drag_tension_);
            update();
            ev->accept();
            return;
        }
        if (ev->modifiers() & Qt::ControlModifier) {
            const Tick anchor = xToTick(static_cast<int>(std::llround(ev->position().x())));
            const Tick cur_span = std::max<Tick>(kMinSpanTicks, owner_->vis_end_tick_ - owner_->vis_start_tick_);
            const double factor = (dy > 0) ? 0.75 : 1.33;
            const Tick new_span = std::clamp<Tick>(
                static_cast<Tick>(std::llround(static_cast<double>(cur_span) * factor)),
                kMinSpanTicks, std::max<Tick>(kMinSpanTicks, owner_->total_ticks_));
            const double ratio = (cur_span > 0)
                                     ? static_cast<double>(anchor - owner_->vis_start_tick_) /
                                           static_cast<double>(cur_span)
                                     : 0.5;
            const Tick ns = std::clamp<Tick>(
                anchor - static_cast<Tick>(std::llround(ratio * static_cast<double>(new_span))),
                0, std::max<Tick>(0, owner_->total_ticks_ - new_span));
            owner_->setViewportRange(ns, ns + new_span);
            ev->accept();
            return;
        }
        QWidget::wheelEvent(ev);
    }

    void mouseDoubleClickEvent(QMouseEvent* ev) override {
        if (owner_->activeLane() != GlobalAutoLane::Tempo || ev->button() != Qt::LeftButton) {
            QWidget::mouseDoubleClickEvent(ev);
            return;
        }
        const int mx = static_cast<int>(std::llround(ev->position().x()));
        const int my = static_cast<int>(std::llround(ev->position().y()));
        if (mx < kGutterWidth) {
            return;
        }
        // Double-click midpoint tension handle resets segment to Linear
        int seg_idx = -1;
        if (hitTestTempoTensionHandle(mx, my, seg_idx)) {
            owner_->setTempoNodeTensionProgrammatic(static_cast<size_t>(seg_idx), 0.0);
            owner_->setReadout(QStringLiteral("Segment: Linear"));
            ev->accept();
            return;
        }
        const bool alt = (ev->modifiers() & Qt::AltModifier) != 0;
        const Tick raw_t = clampTick(xToTick(mx));
        const Tick t = alt ? raw_t : snapTick(raw_t);
        const double click_bpm = yToValue(my, GlobalAutoLane::Tempo);
        const double curve_bpm = owner_->song_.evaluateTempoAtTick(t);
        const double final_bpm = (std::abs(valueToY(curve_bpm, GlobalAutoLane::Tempo) - my) <= 7)
                                     ? curve_bpm
                                     : click_bpm;
        const size_t idx = owner_->addTempoNodeProgrammatic(t, final_bpm, 0.0, false, -1.0);
        owner_->setSelectedTempoNodeIndex(static_cast<int>(idx));
        owner_->setReadout(QStringLiteral("%1 | %2 BPM")
                               .arg(formatBarBeatShort(t))
                               .arg(final_bpm, 0, 'f', 1));
        ev->accept();
    }

    void mousePressEvent(QMouseEvent* ev) override {
        setFocus(Qt::MouseFocusReason);
        const int mx = static_cast<int>(std::llround(ev->position().x()));
        const int my = static_cast<int>(std::llround(ev->position().y()));
        if (mx < kGutterWidth) return;

        if (owner_->activeLane() == GlobalAutoLane::Tempo) {
            handleTempoMousePress(ev, mx, my);
            return;
        }

        const auto lane = owner_->activeLane();
        const Tick raw_tick = clampTick(xToTick(mx));
        const Tick snapped = snapTick(raw_tick);
        const double val = yToValue(my, lane);
        updateReadout(val);

        if (ev->button() == Qt::RightButton) {
            owner_->clearSelection();
            before_drag_ = GlobalAutomationSnapshot::capture(owner_->song_);
            drag_mode_ = DragMode::Erase;
            last_tick_ = raw_tick;
            eraseNear(raw_tick, raw_tick);
            update();
            return;
        }
        if (ev->button() != Qt::LeftButton) return;

        const bool ctrl = (ev->modifiers() & Qt::ControlModifier) != 0;
        const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
        const auto dmode = owner_->drawMode();

        if (ctrl || dmode == ControllerDrawMode::Select) {
            Tick hit_t = -1;
            if (hitTestVolume(mx, my, hit_t)) {
                if (!isTickSelected(hit_t)) {
                    owner_->selected_ticks_ = {hit_t};
                }
                startVolumeMove(raw_tick, val);
                update();
                return;
            }
            owner_->clearSelection();
            drag_mode_ = DragMode::Marquee;
            marquee_start_ = QPoint(mx, my);
            marquee_cur_ = marquee_start_;
            update();
            return;
        }

        owner_->clearSelection();
        if (dmode == ControllerDrawMode::Freehand && !shift) {
            before_drag_ = GlobalAutomationSnapshot::capture(owner_->song_);
            drag_mode_ = DragMode::Pencil;
            last_tick_ = snapped;
            last_val_ = val;
            writeVolumePoint(snapped, val);
            update();
            return;
        }

        drag_mode_ = DragMode::Ramp;
        active_curve_mode_ = (dmode == ControllerDrawMode::Freehand)
                                 ? ControllerDrawMode::Linear
                                 : dmode;
        drag_tension_ = (dmode == ControllerDrawMode::Freehand) ? 1.0 : owner_->curve_tension_;
        ramp_t1_ = snapped;
        ramp_v1_ = val;
        ramp_t2_ = snapped;
        ramp_v2_ = val;
        updateReadout(val, drag_tension_);
        update();
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        const auto lane = owner_->activeLane();
        const int mx = static_cast<int>(std::llround(ev->position().x()));
        const int my = static_cast<int>(std::llround(ev->position().y()));

        if (lane == GlobalAutoLane::Tempo) {
            handleTempoMouseMove(ev, mx, my);
            return;
        }

        const double val = yToValue(my, lane);
        if (drag_mode_ != DragMode::Ramp && drag_mode_ != DragMode::MoveSelection) {
            updateReadout(val);
        }
        if (drag_mode_ == DragMode::None) return;

        const Tick raw_tick = clampTick(xToTick(mx));
        const Tick snapped = snapTick(raw_tick);

        if (drag_mode_ == DragMode::Ramp) {
            ramp_t2_ = snapped;
            ramp_v2_ = val;
            updateReadout(val, drag_tension_);
            update();
        } else if (drag_mode_ == DragMode::Marquee) {
            marquee_cur_ = QPoint(mx, my);
            applyMarquee();
            update();
        } else if (drag_mode_ == DragMode::MoveSelection) {
            const Tick dt = raw_tick - drag_orig_tick_;
            const double dv = val - drag_orig_val_;
            if (dt != 0 || std::fabs(dv) >= 0.5) {
                drag_moved_ = true;
                applyVolumeMovePreview(dt, dv);
                update();
            }
        } else if (drag_mode_ == DragMode::Pencil) {
            const Tick step = std::max<Tick>(1, owner_->resolutionTicks());
            const int segs = std::max(1, static_cast<int>(std::llabs(snapped - last_tick_) / step));
            for (int i = 0; i <= segs; ++i) {
                const double a = static_cast<double>(i) / static_cast<double>(segs);
                const Tick t = static_cast<Tick>(std::llround(last_tick_ + a * static_cast<double>(snapped - last_tick_)));
                const double v = last_val_ + a * (val - last_val_);
                writeVolumePoint(t, v);
            }
            last_tick_ = snapped;
            last_val_ = val;
            update();
        } else if (drag_mode_ == DragMode::Erase) {
            eraseNear(last_tick_, raw_tick);
            last_tick_ = raw_tick;
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent*) override {
        if (drag_mode_ == DragMode::None) return;
        const DragMode finished = drag_mode_;
        drag_mode_ = DragMode::None;

        if (finished == DragMode::TempoNodeDrag ||
            finished == DragMode::TempoSplitExitDrag ||
            finished == DragMode::TempoTensionDrag) {
            if (drag_moved_) {
                QString desc = QStringLiteral("Move Tempo Node");
                if (finished == DragMode::TempoSplitExitDrag) {
                    desc = QStringLiteral("Adjust Tempo Jump BPM");
                } else if (finished == DragMode::TempoTensionDrag) {
                    desc = QStringLiteral("Adjust Tempo Curve Tension");
                }
                owner_->commitSongAutomationEdit(std::move(before_drag_), desc);
            }
            drag_moved_ = false;
            drag_tempo_idx_ = -1;
            update();
            return;
        }

        if (finished == DragMode::Ramp) {
            owner_->drawCurveInternal(ramp_t1_, ramp_v1_, ramp_t2_, ramp_v2_,
                                      owner_->resolutionTicks(), active_curve_mode_, drag_tension_);
        } else if (finished == DragMode::Pencil) {
            owner_->song_.thinGlobalVolumeEvents(owner_->vol_min_delta_);
            owner_->commitSongAutomationEdit(std::move(before_drag_), QStringLiteral("Draw Global Volume"));
        } else if (finished == DragMode::Erase) {
            owner_->commitSongAutomationEdit(std::move(before_drag_), QStringLiteral("Erase Global Volume"));
        } else if (finished == DragMode::Marquee) {
            applyMarquee();
        } else if (finished == DragMode::MoveSelection && drag_moved_) {
            owner_->commitSongAutomationEdit(std::move(before_drag_), QStringLiteral("Move Global Volume"));
        }
        update();
    }

private:
    enum class DragMode {
        None,
        Pencil,
        Ramp,
        Erase,
        Marquee,
        MoveSelection,
        TempoNodeDrag,
        TempoSplitExitDrag,
        TempoTensionDrag,
    };

    void paintVolumeLane(QPainter& p, int w, int h, const QColor& accent) {
        const Tick ve = std::max<Tick>(owner_->vis_start_tick_ + kMinSpanTicks, owner_->vis_end_tick_);
        const Tick end_bound = std::max(ve, owner_->total_ticks_);
        const QColor line_col(56, 217, 169);
        const QColor fill_col(56, 217, 169, 46);

        if (!owner_->selected_ticks_.empty()) {
            const int sx1 = tickToX(owner_->selected_ticks_.front()) - 3;
            const int sx2 = tickToX(owner_->selected_ticks_.back()) + 3;
            p.fillRect(std::max(kGutterWidth, sx1), 0, std::max(6, sx2 - sx1), h,
                       QColor(255, 213, 79, 28));
        }

        const auto& evs = owner_->song_.global_volume_events;
        for (size_t i = 0; i < evs.size(); ++i) {
            const int x1 = tickToX(evs[i].tick);
            const Tick nt = (i + 1 < evs.size()) ? evs[i + 1].tick : end_bound;
            const int x2 = std::max(x1 + 1, tickToX(nt));
            const int y = valueToY(static_cast<double>(evs[i].percent), GlobalAutoLane::Volume);
            const int cx1 = std::max(kGutterWidth, x1);
            const int cx2 = std::min(w, x2);
            if (cx2 > cx1) {
                p.fillRect(cx1, y, cx2 - cx1, std::max(0, h - 2 - y), fill_col);
                p.setPen(line_col);
                p.drawLine(cx1, y, cx2, y);
            }
            if (i + 1 < evs.size() && x2 >= kGutterWidth && x2 <= w) {
                p.setPen(line_col);
                p.drawLine(x2, y, x2, valueToY(static_cast<double>(evs[i + 1].percent), GlobalAutoLane::Volume));
            }
            if (x1 >= kGutterWidth - 2 && x1 <= w + 2) {
                drawVolumeHandle(p, x1, y, isTickSelected(evs[i].tick), line_col);
            }
        }

        if (drag_mode_ == DragMode::Ramp) {
            p.setPen(QPen(QColor(255, 224, 130), 2, Qt::DashLine));
            const bool rev = (ramp_t1_ > ramp_t2_);
            const Tick lo_t = rev ? ramp_t2_ : ramp_t1_;
            const Tick hi_t = rev ? ramp_t1_ : ramp_t2_;
            const double lo_v = rev ? ramp_v2_ : ramp_v1_;
            const double hi_v = rev ? ramp_v1_ : ramp_v2_;
            if (active_curve_mode_ == ControllerDrawMode::StepHold) {
                const int x1 = tickToX(ramp_t1_);
                const int y1 = valueToY(ramp_v1_, GlobalAutoLane::Volume);
                const int x2 = tickToX(ramp_t2_);
                const int y2 = valueToY(ramp_v2_, GlobalAutoLane::Volume);
                p.drawLine(x1, y1, x2, y1);
                p.drawLine(x2, y1, x2, y2);
            } else {
                constexpr int kSegs = 32;
                QPoint prev_pt(tickToX(lo_t), valueToY(lo_v, GlobalAutoLane::Volume));
                for (int i = 1; i <= kSegs; ++i) {
                    const double u = static_cast<double>(i) / static_cast<double>(kSegs);
                    const double fv = PianoRollWidget::evalControllerCurve(
                        active_curve_mode_, u, drag_tension_);
                    const Tick t = static_cast<Tick>(std::llround(lo_t + u * static_cast<double>(hi_t - lo_t)));
                    const double v = lo_v + fv * (hi_v - lo_v);
                    const QPoint pt(tickToX(t), valueToY(v, GlobalAutoLane::Volume));
                    p.drawLine(prev_pt, pt);
                    prev_pt = pt;
                }
            }
            p.setBrush(QColor(255, 224, 130));
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPoint(tickToX(ramp_t1_), valueToY(ramp_v1_, GlobalAutoLane::Volume)), 3, 3);
            p.drawEllipse(QPoint(tickToX(ramp_t2_), valueToY(ramp_v2_, GlobalAutoLane::Volume)), 3, 3);
        }

        if (drag_mode_ == DragMode::Marquee) {
            const QRect box = QRect(marquee_start_, marquee_cur_).normalized();
            QColor m_fill = accent;
            m_fill.setAlpha(45);
            p.fillRect(box, m_fill);
            p.setPen(QPen(accent, 1, Qt::DashLine));
            p.drawRect(box);
        }
    }

    void paintTempoVectorLane(QPainter& p, int w, int h, const QColor& accent) {
        const QColor line_col(255, 183, 77);
        const QColor fill_col(255, 183, 77, 36);
        const auto& nodes = owner_->song_.tempo_nodes;

        if (nodes.empty()) {
            // Legacy discrete tempo_events preview if present
            if (!owner_->song_.tempo_events.empty()) {
                const auto& evs = owner_->song_.tempo_events;
                const Tick end_bound = std::max(owner_->vis_end_tick_, owner_->total_ticks_);
                for (size_t i = 0; i < evs.size(); ++i) {
                    const int x1 = tickToX(evs[i].tick);
                    const Tick nt = (i + 1 < evs.size()) ? evs[i + 1].tick : end_bound;
                    const int x2 = std::max(x1 + 1, tickToX(nt));
                    const int y = valueToY(evs[i].bpm, GlobalAutoLane::Tempo);
                    p.fillRect(x1, y, x2 - x1, std::max(0, h - 2 - y), fill_col);
                    p.setPen(QPen(line_col, 2));
                    p.drawLine(x1, y, x2, y);
                    if (i + 1 < evs.size()) {
                        p.drawLine(x2, y, x2, valueToY(evs[i + 1].bpm, GlobalAutoLane::Tempo));
                    }
                }
                return;
            }
            // Baseline horizontal BPM straight line
            const int by = valueToY(owner_->song_.bpm, GlobalAutoLane::Tempo);
            p.fillRect(kGutterWidth, by, std::max(1, w - kGutterWidth), std::max(0, h - 2 - by), fill_col);
            p.setPen(QPen(line_col, 2));
            p.drawLine(kGutterWidth, by, w, by);

            QFont hf = p.font();
            hf.setPointSize(7);
            p.setFont(hf);
            p.setPen(QColor(190, 198, 212, 185));
            const int text_y = (by > 20) ? (by - 6) : (by + 14);
            p.drawText(kGutterWidth + 8, text_y,
                       QStringLiteral("Baseline %1 BPM — Double-click to add node | Right-click to Split/Jump")
                           .arg(owner_->song_.bpm, 0, 'f', 1));
            return;
        }

        const int bottom_y = h - 2;
        const int base_y = valueToY(owner_->song_.bpm, GlobalAutoLane::Tempo);

        // Baseline leading segment [0 .. first_node.tick]
        const int first_x = tickToX(nodes.front().tick);
        if (nodes.front().tick > 0 && first_x > kGutterWidth) {
            p.fillRect(kGutterWidth, base_y, first_x - kGutterWidth, std::max(0, bottom_y - base_y), fill_col);
            p.setPen(QPen(line_col, 2));
            p.drawLine(kGutterWidth, base_y, first_x, base_y);
            const int first_y = valueToY(nodes.front().bpm, GlobalAutoLane::Tempo);
            if (first_y != base_y) {
                p.setPen(QPen(line_col, 1.5, Qt::DashLine));
                p.drawLine(first_x, base_y, first_x, first_y);
            }
        }

        // Vector curve segments between nodes
        for (size_t i = 0; i + 1 < nodes.size(); ++i) {
            const auto& cur = nodes[i];
            const auto& nxt = nodes[i + 1];
            const double start_bpm = (cur.out_bpm >= 20.0) ? cur.out_bpm : cur.bpm;
            const double end_bpm = nxt.bpm;
            const int x1 = tickToX(cur.tick);
            const int y1 = valueToY(start_bpm, GlobalAutoLane::Tempo);
            const int x2 = tickToX(nxt.tick);
            const int y2 = valueToY(end_bpm, GlobalAutoLane::Tempo);

            if (cur.step_hold || nxt.tick <= cur.tick || std::fabs(end_bpm - start_bpm) < 0.05) {
                if (x2 > x1) {
                    p.fillRect(x1, y1, x2 - x1, std::max(0, bottom_y - y1), fill_col);
                }
                p.setPen(QPen(line_col, 2));
                p.drawLine(x1, y1, x2, y1);
                if (y1 != y2) {
                    p.setPen(QPen(line_col, 1.5, Qt::DashLine));
                    p.drawLine(x2, y1, x2, y2);
                }
            } else {
                constexpr int kSegs = 24;
                QPolygonF poly;
                poly.reserve(kSegs + 3);
                poly << QPointF(x1, bottom_y) << QPointF(x1, y1);
                QVector<QPointF> curve_pts;
                curve_pts.reserve(kSegs + 1);
                curve_pts << QPointF(x1, y1);
                for (int s = 1; s <= kSegs; ++s) {
                    const double u = static_cast<double>(s) / static_cast<double>(kSegs);
                    const double f = Song::evalTempoSegmentCurve(u, cur.curve_tension);
                    const Tick t = cur.tick + static_cast<Tick>(
                        std::llround(u * static_cast<double>(nxt.tick - cur.tick)));
                    const double b = start_bpm + f * (end_bpm - start_bpm);
                    const QPointF pt(tickToX(t), valueToY(b, GlobalAutoLane::Tempo));
                    poly << pt;
                    curve_pts << pt;
                }
                poly << QPointF(x2, bottom_y);
                p.setPen(Qt::NoPen);
                p.setBrush(fill_col);
                p.drawPolygon(poly);

                p.setPen(QPen(line_col, 2));
                p.drawPolyline(curve_pts);

                // Midpoint hollow diamond tension handle
                if (x2 - x1 >= 22) {
                    const QPoint mp = tempoTensionHandlePos(i);
                    const bool hot = (drag_mode_ == DragMode::TempoTensionDrag &&
                                      drag_tempo_idx_ == static_cast<int>(i)) ||
                                     (hover_tension_idx_ == static_cast<int>(i));
                    QPolygon diamond;
                    const int r = hot ? 5 : 4;
                    diamond << QPoint(mp.x(), mp.y() - r)
                            << QPoint(mp.x() + r, mp.y())
                            << QPoint(mp.x(), mp.y() + r)
                            << QPoint(mp.x() - r, mp.y());
                    p.setBrush(hot ? accent : QColor(24, 28, 34));
                    p.setPen(QPen(hot ? Qt::white : accent, 1.5));
                    p.drawPolygon(diamond);
                }
            }
        }

        // Trailing flat horizontal segment [last_node.tick .. end]
        const auto& last = nodes.back();
        const double last_out = (last.out_bpm >= 20.0) ? last.out_bpm : last.bpm;
        const int last_x = tickToX(last.tick);
        const int last_y = valueToY(last_out, GlobalAutoLane::Tempo);
        if (w > last_x) {
            p.fillRect(std::max(kGutterWidth, last_x), last_y,
                       std::max(0, w - std::max(kGutterWidth, last_x)),
                       std::max(0, bottom_y - last_y), fill_col);
            p.setPen(QPen(line_col, 2));
            p.drawLine(last_x, last_y, w, last_y);
        }

        // Draw node circles (continuous solid circle, or split vertical dashed line + entry/exit circles)
        for (size_t i = 0; i < nodes.size(); ++i) {
            const auto& n = nodes[i];
            const int x = tickToX(n.tick);
            const int y_in = valueToY(n.bpm, GlobalAutoLane::Tempo);
            const bool is_sel = (static_cast<int>(i) == owner_->selected_tempo_node_idx_);
            const bool is_split = (n.out_bpm >= 20.0);

            if (is_split) {
                const int y_out = valueToY(n.out_bpm, GlobalAutoLane::Tempo);
                const bool exit_active = is_sel && owner_->isSelectedTempoSplitExit();
                const bool entry_active = is_sel && !exit_active;
                p.setPen(QPen(is_sel ? accent : line_col, 2, Qt::DashLine));
                p.drawLine(x, y_in, x, y_out);

                // Entry handle (hollow circle)
                if (entry_active) {
                    p.setBrush(Qt::NoBrush);
                    p.setPen(QPen(accent, 2));
                    p.drawEllipse(QPoint(x, y_in), 8, 8);
                }
                p.setBrush(QColor(24, 28, 34));
                p.setPen(QPen(entry_active ? QColor(255, 224, 130) : (is_sel ? accent : line_col), 2));
                p.drawEllipse(QPoint(x, y_in), is_sel ? 6 : 5, is_sel ? 6 : 5);

                // Exit handle (solid circle)
                if (exit_active) {
                    p.setBrush(Qt::NoBrush);
                    p.setPen(QPen(accent, 2));
                    p.drawEllipse(QPoint(x, y_out), 8, 8);
                }
                p.setBrush(exit_active ? QColor(255, 224, 130) : line_col);
                p.setPen(QPen(exit_active ? Qt::white : QColor(24, 28, 34), 1.5));
                p.drawEllipse(QPoint(x, y_out), is_sel ? 6 : 5, is_sel ? 6 : 5);
            } else {
                if (is_sel) {
                    p.setBrush(Qt::NoBrush);
                    p.setPen(QPen(accent, 2));
                    p.drawEllipse(QPoint(x, y_in), 7, 7);
                }
                p.setBrush(is_sel ? QColor(255, 224, 130) : line_col);
                p.setPen(QPen(QColor(24, 28, 34), 1.5));
                p.drawEllipse(QPoint(x, y_in), 5, 5);
            }
        }
    }

    QPoint tempoTensionHandlePos(size_t seg_idx) const noexcept {
        const auto& nodes = owner_->song_.tempo_nodes;
        if (seg_idx + 1 >= nodes.size()) {
            return {};
        }
        const auto& cur = nodes[seg_idx];
        const auto& nxt = nodes[seg_idx + 1];
        const double start_bpm = (cur.out_bpm >= 20.0) ? cur.out_bpm : cur.bpm;
        const double mid_bpm = start_bpm + Song::evalTempoSegmentCurve(0.5, cur.curve_tension) * (nxt.bpm - start_bpm);
        const Tick mid_t = cur.tick + (nxt.tick - cur.tick) / 2;
        return {tickToX(mid_t), valueToY(mid_bpm, GlobalAutoLane::Tempo)};
    }

    bool hitTestTempoSplitExit(int mx, int my, int& out_idx) const noexcept {
        const auto& nodes = owner_->song_.tempo_nodes;
        for (size_t i = 0; i < nodes.size(); ++i) {
            if (nodes[i].out_bpm < 20.0) continue;
            const int dx = mx - tickToX(nodes[i].tick);
            const int dy = my - valueToY(nodes[i].out_bpm, GlobalAutoLane::Tempo);
            if (dx * dx + dy * dy <= 64) {
                out_idx = static_cast<int>(i);
                return true;
            }
        }
        return false;
    }

    bool hitTestTempoNode(int mx, int my, int& out_idx) const noexcept {
        const auto& nodes = owner_->song_.tempo_nodes;
        int best_d2 = 81;
        bool found = false;
        for (size_t i = 0; i < nodes.size(); ++i) {
            const int dx = mx - tickToX(nodes[i].tick);
            const int dy = my - valueToY(nodes[i].bpm, GlobalAutoLane::Tempo);
            const int d2 = dx * dx + dy * dy;
            if (d2 <= best_d2) {
                best_d2 = d2;
                out_idx = static_cast<int>(i);
                found = true;
            }
        }
        return found;
    }

    bool hitTestTempoTensionHandle(int mx, int my, int& out_seg_idx) const noexcept {
        const auto& nodes = owner_->song_.tempo_nodes;
        for (size_t i = 0; i + 1 < nodes.size(); ++i) {
            const auto& cur = nodes[i];
            const auto& nxt = nodes[i + 1];
            const double start_bpm = (cur.out_bpm >= 20.0) ? cur.out_bpm : cur.bpm;
            if (cur.step_hold || std::fabs(nxt.bpm - start_bpm) < 0.5) continue;
            if (tickToX(nxt.tick) - tickToX(cur.tick) < 22) continue;
            const QPoint mp = tempoTensionHandlePos(i);
            if (std::abs(mx - mp.x()) <= 7 && std::abs(my - mp.y()) <= 7) {
                out_seg_idx = static_cast<int>(i);
                return true;
            }
        }
        return false;
    }

    void handleTempoMousePress(QMouseEvent* ev, int mx, int my) {
        if (ev->button() == Qt::RightButton) {
            showTempoContextMenu(mx, my, ev->globalPosition().toPoint());
            return;
        }
        if (ev->button() != Qt::LeftButton) {
            return;
        }
        if (owner_->song_.tempo_nodes.empty() && !owner_->song_.tempo_events.empty()) {
            owner_->song_.promoteLegacyTempoEventsToNodes();
        }

        int hit_idx = -1;
        // Priority 1: Split exit handle
        if (hitTestTempoSplitExit(mx, my, hit_idx)) {
            owner_->setSelectedTempoNodeIndex(hit_idx, true);
            before_drag_ = GlobalAutomationSnapshot::capture(owner_->song_);
            drag_mode_ = DragMode::TempoSplitExitDrag;
            drag_tempo_idx_ = hit_idx;
            drag_moved_ = false;
            drag_orig_tick_ = owner_->song_.tempo_nodes[static_cast<size_t>(hit_idx)].tick;
            drag_orig_val_ = owner_->song_.tempo_nodes[static_cast<size_t>(hit_idx)].out_bpm;
            update();
            return;
        }
        // Priority 2: Node / entry handle
        if (hitTestTempoNode(mx, my, hit_idx)) {
            owner_->setSelectedTempoNodeIndex(hit_idx, false);
            before_drag_ = GlobalAutomationSnapshot::capture(owner_->song_);
            drag_mode_ = DragMode::TempoNodeDrag;
            drag_tempo_idx_ = hit_idx;
            drag_moved_ = false;
            drag_orig_tick_ = owner_->song_.tempo_nodes[static_cast<size_t>(hit_idx)].tick;
            drag_orig_val_ = owner_->song_.tempo_nodes[static_cast<size_t>(hit_idx)].bpm;
            drag_press_pos_ = QPoint(mx, my);
            update();
            return;
        }
        // Priority 3: Midpoint curvature tension handle
        if (hitTestTempoTensionHandle(mx, my, hit_idx)) {
            owner_->setSelectedTempoNodeIndex(hit_idx, false);
            before_drag_ = GlobalAutomationSnapshot::capture(owner_->song_);
            drag_mode_ = DragMode::TempoTensionDrag;
            drag_tempo_idx_ = hit_idx;
            drag_moved_ = false;
            update();
            return;
        }
        // Otherwise deselect
        owner_->setSelectedTempoNodeIndex(-1, false);
        update();
    }

    void handleTempoMouseMove(QMouseEvent* ev, int mx, int my) {
        if (drag_mode_ == DragMode::None) {
            int dummy = -1;
            int prev_hot = hover_tension_idx_;
            hover_tension_idx_ = hitTestTempoTensionHandle(mx, my, dummy) ? dummy : -1;
            if (hover_tension_idx_ != prev_hot) {
                update();
            }
            if (hitTestTempoSplitExit(mx, my, dummy) || hitTestTempoNode(mx, my, dummy)) {
                setCursor(Qt::SizeAllCursor);
            } else if (hover_tension_idx_ >= 0) {
                setCursor(Qt::SizeVerCursor);
            } else {
                setCursor(Qt::ArrowCursor);
            }
            const Tick t = clampTick(xToTick(mx));
            const double b = owner_->song_.evaluateTempoAtTick(t);
            owner_->setReadout(QStringLiteral("%1 | %2 BPM").arg(formatBarBeatShort(t)).arg(b, 0, 'f', 1));
            return;
        }

        if (drag_tempo_idx_ < 0 ||
            static_cast<size_t>(drag_tempo_idx_) >= owner_->song_.tempo_nodes.size()) {
            return;
        }
        const bool alt = (ev->modifiers() & Qt::AltModifier) != 0;
        const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
        auto& nodes = owner_->song_.tempo_nodes;
        const size_t si = static_cast<size_t>(drag_tempo_idx_);

        if (drag_mode_ == DragMode::TempoNodeDrag) {
            const Tick raw_t = clampTick(xToTick(mx));
            Tick nt = alt ? raw_t : snapTick(raw_t);
            double nb = std::clamp(yToValue(my, GlobalAutoLane::Tempo), 20.0, 400.0);
            if (shift) {
                if (std::abs(mx - drag_press_pos_.x()) >= std::abs(my - drag_press_pos_.y())) {
                    nb = drag_orig_val_;
                } else {
                    nt = drag_orig_tick_;
                }
            }
            const Tick min_t = (si > 0) ? (nodes[si - 1].tick + 1) : 0;
            const Tick max_t = (si + 1 < nodes.size())
                                   ? (nodes[si + 1].tick - 1)
                                   : std::max<Tick>(0, owner_->total_ticks_ - 1);
            nt = std::clamp<Tick>(nt, min_t, std::max(min_t, max_t));
            if (nt != nodes[si].tick || std::fabs(nb - nodes[si].bpm) >= 0.05) {
                nodes[si].tick = nt;
                nodes[si].bpm = nb;
                drag_moved_ = true;
                owner_->setReadout(QStringLiteral("%1 | %2 BPM")
                                       .arg(formatBarBeatShort(nt))
                                       .arg(nb, 0, 'f', 1));
                update();
            }
        } else if (drag_mode_ == DragMode::TempoSplitExitDrag) {
            const double nb = std::clamp(yToValue(my, GlobalAutoLane::Tempo), 20.0, 400.0);
            if (std::fabs(nb - nodes[si].out_bpm) >= 0.05) {
                nodes[si].out_bpm = nb;
                drag_moved_ = true;
                owner_->setReadout(QStringLiteral("%1 | Jump %2 BPM")
                                       .arg(formatBarBeatShort(nodes[si].tick))
                                       .arg(nb, 0, 'f', 1));
                update();
            }
        } else if (drag_mode_ == DragMode::TempoTensionDrag) {
            if (si + 1 >= nodes.size()) return;
            const double start_bpm = (nodes[si].out_bpm >= 20.0) ? nodes[si].out_bpm : nodes[si].bpm;
            const double end_bpm = nodes[si + 1].bpm;
            const double drag_bpm = yToValue(my, GlobalAutoLane::Tempo);
            const double tens = tensionFromMidpointBpm(start_bpm, end_bpm, drag_bpm);
            nodes[si].curve_tension = tens;
            drag_moved_ = true;
            owner_->setReadout(QStringLiteral("Curve: %1%2")
                                   .arg(tens >= 0.0 ? QStringLiteral("+") : QString())
                                   .arg(tens, 0, 'f', 2));
            update();
        }
    }

    void showTempoContextMenu(int mx, int my, const QPoint& global_pos) {
        QMenu menu(this);
        int hit_node = -1;
        const bool on_node = hitTestTempoNode(mx, my, hit_node) || hitTestTempoSplitExit(mx, my, hit_node);
        int hit_seg = -1;
        const bool on_seg = hitTestTempoTensionHandle(mx, my, hit_seg);
        if (on_node) {
            owner_->setSelectedTempoNodeIndex(hit_node);
        } else if (on_seg) {
            owner_->setSelectedTempoNodeIndex(hit_seg);
        }

        const Tick t = snapTick(clampTick(xToTick(mx)));
        const double b = std::clamp(yToValue(my, GlobalAutoLane::Tempo), 20.0, 400.0);

        auto* add_act = menu.addAction(QStringLiteral("Add Tempo Node Here"));
        QAction* split_act = nullptr;
        QAction* hold_act = nullptr;
        QAction* lin_act = nullptr;
        QAction* del_act = nullptr;

        if (on_node && static_cast<size_t>(hit_node) < owner_->song_.tempo_nodes.size()) {
            const auto& n = owner_->song_.tempo_nodes[static_cast<size_t>(hit_node)];
            split_act = menu.addAction(n.out_bpm >= 20.0
                                           ? QStringLiteral("Merge Split Node (S)")
                                           : QStringLiteral("Split / Jump BPM Here (S)"));
            hold_act = menu.addAction(QStringLiteral("Toggle Step Hold Segment (H)"));
            hold_act->setCheckable(true);
            hold_act->setChecked(n.step_hold);
            lin_act = menu.addAction(QStringLiteral("Reset Curve to Linear"));
            menu.addSeparator();
            del_act = menu.addAction(QStringLiteral("Delete Node (Del)"));
        } else {
            split_act = menu.addAction(QStringLiteral("Split / Jump BPM Here (S)"));
            if (on_seg) {
                hold_act = menu.addAction(QStringLiteral("Toggle Step Hold Segment (H)"));
                lin_act = menu.addAction(QStringLiteral("Reset Curve to Linear"));
            }
        }

        QAction* chosen = menu.exec(global_pos);
        if (!chosen) return;

        if (chosen == add_act) {
            owner_->addTempoNodeProgrammatic(t, b, 0.0, false, -1.0);
        } else if (chosen == split_act) {
            if (on_node) {
                owner_->toggleSplitOnSelectedTempoNode();
            } else {
                const double cur_b = owner_->song_.evaluateTempoAtTick(t);
                const double out_b = (std::fabs(b - cur_b) >= 1.0)
                                         ? b
                                         : std::clamp(cur_b + 10.0, kTempoMinDisplay, kTempoMaxDisplay);
                const size_t idx = owner_->addTempoNodeProgrammatic(t, cur_b, 0.0, false, out_b);
                owner_->setSelectedTempoNodeIndex(static_cast<int>(idx));
            }
        } else if (chosen == hold_act) {
            owner_->toggleHoldOnSelectedTempoNode();
        } else if (chosen == lin_act) {
            owner_->resetSelectedTempoSegmentLinear();
        } else if (chosen == del_act && on_node) {
            owner_->removeTempoNodeProgrammatic(static_cast<size_t>(hit_node));
        }
    }

    static void drawVolumeHandle(QPainter& p, int x, int y, bool sel, const QColor& col) {
        if (sel) {
            p.setBrush(QColor(255, 213, 79));
            p.setPen(QPen(Qt::white, 1));
            p.drawEllipse(QPoint(x, y), 4, 4);
        } else {
            p.setBrush(col);
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPoint(x, y), 2, 2);
        }
    }

    int tickToX(Tick t) const noexcept {
        const Tick vs = owner_->vis_start_tick_;
        const Tick span = std::max<Tick>(kMinSpanTicks, owner_->vis_end_tick_ - vs);
        const int plot_w = std::max(1, width() - kGutterWidth);
        return kGutterWidth + static_cast<int>(std::llround(
                                  static_cast<double>(t - vs) * static_cast<double>(plot_w) /
                                  static_cast<double>(span)));
    }

    Tick xToTick(int x) const noexcept {
        const Tick vs = owner_->vis_start_tick_;
        const Tick span = std::max<Tick>(kMinSpanTicks, owner_->vis_end_tick_ - vs);
        const int plot_w = std::max(1, width() - kGutterWidth);
        const double ratio = std::clamp(static_cast<double>(x - kGutterWidth) / static_cast<double>(plot_w),
                                        0.0, 1.0);
        return vs + static_cast<Tick>(std::llround(ratio * static_cast<double>(span)));
    }

    Tick clampTick(Tick t) const noexcept {
        const Tick max_t = std::max<Tick>(0, owner_->total_ticks_ - 1);
        return std::clamp<Tick>(t, 0, max_t);
    }

    Tick snapTick(Tick t) const noexcept {
        const Tick r = std::max<Tick>(1, owner_->resolutionTicks());
        return std::max<Tick>(0, (t / r) * r);
    }

    int valueToY(double v, GlobalAutoLane lane) const noexcept {
        const int usable = std::max(1, height() - 8);
        const double norm = (lane == GlobalAutoLane::Volume)
                                ? std::clamp(v / 100.0, 0.0, 1.0)
                                : std::clamp((v - kTempoMinDisplay) / (kTempoMaxDisplay - kTempoMinDisplay), 0.0, 1.0);
        return height() - 4 - static_cast<int>(std::llround(norm * static_cast<double>(usable)));
    }

    double yToValue(int y, GlobalAutoLane lane) const noexcept {
        const int usable = std::max(1, height() - 8);
        const double norm = std::clamp(static_cast<double>(height() - 4 - y) / static_cast<double>(usable),
                                       0.0, 1.0);
        if (lane == GlobalAutoLane::Volume) {
            return std::round(norm * 100.0);
        }
        return std::round(kTempoMinDisplay + norm * (kTempoMaxDisplay - kTempoMinDisplay));
    }

    void updateReadout(double val, double tension = -1.0) {
        QString txt = (owner_->activeLane() == GlobalAutoLane::Volume)
                          ? QStringLiteral("Vol: %1%").arg(static_cast<int>(std::llround(val)))
                          : QStringLiteral("%1 BPM").arg(val, 0, 'f', 1);
        if (tension > 0.0) {
            txt += QStringLiteral(" (p=%1)").arg(tension, 0, 'f', 2);
        }
        owner_->setReadout(txt);
    }

    bool isTickSelected(Tick t) const noexcept {
        return std::find(owner_->selected_ticks_.begin(), owner_->selected_ticks_.end(), t) !=
               owner_->selected_ticks_.end();
    }

    bool hitTestVolume(int mx, int my, Tick& out_tick) const noexcept {
        int best = 100000;
        bool found = false;
        for (const auto& ev : owner_->song_.global_volume_events) {
            const int dx = std::abs(tickToX(ev.tick) - mx);
            const int dy = std::abs(valueToY(ev.percent, GlobalAutoLane::Volume) - my);
            if (dx <= 8 && dy <= 10 && dx + dy < best) {
                best = dx + dy;
                out_tick = ev.tick;
                found = true;
            }
        }
        return found;
    }

    void startVolumeMove(Tick orig_t, double orig_v) {
        drag_mode_ = DragMode::MoveSelection;
        drag_moved_ = false;
        before_drag_ = GlobalAutomationSnapshot::capture(owner_->song_);
        drag_orig_tick_ = orig_t;
        drag_orig_val_ = orig_v;
        orig_pts_.clear();
        for (const auto& ev : owner_->song_.global_volume_events) {
            if (isTickSelected(ev.tick)) orig_pts_.emplace_back(ev.tick, static_cast<double>(ev.percent));
        }
    }

    void applyMarquee() {
        const QRect box = QRect(marquee_start_, marquee_cur_).normalized();
        const Tick t_lo = xToTick(box.left() - 3);
        const Tick t_hi = xToTick(box.right() + 3);
        const double v_top = yToValue(box.top() - 4, GlobalAutoLane::Volume);
        const double v_bot = yToValue(box.bottom() + 4, GlobalAutoLane::Volume);
        owner_->selectEventsInRange(t_lo, t_hi, std::min(v_top, v_bot), std::max(v_top, v_bot));
    }

    void applyVolumeMovePreview(Tick dt, double dv) {
        const Tick max_t = std::max<Tick>(0, owner_->total_ticks_ - 1);
        before_drag_.applyTo(owner_->song_);
        auto isOrig = [this](Tick t) {
            for (const auto& pr : orig_pts_) {
                if (pr.first == t) return true;
            }
            return false;
        };
        owner_->selected_ticks_.clear();
        auto& evs = owner_->song_.global_volume_events;
        evs.erase(std::remove_if(evs.begin(), evs.end(),
                                 [&](const GlobalVolumeEvent& e) { return isOrig(e.tick); }),
                  evs.end());
        for (const auto& pr : orig_pts_) {
            const Tick nt = std::clamp<Tick>(pr.first + dt, 0, max_t);
            const uint8_t nv = static_cast<uint8_t>(std::clamp(static_cast<int>(std::llround(pr.second + dv)), 0, 100));
            owner_->song_.setGlobalVolumeEvent(nt, nv);
            if (!isTickSelected(nt)) owner_->selected_ticks_.push_back(nt);
        }
        std::sort(owner_->selected_ticks_.begin(), owner_->selected_ticks_.end());
    }

    void writeVolumePoint(Tick t, double v) {
        owner_->song_.setGlobalVolumeEvent(
            t, static_cast<uint8_t>(std::clamp(static_cast<int>(std::llround(v)), 0, 100)));
    }

    void eraseNear(Tick t1, Tick t2) {
        const Tick span = std::max<Tick>(kMinSpanTicks, owner_->vis_end_tick_ - owner_->vis_start_tick_);
        const int plot_w = std::max(1, width() - kGutterWidth);
        const Tick tol = std::max<Tick>(30, (span * 6) / plot_w);
        const Tick lo = std::max<Tick>(0, std::min(t1, t2) - tol);
        const Tick hi = std::max(t1, t2) + tol;
        owner_->song_.eraseGlobalVolumeRange(lo, hi);
    }

    GlobalAutomationWidget* owner_ = nullptr;
    DragMode drag_mode_ = DragMode::None;
    ControllerDrawMode active_curve_mode_ = ControllerDrawMode::Linear;
    double drag_tension_ = 1.0;
    Tick last_tick_ = 0;
    double last_val_ = 0.0;
    Tick ramp_t1_ = 0;
    double ramp_v1_ = 0.0;
    Tick ramp_t2_ = 0;
    double ramp_v2_ = 0.0;
    QPoint marquee_start_;
    QPoint marquee_cur_;
    QPoint drag_press_pos_;
    Tick drag_orig_tick_ = 0;
    double drag_orig_val_ = 0.0;
    bool drag_moved_ = false;
    int drag_tempo_idx_ = -1;
    int hover_tension_idx_ = -1;
    std::vector<std::pair<Tick, double>> orig_pts_;
    GlobalAutomationSnapshot before_drag_;
};

// ===========================================================================
// GlobalAutomationWidget
// ===========================================================================
GlobalAutomationWidget::GlobalAutomationWidget(Song& song,
                                               QUndoStack* undo_stack,
                                               QWidget* parent)
    : QWidget(parent), song_(song), undo_stack_(undo_stack) {
    setObjectName(QStringLiteral("globalAutomationWidget"));
    setMinimumWidth(0);
    setAutoFillBackground(true);
    setBackgroundRole(QPalette::Window);
    buildUi();
    updateControlsState();
    updateCc7WarningLabel();
    connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
            this, [this] { if (canvas_) canvas_->update(); });
}

void GlobalAutomationWidget::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(2);

    auto* bar = new QHBoxLayout();
    bar->setContentsMargins(2, 0, 2, 0);
    bar->setSpacing(4);

    lane_combo_ = new QComboBox(this);
    lane_combo_->setObjectName(QStringLiteral("globalAutoLaneCombo"));
    lane_combo_->addItem(QStringLiteral("Global Vol (%)"), static_cast<int>(GlobalAutoLane::Volume));
    lane_combo_->addItem(QStringLiteral("Tempo (BPM)"), static_cast<int>(GlobalAutoLane::Tempo));
    lane_combo_->setToolTip(QStringLiteral("Select global automation lane: Global Volume (%) or Tempo (40-240 BPM)"));
    bar->addWidget(lane_combo_);

    vol_mode_combo_ = new QComboBox(this);
    vol_mode_combo_->setObjectName(QStringLiteral("globalAutoVolModeCombo"));
    vol_mode_combo_->addItem(QStringLiteral("CC11 Expr"), static_cast<int>(GlobalVolumeMode::CC11Expression));
    vol_mode_combo_->addItem(QStringLiteral("CC7 Vol"), static_cast<int>(GlobalVolumeMode::CC7Volume));
    vol_mode_combo_->setToolTip(QStringLiteral("Global Volume output controller: CC11 Expression (default) or CC7 Channel Volume"));
    bar->addWidget(vol_mode_combo_);

    init_vol_btn_ = new QPushButton(QStringLiteral("Init Vol"), this);
    init_vol_btn_->setObjectName(QStringLiteral("globalAutoInitVolBtn"));
    init_vol_btn_->setToolTip(QStringLiteral("Populate unset ('-') active track Vol cells from startup SysEx or default 100"));
    bar->addWidget(init_vol_btn_);

    cc7_warn_label_ = new QLabel(QStringLiteral("CC7: '-' -> 100"), this);
    cc7_warn_label_->setStyleSheet(QStringLiteral("color: #c75b00; font-weight: bold; font-size: 11px; padding: 0 4px;"));
    cc7_warn_label_->setVisible(false);
    bar->addWidget(cc7_warn_label_);

    bar->addSpacing(6);
    draw_label_ = new QLabel(QStringLiteral("Draw:"), this);
    bar->addWidget(draw_label_);
    draw_combo_ = new QComboBox(this);
    draw_combo_->setObjectName(QStringLiteral("globalAutoDrawCombo"));
    draw_combo_->addItem(QStringLiteral("Linear"), static_cast<int>(ControllerDrawMode::Linear));
    draw_combo_->addItem(QStringLiteral("Exp"), static_cast<int>(ControllerDrawMode::ExpEaseIn));
    draw_combo_->addItem(QStringLiteral("Log"), static_cast<int>(ControllerDrawMode::LogFastApproach));
    draw_combo_->addItem(QStringLiteral("S-Curve"), static_cast<int>(ControllerDrawMode::SCurve));
    draw_combo_->addItem(QStringLiteral("Step"), static_cast<int>(ControllerDrawMode::StepHold));
    draw_combo_->addItem(QStringLiteral("Free"), static_cast<int>(ControllerDrawMode::Freehand));
    draw_combo_->addItem(QStringLiteral("Select"), static_cast<int>(ControllerDrawMode::Select));
    draw_combo_->setToolTip(QStringLiteral("Curve drawing & edit mode (wheel adjusts tension while dragging; Ctrl+Drag selects)"));
    bar->addWidget(draw_combo_);

    // Tempo SVG-style vector node controls (shown only on Tempo lane)
    tempo_add_node_btn_ = new QPushButton(QStringLiteral("+ Node"), this);
    tempo_add_node_btn_->setObjectName(QStringLiteral("tempoAddNodeBtn"));
    tempo_add_node_btn_->setToolTip(QStringLiteral("Insert a Tempo curve node at playhead (or double-click curve)"));
    bar->addWidget(tempo_add_node_btn_);

    tempo_split_btn_ = new QPushButton(QStringLiteral("Split / Jump"), this);
    tempo_split_btn_->setObjectName(QStringLiteral("tempoSplitBtn"));
    tempo_split_btn_->setToolTip(QStringLiteral("Split or merge an instantaneous BPM jump at the selected node (S)"));
    bar->addWidget(tempo_split_btn_);

    tempo_hold_btn_ = new QPushButton(QStringLiteral("Hold"), this);
    tempo_hold_btn_->setObjectName(QStringLiteral("tempoHoldBtn"));
    tempo_hold_btn_->setToolTip(QStringLiteral("Toggle flat Step Hold for the segment after the selected node (H)"));
    bar->addWidget(tempo_hold_btn_);

    tempo_linear_btn_ = new QPushButton(QStringLiteral("Linear"), this);
    tempo_linear_btn_->setObjectName(QStringLiteral("tempoLinearBtn"));
    tempo_linear_btn_->setToolTip(QStringLiteral("Reset curvature tension to Linear for the selected node's outgoing segment"));
    bar->addWidget(tempo_linear_btn_);

    bar->addWidget(new QLabel(QStringLiteral("Res:"), this));
    res_combo_ = new QComboBox(this);
    res_combo_->setObjectName(QStringLiteral("globalAutoResCombo"));
    res_combo_->addItem(QStringLiteral("1 Bar"), static_cast<qlonglong>(kBarTicks));
    res_combo_->addItem(QStringLiteral("1/2"), static_cast<qlonglong>(kPPQ * 2));
    res_combo_->addItem(QStringLiteral("1/4"), static_cast<qlonglong>(kPPQ));
    res_combo_->addItem(QStringLiteral("1/8"), static_cast<qlonglong>(kPPQ / 2));
    res_combo_->addItem(QStringLiteral("1/16"), static_cast<qlonglong>(kPPQ / 4));
    res_combo_->addItem(QStringLiteral("1/32"), static_cast<qlonglong>(kPPQ / 8));
    res_combo_->setCurrentIndex(4);  // 1/16 default
    res_combo_->setToolTip(QStringLiteral("Snap/sampling step resolution for automation curves and tempo nodes"));
    bar->addWidget(res_combo_);

    min_delta_spin_ = new QSpinBox(this);
    min_delta_spin_->setObjectName(QStringLiteral("globalAutoMinDeltaSpin"));
    min_delta_spin_->setPrefix(QStringLiteral("\u0394"));
    min_delta_spin_->setRange(0, 20);
    min_delta_spin_->setValue(vol_min_delta_);
    min_delta_spin_->setMaximumWidth(62);
    min_delta_spin_->setToolTip(QStringLiteral("Minimum change threshold (default Vol 2%) for thinning curves"));
    bar->addWidget(min_delta_spin_);

    clear_btn_ = new QPushButton(QStringLiteral("Clear"), this);
    clear_btn_->setObjectName(QStringLiteral("globalAutoClearBtn"));
    clear_btn_->setToolTip(QStringLiteral("Clear all points or nodes in the active global automation lane"));
    bar->addWidget(clear_btn_);

    readout_label_ = new QLabel(QStringLiteral("Vol: 100%"), this);
    readout_label_->setMinimumWidth(0);
    readout_label_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    readout_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    readout_label_->setStyleSheet(QStringLiteral("font-family: monospace; color: #2b3038; padding-right: 8px;"));
    bar->addWidget(readout_label_, 1);
    root->addLayout(bar);

    canvas_ = new GlobalAutomationCanvas(this, this);
    canvas_->setToolTip(QStringLiteral(
        "Global Automation — Vol: drag curve (wheel tension), Ctrl+Drag select | Tempo: double-click add node, drag diamonds to curve, right-click Split/Jump"));
    root->addWidget(canvas_);

    connect(lane_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (idx < 0) return;
                setActiveLane(static_cast<GlobalAutoLane>(lane_combo_->itemData(idx).toInt()));
            });
    connect(vol_mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (idx < 0) return;
                const auto next_mode = static_cast<GlobalVolumeMode>(vol_mode_combo_->itemData(idx).toInt());
                if (next_mode == song_.global_volume_mode) return;
                auto before = GlobalAutomationSnapshot::capture(song_);
                song_.global_volume_mode = next_mode;
                commitSongAutomationEdit(std::move(before), QStringLiteral("Change Global Volume Mode"));
            });
    connect(init_vol_btn_, &QPushButton::clicked, this, [this] { initUnsetTrackVolumes(); });
    connect(draw_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (idx < 0) return;
                const auto m = static_cast<ControllerDrawMode>(draw_combo_->itemData(idx).toInt());
                draw_mode_ = m;
                curve_tension_ = PianoRollWidget::defaultTensionForCurve(m);
            });
    connect(tempo_add_node_btn_, &QPushButton::clicked, this, [this] { addTempoNodeAtPlayhead(); });
    connect(tempo_split_btn_, &QPushButton::clicked, this, [this] { toggleSplitOnSelectedTempoNode(); });
    connect(tempo_hold_btn_, &QPushButton::clicked, this, [this] { toggleHoldOnSelectedTempoNode(); });
    connect(tempo_linear_btn_, &QPushButton::clicked, this, [this] { resetSelectedTempoSegmentLinear(); });
    connect(res_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (idx < 0) return;
                res_ticks_ = std::max<Tick>(1, res_combo_->itemData(idx).toLongLong());
            });
    connect(min_delta_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                if (lane_ == GlobalAutoLane::Volume) vol_min_delta_ = std::clamp(v, 0, 20);
                else tempo_min_delta_ = std::clamp(v, 0, 20);
            });
    connect(clear_btn_, &QPushButton::clicked, this, [this] { clearActiveLane(); });
}

void GlobalAutomationWidget::commitSongAutomationEdit(GlobalAutomationSnapshot before,
                                                      const QString& description) {
    auto after = GlobalAutomationSnapshot::capture(song_);
    before.applyTo(song_);  // QUndoStack::push() runs redo() immediately
    pushGlobalAutomationEdit(
        undo_stack_, song_, std::move(before), std::move(after), description,
        [this] {
            refreshFromSong();
            emit automationChanged();
        });
}

void GlobalAutomationWidget::setSongTotalTicks(Tick total_ticks) {
    const Tick nt = std::max<Tick>(kMinSpanTicks, total_ticks);
    const bool was_full = (vis_start_tick_ == 0 && vis_end_tick_ >= total_ticks_);
    total_ticks_ = nt;
    if (was_full) {
        vis_start_tick_ = 0;
        vis_end_tick_ = nt;
    } else {
        setViewportRange(vis_start_tick_, vis_end_tick_);
    }
    if (canvas_) canvas_->update();
}

void GlobalAutomationWidget::setPlayheadTick(Tick tick) {
    const Tick safe = std::max<Tick>(0, tick);
    if (safe == playhead_tick_) return;
    playhead_tick_ = safe;
    if (canvas_) canvas_->update();
}

void GlobalAutomationWidget::refreshFromSong() {
    if (vol_mode_combo_) {
        QSignalBlocker sb(vol_mode_combo_);
        const int idx = vol_mode_combo_->findData(static_cast<int>(song_.global_volume_mode));
        if (idx >= 0) vol_mode_combo_->setCurrentIndex(idx);
    }
    pruneSelection();
    updateControlsState();
    updateCc7WarningLabel();
    if (canvas_) canvas_->update();
}

void GlobalAutomationWidget::setViewportRange(Tick start_tick, Tick end_tick) {
    const Tick max_t = std::max<Tick>(kMinSpanTicks, total_ticks_);
    const Tick span = std::clamp<Tick>(end_tick - start_tick, kMinSpanTicks, max_t);
    const Tick ns = std::clamp<Tick>(start_tick, 0, std::max<Tick>(0, max_t - span));
    const Tick ne = ns + span;
    if (ns == vis_start_tick_ && ne == vis_end_tick_) return;
    vis_start_tick_ = ns;
    vis_end_tick_ = ne;
    if (canvas_) canvas_->update();
    emit viewportRangeChanged(vis_start_tick_, vis_end_tick_, total_ticks_);
}

void GlobalAutomationWidget::panViewportTo(Tick start_tick) {
    const Tick span = std::max<Tick>(kMinSpanTicks, vis_end_tick_ - vis_start_tick_);
    setViewportRange(start_tick, start_tick + span);
}

void GlobalAutomationWidget::panViewportBy(Tick delta_ticks) {
    panViewportTo(vis_start_tick_ + delta_ticks);
}

void GlobalAutomationWidget::adjustViewportLength(int delta_sign, bool coarse) {
    if (delta_sign == 0) return;
    const Tick step = (coarse ? 4 : 1) * kBarTicks;
    const Tick cur_span = std::max<Tick>(kMinSpanTicks, vis_end_tick_ - vis_start_tick_);
    const Tick max_t = std::max<Tick>(kMinSpanTicks, total_ticks_);
    const Tick new_span = std::clamp<Tick>(
        cur_span + ((delta_sign > 0) ? step : -step), kMinSpanTicks, max_t);
    const Tick ns = std::clamp<Tick>(vis_start_tick_, 0, std::max<Tick>(0, max_t - new_span));
    setViewportRange(ns, ns + new_span);
}

void GlobalAutomationWidget::stepZoom(int delta) {
    const Tick max_t = std::max<Tick>(kMinSpanTicks, total_ticks_);
    if (delta == 0) {
        setViewportRange(0, max_t);
        return;
    }
    const Tick cur_span = std::max<Tick>(kMinSpanTicks, vis_end_tick_ - vis_start_tick_);
    const double factor = (delta > 0) ? 0.75 : 1.33;
    const Tick new_span = std::clamp<Tick>(
        static_cast<Tick>(std::llround(static_cast<double>(cur_span) * factor)),
        kMinSpanTicks, max_t);
    const Tick center = vis_start_tick_ + cur_span / 2;
    setViewportRange(center - new_span / 2, center - new_span / 2 + new_span);
}

void GlobalAutomationWidget::setActiveLane(GlobalAutoLane lane) {
    lane_ = lane;
    selected_ticks_.clear();
    if (lane_combo_) {
        QSignalBlocker sb(lane_combo_);
        const int idx = lane_combo_->findData(static_cast<int>(lane));
        if (idx >= 0) lane_combo_->setCurrentIndex(idx);
    }
    updateControlsState();
    updateCc7WarningLabel();
    setReadout(lane == GlobalAutoLane::Volume ? QStringLiteral("Vol: 100%")
                                              : QStringLiteral("%1 BPM").arg(song_.bpm, 0, 'f', 1));
    if (canvas_) canvas_->update();
}

void GlobalAutomationWidget::setGlobalVolumeMode(GlobalVolumeMode mode) {
    song_.global_volume_mode = mode;
    refreshFromSong();
}

void GlobalAutomationWidget::setDrawMode(ControllerDrawMode mode) {
    draw_mode_ = mode;
    curve_tension_ = PianoRollWidget::defaultTensionForCurve(mode);
    if (draw_combo_) {
        QSignalBlocker sb(draw_combo_);
        const int idx = draw_combo_->findData(static_cast<int>(mode));
        if (idx >= 0) draw_combo_->setCurrentIndex(idx);
    }
}

void GlobalAutomationWidget::setResolutionTicks(Tick res_ticks) {
    res_ticks_ = std::max<Tick>(1, res_ticks);
    if (res_combo_) {
        QSignalBlocker sb(res_combo_);
        const int idx = res_combo_->findData(static_cast<qlonglong>(res_ticks_));
        if (idx >= 0) res_combo_->setCurrentIndex(idx);
    }
}

void GlobalAutomationWidget::setMinDelta(int delta) {
    if (lane_ == GlobalAutoLane::Volume) {
        vol_min_delta_ = std::clamp(delta, 0, 20);
    } else {
        tempo_min_delta_ = std::clamp(delta, 0, 20);
    }
    updateControlsState();
}

int GlobalAutomationWidget::minDelta() const noexcept {
    return (lane_ == GlobalAutoLane::Volume) ? vol_min_delta_ : tempo_min_delta_;
}

void GlobalAutomationWidget::setCurveTension(double tension) {
    curve_tension_ = std::clamp(tension, 0.25, 5.0);
}

void GlobalAutomationWidget::setSelectedTempoNodeIndex(int index, bool split_exit) {
    const int max_i = static_cast<int>(song_.tempo_nodes.size()) - 1;
    selected_tempo_node_idx_ = (index >= 0 && index <= max_i) ? index : -1;
    selected_tempo_split_exit_ = (selected_tempo_node_idx_ >= 0 &&
                                  split_exit &&
                                  song_.tempo_nodes[static_cast<size_t>(selected_tempo_node_idx_)].out_bpm >= 20.0);
    updateControlsState();
    if (selected_tempo_node_idx_ >= 0 && canvas_) {
        canvas_->setFocus(Qt::OtherFocusReason);
    }
    if (canvas_) canvas_->update();
}

void GlobalAutomationWidget::updateControlsState() {
    const bool is_vol = (lane_ == GlobalAutoLane::Volume);
    if (vol_mode_combo_) vol_mode_combo_->setVisible(is_vol);
    if (init_vol_btn_) init_vol_btn_->setVisible(is_vol && song_.global_volume_mode == GlobalVolumeMode::CC7Volume);
    if (draw_label_) draw_label_->setVisible(is_vol);
    if (draw_combo_) draw_combo_->setVisible(is_vol);
    if (min_delta_spin_) {
        min_delta_spin_->setVisible(is_vol);
        QSignalBlocker sb(min_delta_spin_);
        min_delta_spin_->setRange(0, 20);
        min_delta_spin_->setSuffix(is_vol ? QStringLiteral("%") : QStringLiteral(""));
        min_delta_spin_->setValue(is_vol ? vol_min_delta_ : tempo_min_delta_);
    }

    const bool has_node_sel = (!is_vol && selected_tempo_node_idx_ >= 0 &&
                               static_cast<size_t>(selected_tempo_node_idx_) < song_.tempo_nodes.size());
    if (tempo_add_node_btn_) tempo_add_node_btn_->setVisible(!is_vol);
    if (tempo_split_btn_) {
        tempo_split_btn_->setVisible(!is_vol);
        tempo_split_btn_->setEnabled(has_node_sel);
    }
    if (tempo_hold_btn_) {
        tempo_hold_btn_->setVisible(!is_vol);
        tempo_hold_btn_->setEnabled(has_node_sel);
    }
    if (tempo_linear_btn_) {
        tempo_linear_btn_->setVisible(!is_vol);
        tempo_linear_btn_->setEnabled(has_node_sel);
    }
}

bool GlobalAutomationWidget::hasUnsetActiveCc7Track() const noexcept {
    std::array<bool, kNumChannels> active{};
    for (const auto& c : song_.clips) {
        if (c.track < kNumChannels) active[c.track] = true;
    }
    for (size_t ch = 0; ch < kNumChannels; ++ch) {
        if (active[ch] && song_.tracks[ch].initial_volume < 0) return true;
    }
    return false;
}

void GlobalAutomationWidget::updateCc7WarningLabel() {
    if (!cc7_warn_label_) return;
    const bool show = (lane_ == GlobalAutoLane::Volume &&
                       song_.global_volume_mode == GlobalVolumeMode::CC7Volume &&
                       hasUnsetActiveCc7Track());
    cc7_warn_label_->setVisible(show);
}

void GlobalAutomationWidget::setReadout(const QString& text) {
    if (readout_label_) readout_label_->setText(text);
}

void GlobalAutomationWidget::clearSelection() {
    if (!selected_ticks_.empty()) {
        selected_ticks_.clear();
        if (canvas_) canvas_->update();
    }
}

void GlobalAutomationWidget::pruneSelection() {
    if (!selected_ticks_.empty()) {
        selected_ticks_.erase(
            std::remove_if(selected_ticks_.begin(), selected_ticks_.end(), [this](Tick t) {
                if (lane_ == GlobalAutoLane::Volume) {
                    for (const auto& ev : song_.global_volume_events) {
                        if (ev.tick == t) return false;
                    }
                    return true;
                }
                for (const auto& ev : song_.tempo_events) {
                    if (ev.tick == t) return false;
                }
                return true;
            }),
            selected_ticks_.end());
    }
    if (selected_tempo_node_idx_ >= static_cast<int>(song_.tempo_nodes.size())) {
        selected_tempo_node_idx_ = -1;
    }
}

void GlobalAutomationWidget::addTempoNodeAtPlayhead() {
    Tick target = playhead_tick_;
    if (target < vis_start_tick_ || target > vis_end_tick_) {
        target = vis_start_tick_ + (vis_end_tick_ - vis_start_tick_) / 2;
    }
    const Tick r = std::max<Tick>(1, res_ticks_);
    target = std::max<Tick>(0, (target / r) * r);
    const double b = song_.evaluateTempoAtTick(target);
    const size_t idx = addTempoNodeProgrammatic(target, b, 0.0, false, -1.0);
    setSelectedTempoNodeIndex(static_cast<int>(idx));
    setReadout(QStringLiteral("%1 | %2 BPM").arg(formatBarBeatShort(target)).arg(b, 0, 'f', 1));
}

void GlobalAutomationWidget::toggleSplitOnSelectedTempoNode() {
    const int idx = selected_tempo_node_idx_;
    if (idx < 0 || static_cast<size_t>(idx) >= song_.tempo_nodes.size()) {
        return;
    }
    const auto& n = song_.tempo_nodes[static_cast<size_t>(idx)];
    const double next_out = (n.out_bpm >= 20.0)
                                ? -1.0
                                : std::clamp(n.bpm + 10.0, kTempoMinDisplay, kTempoMaxDisplay);
    splitTempoNodeProgrammatic(static_cast<size_t>(idx), next_out);
}

void GlobalAutomationWidget::toggleHoldOnSelectedTempoNode() {
    const int idx = selected_tempo_node_idx_;
    if (idx < 0 || static_cast<size_t>(idx) >= song_.tempo_nodes.size()) {
        return;
    }
    const bool next_hold = !song_.tempo_nodes[static_cast<size_t>(idx)].step_hold;
    toggleTempoNodeStepHoldProgrammatic(static_cast<size_t>(idx), next_hold);
}

void GlobalAutomationWidget::resetSelectedTempoSegmentLinear() {
    const int idx = selected_tempo_node_idx_;
    if (idx < 0 || static_cast<size_t>(idx) >= song_.tempo_nodes.size()) {
        return;
    }
    setTempoNodeTensionProgrammatic(static_cast<size_t>(idx), 0.0);
}

size_t GlobalAutomationWidget::addTempoNodeProgrammatic(Tick tick,
                                                        double bpm,
                                                        double tension,
                                                        bool step_hold,
                                                        double out_bpm) {
    auto before = GlobalAutomationSnapshot::capture(song_);
    if (song_.tempo_nodes.empty() && !song_.tempo_events.empty()) {
        song_.promoteLegacyTempoEventsToNodes();
    }
    const size_t idx = song_.upsertTempoNode(TempoNode{tick, bpm, out_bpm, tension, step_hold});
    selected_tempo_node_idx_ = static_cast<int>(idx);
    commitSongAutomationEdit(std::move(before), QStringLiteral("Add Tempo Node"));
    return idx;
}

bool GlobalAutomationWidget::setTempoNodeTensionProgrammatic(size_t index, double tension) {
    if (index >= song_.tempo_nodes.size()) {
        return false;
    }
    auto before = GlobalAutomationSnapshot::capture(song_);
    song_.tempo_nodes[index].curve_tension = std::clamp(tension, -1.0, 1.0);
    commitSongAutomationEdit(std::move(before), QStringLiteral("Set Tempo Curve Tension"));
    return true;
}

bool GlobalAutomationWidget::splitTempoNodeProgrammatic(size_t index, double new_out_bpm) {
    if (index >= song_.tempo_nodes.size()) {
        return false;
    }
    auto before = GlobalAutomationSnapshot::capture(song_);
    song_.tempo_nodes[index].out_bpm = (new_out_bpm >= 20.0)
                                           ? std::clamp(new_out_bpm, 20.0, 400.0)
                                           : -1.0;
    commitSongAutomationEdit(std::move(before),
                             new_out_bpm >= 20.0 ? QStringLiteral("Split Tempo Node")
                                                 : QStringLiteral("Merge Tempo Node"));
    return true;
}

bool GlobalAutomationWidget::toggleTempoNodeStepHoldProgrammatic(size_t index, bool hold) {
    if (index >= song_.tempo_nodes.size()) {
        return false;
    }
    auto before = GlobalAutomationSnapshot::capture(song_);
    song_.tempo_nodes[index].step_hold = hold;
    commitSongAutomationEdit(std::move(before), QStringLiteral("Toggle Tempo Step Hold"));
    return true;
}

bool GlobalAutomationWidget::removeTempoNodeProgrammatic(size_t index) {
    if (index >= song_.tempo_nodes.size()) {
        return false;
    }
    auto before = GlobalAutomationSnapshot::capture(song_);
    song_.removeTempoNodeAt(index);
    selected_tempo_node_idx_ = -1;
    selected_tempo_split_exit_ = false;
    commitSongAutomationEdit(std::move(before), QStringLiteral("Delete Tempo Node"));
    return true;
}

bool GlobalAutomationWidget::nudgeSelectedTempoNode(Tick delta_ticks, double delta_bpm) {
    const int idx = selected_tempo_node_idx_;
    if (idx < 0 || static_cast<size_t>(idx) >= song_.tempo_nodes.size()) {
        return false;
    }
    const size_t si = static_cast<size_t>(idx);
    auto before = GlobalAutomationSnapshot::capture(song_);
    auto& nodes = song_.tempo_nodes;
    bool changed = false;

    if (delta_ticks != 0) {
        const Tick min_t = (si > 0) ? (nodes[si - 1].tick + 1) : 0;
        const Tick max_t = (si + 1 < nodes.size())
                               ? (nodes[si + 1].tick - 1)
                               : std::max<Tick>(0, total_ticks_ - 1);
        const Tick nt = std::clamp<Tick>(nodes[si].tick + delta_ticks, min_t, std::max(min_t, max_t));
        if (nt != nodes[si].tick) {
            nodes[si].tick = nt;
            changed = true;
        }
    }
    if (std::fabs(delta_bpm) > 1e-6) {
        if (selected_tempo_split_exit_ && nodes[si].out_bpm >= 20.0) {
            const double nb = std::clamp(nodes[si].out_bpm + delta_bpm, 20.0, 400.0);
            if (std::fabs(nb - nodes[si].out_bpm) > 1e-6) {
                nodes[si].out_bpm = nb;
                changed = true;
            }
        } else {
            const double nb = std::clamp(nodes[si].bpm + delta_bpm, 20.0, 400.0);
            if (std::fabs(nb - nodes[si].bpm) > 1e-6) {
                nodes[si].bpm = nb;
                changed = true;
            }
        }
    }
    if (!changed) {
        return false;
    }
    const auto& cur = nodes[si];
    if (selected_tempo_split_exit_ && cur.out_bpm >= 20.0) {
        setReadout(QStringLiteral("%1 | Jump %2 BPM")
                       .arg(formatExactPos(cur.tick))
                       .arg(cur.out_bpm, 0, 'f', 1));
    } else {
        setReadout(QStringLiteral("%1 | %2 BPM")
                       .arg(formatExactPos(cur.tick))
                       .arg(cur.bpm, 0, 'f', 1));
    }
    commitSongAutomationEdit(std::move(before),
                             delta_ticks != 0 ? QStringLiteral("Nudge Tempo Node")
                                              : QStringLiteral("Adjust Tempo Node BPM"));
    return true;
}

bool GlobalAutomationWidget::handleTempoKeyInput(int qt_key, Qt::KeyboardModifiers modifiers) {
    const int idx = selected_tempo_node_idx_;
    if (idx < 0 || static_cast<size_t>(idx) >= song_.tempo_nodes.size()) {
        return false;
    }
    const bool ctrl = (modifiers & Qt::ControlModifier) != 0;
    const bool alt = (modifiers & Qt::AltModifier) != 0;
    if (ctrl || alt) {
        return false;
    }
    const bool shift = (modifiers & Qt::ShiftModifier) != 0;
    const bool keypad = (modifiers & Qt::KeypadModifier) != 0;

    const bool is_left = (qt_key == Qt::Key_Left) || (keypad && qt_key == Qt::Key_4);
    const bool is_right = (qt_key == Qt::Key_Right) || (keypad && qt_key == Qt::Key_6);
    const bool is_up = (qt_key == Qt::Key_Up) || (keypad && qt_key == Qt::Key_8);
    const bool is_down = (qt_key == Qt::Key_Down) || (keypad && qt_key == Qt::Key_2);

    const Tick tstep = shift ? std::max<Tick>(15, resolutionTicks()) : 30;
    const double bstep = shift ? 5.0 : 0.5;

    if (is_left) {
        nudgeSelectedTempoNode(-tstep, 0.0);
        return true;
    }
    if (is_right) {
        nudgeSelectedTempoNode(tstep, 0.0);
        return true;
    }
    if (is_up) {
        nudgeSelectedTempoNode(0, bstep);
        return true;
    }
    if (is_down) {
        nudgeSelectedTempoNode(0, -bstep);
        return true;
    }
    if (qt_key == Qt::Key_S) {
        toggleSplitOnSelectedTempoNode();
        return true;
    }
    if (qt_key == Qt::Key_H) {
        toggleHoldOnSelectedTempoNode();
        return true;
    }
    if (qt_key == Qt::Key_Delete || qt_key == Qt::Key_Backspace) {
        removeTempoNodeProgrammatic(static_cast<size_t>(idx));
        return true;
    }
    if (qt_key == Qt::Key_Escape) {
        setSelectedTempoNodeIndex(-1);
        return true;
    }
    return false;
}

void GlobalAutomationWidget::selectEventsInRange(Tick start_tick,
                                                 Tick end_tick,
                                                 double min_val,
                                                 double max_val) {
    selected_ticks_.clear();
    const Tick t_lo = std::min(start_tick, end_tick);
    const Tick t_hi = std::max(start_tick, end_tick);
    const double v_lo = std::min(min_val, max_val);
    const double v_hi = std::max(min_val, max_val);
    if (lane_ == GlobalAutoLane::Volume) {
        for (const auto& ev : song_.global_volume_events) {
            if (ev.tick >= t_lo && ev.tick <= t_hi && ev.percent >= v_lo && ev.percent <= v_hi) {
                selected_ticks_.push_back(ev.tick);
            }
        }
    } else {
        for (const auto& ev : song_.tempo_events) {
            if (ev.tick >= t_lo && ev.tick <= t_hi && ev.bpm >= v_lo && ev.bpm <= v_hi) {
                selected_ticks_.push_back(ev.tick);
            }
        }
    }
    std::sort(selected_ticks_.begin(), selected_ticks_.end());
    selected_ticks_.erase(std::unique(selected_ticks_.begin(), selected_ticks_.end()), selected_ticks_.end());
    if (canvas_) canvas_->update();
}

bool GlobalAutomationWidget::nudgeSelectedEvents(Tick delta_ticks, double delta_val) {
    if (selected_ticks_.empty()) return false;
    const Tick max_t = std::max<Tick>(0, total_ticks_ - 1);
    auto isSel = [this](Tick t) {
        return std::find(selected_ticks_.begin(), selected_ticks_.end(), t) != selected_ticks_.end();
    };

    auto before = GlobalAutomationSnapshot::capture(song_);
    std::vector<Tick> next_sel;

    if (lane_ == GlobalAutoLane::Volume) {
        std::vector<std::pair<Tick, uint8_t>> moved;
        for (const auto& ev : song_.global_volume_events) {
            if (isSel(ev.tick)) moved.emplace_back(ev.tick, ev.percent);
        }
        if (moved.empty()) return false;
        song_.global_volume_events.erase(
            std::remove_if(song_.global_volume_events.begin(), song_.global_volume_events.end(),
                           [&](const GlobalVolumeEvent& e) { return isSel(e.tick); }),
            song_.global_volume_events.end());
        for (const auto& pr : moved) {
            const Tick nt = std::clamp<Tick>(pr.first + delta_ticks, 0, max_t);
            const uint8_t nv = static_cast<uint8_t>(
                std::clamp(static_cast<int>(std::llround(pr.second + delta_val)), 0, 100));
            song_.setGlobalVolumeEvent(nt, nv);
            next_sel.push_back(nt);
        }
    } else {
        std::vector<std::pair<Tick, double>> moved;
        for (const auto& ev : song_.tempo_events) {
            if (isSel(ev.tick)) moved.emplace_back(ev.tick, ev.bpm);
        }
        if (moved.empty()) return false;
        song_.tempo_events.erase(
            std::remove_if(song_.tempo_events.begin(), song_.tempo_events.end(),
                           [&](const TempoEvent& e) { return isSel(e.tick); }),
            song_.tempo_events.end());
        for (const auto& pr : moved) {
            const Tick nt = std::clamp<Tick>(pr.first + delta_ticks, 0, max_t);
            song_.setTempoEvent(nt, std::clamp(pr.second + delta_val, 20.0, 400.0));
            next_sel.push_back(nt);
        }
    }
    std::sort(next_sel.begin(), next_sel.end());
    next_sel.erase(std::unique(next_sel.begin(), next_sel.end()), next_sel.end());
    selected_ticks_ = std::move(next_sel);

    commitSongAutomationEdit(std::move(before),
                             lane_ == GlobalAutoLane::Volume ? QStringLiteral("Nudge Global Volume")
                                                             : QStringLiteral("Nudge Tempo Events"));
    return true;
}

bool GlobalAutomationWidget::deleteSelectedEvents() {
    if (selected_ticks_.empty()) return false;
    auto isSel = [this](Tick t) {
        return std::find(selected_ticks_.begin(), selected_ticks_.end(), t) != selected_ticks_.end();
    };
    auto before = GlobalAutomationSnapshot::capture(song_);
    bool removed = false;
    if (lane_ == GlobalAutoLane::Volume) {
        const size_t n0 = song_.global_volume_events.size();
        song_.global_volume_events.erase(
            std::remove_if(song_.global_volume_events.begin(), song_.global_volume_events.end(),
                           [&](const GlobalVolumeEvent& e) { return isSel(e.tick); }),
            song_.global_volume_events.end());
        removed = (song_.global_volume_events.size() != n0);
    } else {
        const size_t n0 = song_.tempo_events.size();
        song_.tempo_events.erase(
            std::remove_if(song_.tempo_events.begin(), song_.tempo_events.end(),
                           [&](const TempoEvent& e) { return isSel(e.tick); }),
            song_.tempo_events.end());
        removed = (song_.tempo_events.size() != n0);
    }
    selected_ticks_.clear();
    if (!removed) return false;
    commitSongAutomationEdit(std::move(before),
                             lane_ == GlobalAutoLane::Volume ? QStringLiteral("Delete Global Volume")
                                                             : QStringLiteral("Delete Tempo Events"));
    return true;
}

void GlobalAutomationWidget::drawCurveProgrammatic(Tick start_tick,
                                                   double start_val,
                                                   Tick end_tick,
                                                   double end_val,
                                                   Tick step_ticks) {
    const auto cmode = (draw_mode_ == ControllerDrawMode::Freehand ||
                        draw_mode_ == ControllerDrawMode::Select)
                           ? ControllerDrawMode::Linear
                           : draw_mode_;
    const double tens = (draw_mode_ == ControllerDrawMode::Freehand ||
                         draw_mode_ == ControllerDrawMode::Select)
                            ? 1.0
                            : curve_tension_;
    drawCurveInternal(start_tick, start_val, end_tick, end_val, step_ticks, cmode, tens);
}

void GlobalAutomationWidget::drawCurveInternal(Tick start_tick,
                                               double start_val,
                                               Tick end_tick,
                                               double end_val,
                                               Tick step_ticks,
                                               ControllerDrawMode curve_mode,
                                               double tension) {
    Tick t1 = std::max<Tick>(0, start_tick);
    Tick t2 = std::max<Tick>(0, end_tick);
    double v1 = start_val;
    double v2 = end_val;
    if (t1 > t2) {
        std::swap(t1, t2);
        std::swap(v1, v2);
    }
    const Tick step = (step_ticks > 0) ? step_ticks : std::max<Tick>(1, res_ticks_);

    auto before = GlobalAutomationSnapshot::capture(song_);

    if (lane_ == GlobalAutoLane::Volume) {
        song_.eraseGlobalVolumeRange(t1, t2);
        const int sv1 = std::clamp(static_cast<int>(std::llround(v1)), 0, 100);
        const int sv2 = std::clamp(static_cast<int>(std::llround(v2)), 0, 100);
        if (t1 == t2) {
            song_.setGlobalVolumeEvent(t1, static_cast<uint8_t>(sv2));
        } else if (curve_mode == ControllerDrawMode::StepHold) {
            song_.setGlobalVolumeEvent(t1, static_cast<uint8_t>(sv1));
            if (sv2 != sv1) song_.setGlobalVolumeEvent(t2, static_cast<uint8_t>(sv2));
        } else {
            song_.setGlobalVolumeEvent(t1, static_cast<uint8_t>(sv1));
            int last_v = sv1;
            const int steps = std::max(1, static_cast<int>((t2 - t1) / step));
            for (int i = 1; i < steps; ++i) {
                const double a = static_cast<double>(i) / static_cast<double>(steps);
                const Tick t = static_cast<Tick>(std::llround(t1 + a * static_cast<double>(t2 - t1)));
                if (t <= t1 || t >= t2) continue;
                const double fv = PianoRollWidget::evalControllerCurve(curve_mode, a, tension);
                const int v = std::clamp(static_cast<int>(std::llround(v1 + fv * (v2 - v1))), 0, 100);
                if (vol_min_delta_ == 0 || std::abs(v - last_v) >= vol_min_delta_) {
                    song_.setGlobalVolumeEvent(t, static_cast<uint8_t>(v));
                    last_v = v;
                }
            }
            if (sv2 != last_v || vol_min_delta_ == 0) {
                song_.setGlobalVolumeEvent(t2, static_cast<uint8_t>(sv2));
            }
        }
        song_.thinGlobalVolumeEvents(1);
    } else {
        // Tempo lane uses vector TempoNodes
        double node_tension = 0.0;
        bool step_hold = (curve_mode == ControllerDrawMode::StepHold);
        if (curve_mode == ControllerDrawMode::ExpEaseIn) {
            node_tension = -0.6;
        } else if (curve_mode == ControllerDrawMode::LogFastApproach) {
            node_tension = 0.6;
        }
        song_.tempo_nodes.erase(
            std::remove_if(song_.tempo_nodes.begin(), song_.tempo_nodes.end(),
                           [t1, t2](const TempoNode& n) { return n.tick >= t1 && n.tick <= t2; }),
            song_.tempo_nodes.end());
        song_.tempo_events.clear();
        song_.upsertTempoNode(TempoNode{t1, v1, -1.0, node_tension, step_hold});
        if (t2 > t1) {
            song_.upsertTempoNode(TempoNode{t2, v2, -1.0, 0.0, false});
        }
    }

    commitSongAutomationEdit(std::move(before),
                             lane_ == GlobalAutoLane::Volume ? QStringLiteral("Draw Global Volume Curve")
                                                             : QStringLiteral("Draw Tempo Curve"));
}

void GlobalAutomationWidget::clearActiveLane() {
    auto before = GlobalAutomationSnapshot::capture(song_);
    if (lane_ == GlobalAutoLane::Volume) {
        if (song_.global_volume_events.empty()) return;
        song_.global_volume_events.clear();
    } else {
        if (song_.tempo_nodes.empty() && song_.tempo_events.empty()) return;
        song_.clearTempoNodes();
    }
    selected_ticks_.clear();
    selected_tempo_node_idx_ = -1;
    commitSongAutomationEdit(std::move(before),
                             lane_ == GlobalAutoLane::Volume ? QStringLiteral("Clear Global Volume")
                                                             : QStringLiteral("Clear Tempo Curve"));
}

void GlobalAutomationWidget::initUnsetTrackVolumes() {
    const auto syx_vols = song_.extractStartupSysExVolumes();
    std::array<bool, kNumChannels> active{};
    for (const auto& c : song_.clips) {
        if (c.track < kNumChannels) active[c.track] = true;
    }
    auto before = GlobalAutomationSnapshot::capture(song_);
    bool changed = false;
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        if (active[ch] && song_.tracks[ch].initial_volume < 0) {
            song_.tracks[ch].initial_volume = static_cast<int8_t>(song_.resolveCc7BaseVolume(ch, syx_vols));
            changed = true;
        }
    }
    if (!changed) return;
    commitSongAutomationEdit(std::move(before), QStringLiteral("Init Unset Track Volumes"));
}

QWidget* GlobalAutomationWidget::canvasWidget() const noexcept {
    return canvas_;
}

}  // namespace midiseq::gui
