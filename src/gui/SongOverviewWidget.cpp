#include "SongOverviewWidget.hpp"

#include "UiThemeManager.hpp"

#include <QColor>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QSizePolicy>

#include <algorithm>
#include <cmath>

namespace midiseq::gui {

namespace {

constexpr Tick kBarTicks = 4 * kPPQ;
constexpr Tick kMinViewportTicks = 4 * kPPQ;
constexpr int kWidgetHeight = 32;
constexpr int kTopMargin = 10;
constexpr int kBottomMargin = 3;
constexpr int kEdgeHitPx = 6;
constexpr int kPanDragThresholdPx = 3;

}  // namespace

SongOverviewWidget::SongOverviewWidget(const Song& song, QWidget* parent)
    : QWidget(parent), song_(song) {
    setObjectName(QStringLiteral("songOverviewWidget"));
    setFixedHeight(kWidgetHeight);
    setFocusPolicy(Qt::TabFocus);
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(QStringLiteral(
        "Song Overview — Click to seek Pos | Drag box to pan | Edges to zoom | Tab+Arrows/WASD to focus: Left/Right pan, KP Ins(0)/Del(.) length, Home/End"));
    connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
            this, [this] { update(); });
}

void SongOverviewWidget::setOverviewTarget(OverviewTarget target) {
    if (target_ != target) {
        target_ = target;
        update();
    }
}

void SongOverviewWidget::setKeyboardPanStepTicks(Tick step_ticks) noexcept {
    kbd_pan_step_ticks_ = std::max<Tick>(kPPQ / 4, step_ticks);
}

bool SongOverviewWidget::handleKeyInput(int qt_key, Qt::KeyboardModifiers modifiers) {
    const bool ctrl = (modifiers & Qt::ControlModifier) != 0;
    const bool alt = (modifiers & Qt::AltModifier) != 0;
    if (ctrl || alt) {
        return false;
    }
    const bool shift = (modifiers & Qt::ShiftModifier) != 0;
    const bool keypad = (modifiers & Qt::KeypadModifier) != 0;

    const bool is_left = (qt_key == Qt::Key_Left) || (keypad && qt_key == Qt::Key_4);
    const bool is_right = (qt_key == Qt::Key_Right) || (keypad && qt_key == Qt::Key_6);
    const bool is_ins = (qt_key == Qt::Key_Insert) || (keypad && qt_key == Qt::Key_0);
    const bool is_del = (qt_key == Qt::Key_Delete) || (keypad && qt_key == Qt::Key_Period);
    const bool is_home = (qt_key == Qt::Key_Home) || (keypad && qt_key == Qt::Key_7);
    const bool is_end = (qt_key == Qt::Key_End) || (keypad && qt_key == Qt::Key_1);

    if (is_left || is_right) {
        const Tick step = shift ? (4 * kBarTicks) : std::max<Tick>(kPPQ / 4, kbd_pan_step_ticks_);
        emit keyboardPanRequested(is_left ? -step : step);
        return true;
    }
    if (is_ins) {
        emit keyboardZoomLengthRequested(+1, shift);
        return true;
    }
    if (is_del) {
        emit keyboardZoomLengthRequested(-1, shift);
        return true;
    }
    if (is_home) {
        emit viewportPanRequested(0);
        return true;
    }
    if (is_end) {
        const Tick span = std::max<Tick>(kMinViewportTicks, vis_end_tick_ - vis_start_tick_);
        emit viewportPanRequested(std::max<Tick>(0, total_ticks_ - span));
        return true;
    }
    return false;
}

bool SongOverviewWidget::event(QEvent* ev) {
    if (ev->type() == QEvent::ShortcutOverride) {
        auto* ke = static_cast<QKeyEvent*>(ev);
        const bool ctrl = (ke->modifiers() & Qt::ControlModifier) != 0;
        const bool alt = (ke->modifiers() & Qt::AltModifier) != 0;
        const bool keypad = (ke->modifiers() & Qt::KeypadModifier) != 0;
        const int k = ke->key();
        if (!ctrl && !alt &&
            (k == Qt::Key_Left || k == Qt::Key_Right ||
             k == Qt::Key_Insert || k == Qt::Key_Delete ||
             k == Qt::Key_Home || k == Qt::Key_End ||
             (keypad && (k == Qt::Key_0 || k == Qt::Key_Period ||
                         k == Qt::Key_1 || k == Qt::Key_4 ||
                         k == Qt::Key_6 || k == Qt::Key_7)))) {
            ke->accept();
            return true;
        }
    }
    return QWidget::event(ev);
}

void SongOverviewWidget::keyPressEvent(QKeyEvent* event) {
    if (handleKeyInput(event->key(), event->modifiers())) {
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void SongOverviewWidget::setViewportRange(Tick start_tick, Tick end_tick, Tick total_ticks) {
    const Tick new_total = std::max<Tick>(kMinViewportTicks, total_ticks);
    const Tick new_start = std::clamp<Tick>(start_tick, 0, new_total);
    const Tick new_end = std::clamp<Tick>(end_tick, new_start, new_total);
    if (new_total == total_ticks_ && new_start == vis_start_tick_ && new_end == vis_end_tick_) {
        return;
    }
    total_ticks_ = new_total;
    vis_start_tick_ = new_start;
    vis_end_tick_ = new_end;
    update();
}

void SongOverviewWidget::setPlayheadTick(Tick tick) {
    const Tick safe_tick = std::max<Tick>(0, tick);
    if (safe_tick == playhead_tick_) {
        return;
    }
    playhead_tick_ = safe_tick;
    update();
}

void SongOverviewWidget::setShowMarkerRegionFill(bool show) {
    if (show_marker_region_fill_ != show) {
        show_marker_region_fill_ = show;
        update();
    }
}

void SongOverviewWidget::refreshFromSong() {
    update();
}

int SongOverviewWidget::tickToX(Tick tick) const noexcept {
    const int w = std::max(1, width() - 2);
    if (total_ticks_ <= 0) {
        return 1;
    }
    const double ratio = static_cast<double>(std::clamp<Tick>(tick, 0, total_ticks_)) /
                         static_cast<double>(total_ticks_);
    return 1 + static_cast<int>(std::llround(ratio * static_cast<double>(w)));
}

Tick SongOverviewWidget::xToTick(int x) const noexcept {
    const int w = std::max(1, width() - 2);
    const double ratio = std::clamp(static_cast<double>(x - 1) / static_cast<double>(w), 0.0, 1.0);
    return static_cast<Tick>(std::llround(ratio * static_cast<double>(total_ticks_)));
}

int SongOverviewWidget::computeBarLabelStep(int total_bars, int pixel_width, int min_label_px) noexcept {
    if (total_bars <= 1 || pixel_width <= 0) {
        return 1;
    }
    const double px_per_bar = static_cast<double>(pixel_width) / static_cast<double>(total_bars);
    const int min_px = std::max(16, min_label_px);
    int step = 1;
    while (static_cast<double>(step) * px_per_bar < static_cast<double>(min_px) && step < total_bars) {
        step *= 2;
    }
    return step;
}

void SongOverviewWidget::updateHoverCursor(int x) {
    const int vx1 = tickToX(vis_start_tick_);
    const int vx2 = tickToX(vis_end_tick_);
    const bool near_left = (std::abs(x - vx1) <= kEdgeHitPx) && (std::abs(x - vx1) <= std::abs(x - vx2));
    const bool near_right = !near_left && (std::abs(x - vx2) <= kEdgeHitPx);
    if (near_left || near_right) {
        setCursor(Qt::SizeHorCursor);
    } else if (x > vx1 + kEdgeHitPx && x < vx2 - kEdgeHitPx) {
        setCursor(Qt::OpenHandCursor);
    } else {
        setCursor(Qt::PointingHandCursor);
    }
}

void SongOverviewWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, false);

    const int w = width();
    const int h = height();
    if (w < 4 || h < 4) {
        return;
    }

    // 1. Background
    p.fillRect(rect(), QColor(26, 29, 36));

    // 1b. Marker section color fills confined to top Bar strip ([Mark_i, Mark_{i+1}))
    bool has_named_marker_fill = false;
    const int marker_fill_a = UiThemeManager::instance().markerFillAlpha();
    const int marker_top_a = std::clamp(marker_fill_a + 25, 0, 255);
    if (show_marker_region_fill_ && !song_.markers.empty()) {
        std::vector<const TimelineMarker*> named;
        named.reserve(song_.markers.size());
        for (const auto& m : song_.markers) {
            if (!m.name.empty()) {
                named.push_back(&m);
            }
        }
        if (!named.empty()) {
            has_named_marker_fill = true;
            const int edge_a = std::clamp(std::max(marker_fill_a, 215), 0, 255);
            for (size_t i = 0; i < named.size(); ++i) {
                const Tick start_t = named[i]->tick;
                const Tick end_t = (i + 1 < named.size()) ? named[i + 1]->tick : total_ticks_;
                const int x1 = tickToX(start_t);
                const int x2 = (i + 1 < named.size()) ? tickToX(end_t) : (w - 1);
                if (x2 <= x1) continue;
                const QColor base = (named[i]->color_rgb != 0)
                                        ? QColor((named[i]->color_rgb >> 16) & 0xFF,
                                                 (named[i]->color_rgb >> 8) & 0xFF,
                                                 named[i]->color_rgb & 0xFF)
                                        : QColor(255, 183, 77);
                QColor top_fill = base;
                top_fill.setAlpha(marker_top_a);
                p.fillRect(x1, 0, x2 - x1, kTopMargin, top_fill);

                QColor edge_fill = base;
                edge_fill.setAlpha(edge_a);
                p.fillRect(x1, 0, x2 - x1, 2, edge_fill);
            }
        }
    }

    // 2. Dynamic power-of-2 Bar grid lines & non-overlapping labels in top strip
    const int total_bars = std::max(1, static_cast<int>(total_ticks_ / kBarTicks));
    QFont f = p.font();
    f.setPointSize(7);
    p.setFont(f);
    const QFontMetrics fm(f);
    const int max_label_w = fm.horizontalAdvance(QString::number(total_bars));
    const int min_label_px = std::max(28, max_label_w + 12);
    const int bar_step = computeBarLabelStep(total_bars, std::max(1, w - 2), min_label_px);

    for (int bar = 0; bar <= total_bars; bar += bar_step) {
        const Tick t = static_cast<Tick>(bar) * kBarTicks;
        const int x = tickToX(t);
        p.setPen(QColor(48, 54, 68));
        p.drawLine(x, kTopMargin, x, h - 1);
        if (bar < total_bars) {
            const QString label = QString::number(bar + 1);
            const int lw = fm.horizontalAdvance(label);
            if (x + 2 + lw <= w - 2) {
                QColor label_col(138, 148, 166);
                if (has_named_marker_fill) {
                    if (const auto* active_m = song_.findActiveNamedMarkerAtTick(t)) {
                        const QColor base = (active_m->color_rgb != 0)
                                                ? QColor((active_m->color_rgb >> 16) & 0xFF,
                                                         (active_m->color_rgb >> 8) & 0xFF,
                                                         active_m->color_rgb & 0xFF)
                                                : QColor(255, 183, 77);
                        const double a = static_cast<double>(marker_top_a) / 255.0;
                        const int br = static_cast<int>(std::llround(26.0 * (1.0 - a) + base.red() * a));
                        const int bg = static_cast<int>(std::llround(29.0 * (1.0 - a) + base.green() * a));
                        const int bb = static_cast<int>(std::llround(36.0 * (1.0 - a) + base.blue() * a));
                        const int lum = (br * 299 + bg * 587 + bb * 114) / 1000;
                        label_col = (lum > 145) ? QColor(20, 24, 30) : QColor(240, 244, 248);
                    } else {
                        label_col = QColor(200, 208, 220);
                    }
                }
                p.setPen(label_col);
                p.drawText(x + 2, 0, lw + 4, kTopMargin, Qt::AlignLeft | Qt::AlignVCenter, label);
            }
        }
    }
    p.setPen(QColor(44, 50, 62));
    p.drawLine(0, kTopMargin - 1, w, kTopMargin - 1);

    // 3. Loop range indicator
    if (song_.loop_range_enabled && song_.loop_end_tick > song_.loop_start_tick) {
        const int lx1 = tickToX(song_.loop_start_tick);
        const int lx2 = tickToX(song_.loop_end_tick);
        if (lx2 > lx1) {
            p.fillRect(lx1, kTopMargin, lx2 - lx1, h - kTopMargin - 1, QColor(241, 196, 15, 36));
            p.fillRect(lx1, kTopMargin, lx2 - lx1, 2, QColor(241, 196, 15, 220));
        }
    }

    // 4. 16-track mini clip blocks (optional via Settings -> Overview Clips)
    const int lane_area_y = kTopMargin + 1;
    const int lane_area_h = std::max(1, h - lane_area_y - kBottomMargin);
    if (UiThemeManager::instance().showOverviewClips()) {
        for (const auto& clip : song_.clips) {
            const MidiBlock* blk = song_.findBlock(clip.block_id);
            const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
            const Tick eff = (clip.length_ticks > 0) ? clip.length_ticks : nat;
            const int x1 = tickToX(clip.start_tick);
            const int x2 = tickToX(clip.start_tick + eff);
            const int cw = std::max(2, x2 - x1);

            const int trk = std::clamp<int>(clip.track, 0, kNumChannels - 1);
            const int cy = lane_area_y + (trk * lane_area_h) / kNumChannels;
            const int ch = std::max(1, (lane_area_h + kNumChannels - 1) / kNumChannels);

            const bool is_drum = (clip.track == 9) || (blk && blk->default_channel == 9);
            const bool is_mel = blk && blk->is_melody;
            const bool is_alg = blk && !blk->processors().empty();
            const bool lane_muted = song_.isLaneMuted(clip.track, clip.lane);

            QColor c(77, 208, 225, 200);
            if (!blk) {
                c = QColor(239, 83, 80, 200);
            } else if (is_mel) {
                c = QColor(149, 117, 205, 220);
            } else if (is_drum) {
                c = QColor(224, 142, 121, 215);
            } else if (is_alg) {
                c = QColor(100, 181, 246, 210);
            }
            if (lane_muted) {
                c.setAlpha(70);
            }
            p.fillRect(x1, cy, cw, ch, c);
        }
    }

    // 4b. Read-only overlay previews for Global Volume (teal, 0..100%) & Tempo (amber, 40..240 BPM)
    if (!song_.global_volume_events.empty()) {
        p.setPen(QPen(QColor(56, 217, 169, 185), 1.5));
        const auto& gv = song_.global_volume_events;
        auto valY = [&](uint8_t pct) {
            return lane_area_y + lane_area_h -
                   (std::clamp<int>(pct, 0, 100) * lane_area_h) / 100;
        };
        for (size_t i = 0; i < gv.size(); ++i) {
            const int x1 = tickToX(gv[i].tick);
            const Tick next_t = (i + 1 < gv.size()) ? gv[i + 1].tick : total_ticks_;
            const int x2 = std::max(x1, tickToX(next_t));
            const int y = valY(gv[i].percent);
            p.drawLine(x1, y, x2, y);
            if (i + 1 < gv.size()) {
                p.drawLine(x2, y, x2, valY(gv[i + 1].percent));
            }
        }
    }
    if (!song_.tempo_nodes.empty()) {
        p.setPen(QPen(QColor(255, 183, 77, 200), 1.5));
        const auto& tn = song_.tempo_nodes;
        auto bpmY = [&](double bpm) {
            const double norm = std::clamp((bpm - 40.0) / 200.0, 0.0, 1.0);
            return lane_area_y + lane_area_h - static_cast<int>(std::llround(norm * lane_area_h));
        };
        if (tn.front().tick > 0) {
            const int bx1 = tickToX(0);
            const int bx2 = tickToX(tn.front().tick);
            const int by = bpmY(song_.bpm);
            p.drawLine(bx1, by, bx2, by);
            p.drawLine(bx2, by, bx2, bpmY(tn.front().bpm));
        }
        for (size_t i = 0; i < tn.size(); ++i) {
            const auto& cur = tn[i];
            const int x1 = tickToX(cur.tick);
            const int y_in = bpmY(cur.bpm);
            const double out_b = (cur.out_bpm >= 20.0) ? cur.out_bpm : cur.bpm;
            const int y_out = bpmY(out_b);
            if (cur.out_bpm >= 20.0 && y_in != y_out) {
                p.drawLine(x1, y_in, x1, y_out);
            }
            if (i + 1 >= tn.size()) {
                p.drawLine(x1, y_out, tickToX(total_ticks_), y_out);
            } else {
                const auto& nxt = tn[i + 1];
                const int x2 = std::max(x1, tickToX(nxt.tick));
                const int y_end = bpmY(nxt.bpm);
                if (cur.step_hold || nxt.tick <= cur.tick || std::fabs(nxt.bpm - out_b) < 0.05) {
                    p.drawLine(x1, y_out, x2, y_out);
                    if (y_end != y_out) {
                        p.drawLine(x2, y_out, x2, y_end);
                    }
                } else {
                    constexpr int kSegs = 12;
                    QPoint prev_pt(x1, y_out);
                    for (int s = 1; s <= kSegs; ++s) {
                        const double u = static_cast<double>(s) / static_cast<double>(kSegs);
                        const Tick t = cur.tick + static_cast<Tick>(
                            std::llround(u * static_cast<double>(nxt.tick - cur.tick)));
                        const double b = out_b + Song::evalTempoSegmentCurve(u, cur.curve_tension) * (nxt.bpm - out_b);
                        const QPoint pt(tickToX(t), bpmY(b));
                        p.drawLine(prev_pt, pt);
                        prev_pt = pt;
                    }
                }
            }
        }
    } else if (!song_.tempo_events.empty()) {
        p.setPen(QPen(QColor(255, 183, 77, 185), 1.5));
        const auto& te = song_.tempo_events;
        auto bpmY = [&](double bpm) {
            const double norm = std::clamp((bpm - 40.0) / 200.0, 0.0, 1.0);
            return lane_area_y + lane_area_h - static_cast<int>(std::llround(norm * lane_area_h));
        };
        for (size_t i = 0; i < te.size(); ++i) {
            const int x1 = tickToX(te[i].tick);
            const Tick next_t = (i + 1 < te.size()) ? te[i + 1].tick : total_ticks_;
            const int x2 = std::max(x1, tickToX(next_t));
            const int y = bpmY(te[i].bpm);
            p.drawLine(x1, y, x2, y);
            if (i + 1 < te.size()) {
                p.drawLine(x2, y, x2, bpmY(te[i + 1].bpm));
            }
        }
    }

    // 5. Dim outside viewport
    const int vx1 = tickToX(vis_start_tick_);
    const int vx2 = std::max(vx1 + 6, tickToX(vis_end_tick_));
    if (vx1 > 1) {
        p.fillRect(1, kTopMargin, vx1 - 1, h - kTopMargin - 1, QColor(0, 0, 0, 110));
    }
    if (vx2 < w - 1) {
        p.fillRect(vx2, kTopMargin, (w - 1) - vx2, h - kTopMargin - 1, QColor(0, 0, 0, 110));
    }

    // 4c. Timeline Markers & Vertical Divider Lines (drawn above outside dim so always crisp even when Extend is OFF)
    if (!song_.markers.empty()) {
        for (const auto& m : song_.markers) {
            const int mx = tickToX(m.tick);
            QColor mc = (m.color_rgb != 0)
                            ? QColor((m.color_rgb >> 16) & 0xFF,
                                     (m.color_rgb >> 8) & 0xFF,
                                     m.color_rgb & 0xFF)
                            : (m.name.empty() ? QColor(77, 208, 225) : QColor(255, 183, 77));
            if (m.show_vertical_line) {
                QColor lc = mc;
                lc.setAlpha(m.name.empty() ? 200 : 230);
                p.setPen(QPen(lc, 1.5, m.name.empty() ? Qt::DashLine : Qt::SolidLine));
                p.drawLine(mx, 0, mx, h - 1);
            }
            if (!m.name.empty()) {
                p.setPen(Qt::NoPen);
                p.setBrush(mc);
                QPolygon flag;
                flag << QPoint(mx, 0) << QPoint(mx + 6, 0) << QPoint(mx, 6);
                p.drawPolygon(flag);
            }
        }
    }

    // 5b. Viewport rectangle border (no interior fill) + edge zoom handles
    const auto& theme = UiThemeManager::instance();
    const QRect vp_rect(vx1, kTopMargin, std::min(w - 1, vx2) - vx1, h - kTopMargin - 1);
    const bool is_auto = (target_ == OverviewTarget::GlobalAutomation);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(theme.overviewBoxColor(), static_cast<qreal>(theme.overviewBoxLineWidth())));
    p.drawRect(vp_rect);
    if (is_auto) {
        p.setPen(QPen(QColor(38, 198, 218, 220), 1.0));
        p.drawRect(vp_rect.adjusted(2, 2, -2, -2));
        QFont tf = p.font();
        tf.setPointSize(6);
        tf.setBold(true);
        p.setFont(tf);
        p.fillRect(vx1 + 5, kTopMargin + 2, 24, 9, QColor(0, 96, 100, 220));
        p.setPen(Qt::white);
        p.drawText(vx1 + 6, kTopMargin + 2, 22, 9, Qt::AlignCenter, QStringLiteral("AUTO"));
    }

    // Distinct left/right zoom handle grips matching overview box theme color
    const QColor grip_col = theme.overviewBoxGripColor();
    p.fillRect(vx1, kTopMargin + 1, 4, h - kTopMargin - 3, grip_col);
    p.fillRect(std::min(w - 5, vx2 - 4), kTopMargin + 1, 4, h - kTopMargin - 3, grip_col);

    // 6. High-contrast Pos playhead line (bright halo + vivid crimson) + top triangle cap
    const int px = tickToX(playhead_tick_);
    p.setPen(QPen(QColor(255, 255, 255, 200), 4));
    p.drawLine(px, 2, px, h - 2);
    p.setPen(QPen(QColor(255, 23, 68), 2));
    p.drawLine(px, 1, px, h - 1);
    p.setBrush(QColor(255, 23, 68));
    p.setPen(Qt::NoPen);
    QPolygonF tri;
    tri << QPointF(px - 4, 0) << QPointF(px + 4, 0) << QPointF(px, 6);
    p.drawPolygon(tri);

    // Outer border
    p.setBrush(Qt::NoBrush);
    p.setPen(QColor(50, 56, 70));
    p.drawRect(0, 0, w - 1, h - 1);
}

void SongOverviewWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    const int x = static_cast<int>(std::llround(event->position().x()));
    const int vx1 = tickToX(vis_start_tick_);
    const int vx2 = tickToX(vis_end_tick_);
    const Tick click_tick = xToTick(x);

    press_x_ = x;
    press_tick_ = click_tick;
    drag_start_vis_ = vis_start_tick_;
    drag_end_vis_ = vis_end_tick_;

    const bool near_left = (std::abs(x - vx1) <= kEdgeHitPx) && (std::abs(x - vx1) <= std::abs(x - vx2));
    const bool near_right = !near_left && (std::abs(x - vx2) <= kEdgeHitPx);

    if (near_left) {
        drag_mode_ = DragMode::ResizeLeft;
        setCursor(Qt::SizeHorCursor);
    } else if (near_right) {
        drag_mode_ = DragMode::ResizeRight;
        setCursor(Qt::SizeHorCursor);
    } else if (x > vx1 + kEdgeHitPx && x < vx2 - kEdgeHitPx) {
        drag_mode_ = DragMode::PanPending;
    } else {
        drag_mode_ = DragMode::Seek;
        emit seekRequested(click_tick);
        const Tick span = std::max<Tick>(kMinViewportTicks, vis_end_tick_ - vis_start_tick_);
        const Tick centered = std::clamp<Tick>(click_tick - span / 2, 0,
                                               std::max<Tick>(0, total_ticks_ - span));
        emit viewportPanRequested(centered);
    }
    event->accept();
}

void SongOverviewWidget::mouseMoveEvent(QMouseEvent* event) {
    const int x = static_cast<int>(std::llround(event->position().x()));
    if (drag_mode_ == DragMode::None) {
        updateHoverCursor(x);
        const int hover_bar = static_cast<int>(xToTick(x) / kBarTicks) + 1;
        if (hover_bar != last_hover_bar_) {
            last_hover_bar_ = hover_bar;
            setToolTip(QStringLiteral(
                           "Bar %1 — Click to seek Pos  |  Drag box to pan  |  Drag box edges to zoom")
                           .arg(hover_bar));
        }
        return;
    }

    if (drag_mode_ == DragMode::ResizeLeft) {
        const Tick max_start = std::max<Tick>(0, drag_end_vis_ - kMinViewportTicks);
        const Tick new_start = std::clamp<Tick>(xToTick(x), 0, max_start);
        emit viewportRangeRequested(new_start, drag_end_vis_);
    } else if (drag_mode_ == DragMode::ResizeRight) {
        const Tick min_end = std::min<Tick>(total_ticks_, drag_start_vis_ + kMinViewportTicks);
        const Tick new_end = std::clamp<Tick>(xToTick(x), min_end, total_ticks_);
        emit viewportRangeRequested(drag_start_vis_, new_end);
    } else if (drag_mode_ == DragMode::PanPending) {
        if (std::abs(x - press_x_) > kPanDragThresholdPx) {
            drag_mode_ = DragMode::Pan;
            setCursor(Qt::ClosedHandCursor);
        }
    }

    if (drag_mode_ == DragMode::Pan) {
        const Tick span = std::max<Tick>(kMinViewportTicks, drag_end_vis_ - drag_start_vis_);
        const Tick delta = xToTick(x) - xToTick(press_x_);
        const Tick max_start = std::max<Tick>(0, total_ticks_ - span);
        const Tick new_start = std::clamp<Tick>(drag_start_vis_ + delta, 0, max_start);
        emit viewportPanRequested(new_start);
    } else if (drag_mode_ == DragMode::Seek) {
        emit seekRequested(xToTick(x));
    }
    event->accept();
}

void SongOverviewWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    if (drag_mode_ == DragMode::PanPending) {
        emit seekRequested(press_tick_);
    }
    drag_mode_ = DragMode::None;
    updateHoverCursor(static_cast<int>(std::llround(event->position().x())));
    event->accept();
}

void SongOverviewWidget::leaveEvent(QEvent* event) {
    if (drag_mode_ == DragMode::None) {
        unsetCursor();
    }
    QWidget::leaveEvent(event);
}

}  // namespace midiseq::gui
