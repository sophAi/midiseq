#include "PianoRollWidget.hpp"

#include "ScrollableToolbar.hpp"
#include "UiThemeManager.hpp"
#include "UndoCommands.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/TrackerProjection.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFocusEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

namespace midiseq::gui {

namespace {

std::optional<bool> g_remember_note_len;
Tick g_remembered_note_dur_ticks = 0;

constexpr int kKeyWidth = 60;
constexpr int kRulerHeight = 24;
constexpr int kRowHeight = 14;
constexpr int kNumPitches = 128;
constexpr int kResizeHandlePx = 7;

constexpr int kLaneDataVelocity = -1;
constexpr int kLaneDataPitchBend = -2;
constexpr int kLaneDataCustomCC = -3;

struct LanePreset {
    int data_id;
    const char* label;
};

constexpr LanePreset kLanePresets[] = {
    {kLaneDataVelocity, "Velocity"},
    {kLaneDataPitchBend, "Pitch Bend (-8192..+8191)"},
    {1, "CC1 Modulation"},
    {2, "CC2 Breath"},
    {5, "CC5 Portamento Time"},
    {11, "CC11 Expression"},
    {64, "CC64 Sustain Pedal"},
    {65, "CC65 Portamento On/Off"},
    {71, "CC71 Resonance"},
    {72, "CC72 Release Time"},
    {73, "CC73 Attack Time"},
    {74, "CC74 Brightness (Cutoff)"},
    {75, "CC75 Decay Time"},
    {76, "CC76 Vibrato Rate"},
    {77, "CC77 Vibrato Depth"},
    {78, "CC78 Vibrato Delay"},
    {91, "CC91 Reverb Send"},
    {93, "CC93 Chorus Send"},
    {94, "CC94 Variation Send"},
    {7, "CC7 Volume"},
    {10, "CC10 Pan"},
    {50, "CC50 FX Ctrl 1"},
    {51, "CC51 FX Ctrl 2"},
    {52, "CC52 FX Ctrl 3"},
    {53, "CC53 FX Ctrl 4"},
    {54, "CC54 FX Ctrl 5"},
    {55, "CC55 FX Ctrl 6"},
    {56, "CC56 FX Ctrl 7"},
    {57, "CC57 FX Ctrl 8"},
    {58, "CC58 FX Ctrl 9"},
    {59, "CC59 FX Ctrl 10"},
    {60, "CC60 FX Ctrl 11"},
    {kLaneDataCustomCC, "Custom CC..."},
};

const char* gmDrumName(int pitch) noexcept {
    switch (pitch) {
        case 35: return "Kick 2";
        case 36: return "Kick 1";
        case 37: return "Rimshot";
        case 38: return "Snare 1";
        case 39: return "Clap";
        case 40: return "Snare 2";
        case 41: return "LoFlTom";
        case 42: return "ClHat";
        case 43: return "HiFlTom";
        case 44: return "PedHat";
        case 45: return "LoTom";
        case 46: return "OpHat";
        case 47: return "MidTom";
        case 48: return "HiMidTm";
        case 49: return "Crash 1";
        case 50: return "HiTom";
        case 51: return "Ride 1";
        case 52: return "China";
        case 53: return "RideBel";
        case 56: return "Cowbell";
        case 57: return "Crash 2";
        default: return nullptr;
    }
}

bool isBlackKey(int pitch) noexcept {
    const int d = pitch % 12;
    return d == 1 || d == 3 || d == 6 || d == 8 || d == 10;
}

}  // namespace

// ===========================================================================
// Internal Note Canvas
// ===========================================================================
class LaneScrollArea final : public QScrollArea {
public:
    using QScrollArea::QScrollArea;
    void setRightViewportMargin(int right_px) {
        setViewportMargins(0, 0, right_px, 0);
    }
};

class PianoRollCanvas : public QWidget {
public:
    explicit PianoRollCanvas(PianoRollWidget* owner, QWidget* parent = nullptr)
        : QWidget(parent), owner_(owner) {
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
    }

    QSize sizeHint() const override {
        const auto* blk = owner_->currentBlock();
        const Tick len = (blk && blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
        const int w = kKeyWidth + static_cast<int>(std::ceil(len * owner_->pixelsPerTick())) + 60;
        const int vw = (owner_->note_scroll_ && owner_->note_scroll_->viewport())
                           ? owner_->note_scroll_->viewport()->width()
                           : 400;
        const int h = kRulerHeight + kNumPitches * kRowHeight;
        return {std::max({400, vw, w}), h};
    }

protected:
    void paintEvent(QPaintEvent* ev) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, false);

        const QRect dirty = ev ? ev->rect() : rect();
        const auto* blk = owner_->currentBlock();
        const Tick len = (blk && blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
        const double ppt = owner_->pixelsPerTick();
        const bool is_drum = blk && (blk->default_channel == 9);
        const bool show_scale = owner_->scale_hl_check_->isChecked() && !is_drum;
        const uint16_t sc_mask = scaleBitmask(owner_->song_.scale);
        const int root_key = owner_->song_.root_key % 12;

        // 1. Background rows (clipped to dirty rect)
        for (int pitch = 0; pitch < kNumPitches; ++pitch) {
            const int y = pitchToY(pitch);
            if (y + kRowHeight < std::max(kRulerHeight, dirty.top()) || y > dirty.bottom()) {
                continue;
            }
            const bool black = isBlackKey(pitch);
            const int deg = ((pitch - root_key) % 12 + 12) % 12;
            const bool in_scale = (sc_mask & (1u << deg)) != 0;

            QColor bg = black ? QColor(34, 38, 44) : QColor(42, 46, 54);
            if (show_scale && in_scale) {
                bg = (deg == 0) ? QColor(54, 62, 78) : QColor(47, 53, 64);
            }
            p.fillRect(kKeyWidth, y, width() - kKeyWidth, kRowHeight, bg);

            // Subtle horizontal divider (stronger on C notes)
            p.setPen((pitch % 12 == 0) ? QColor(88, 96, 112) : QColor(54, 58, 66));
            p.drawLine(kKeyWidth, y + kRowHeight - 1, width(), y + kRowHeight - 1);
        }

        // 2. Vertical grid lines (snap, beats, bars — clipped to dirty rect)
        const Tick snap = std::max<Tick>(120, owner_->snapGridTicks());
        const Tick vis_t_lo = std::max<Tick>(0, (xToTick(dirty.left()) / snap) * snap);
        const Tick vis_t_hi = std::min<Tick>(len, xToTick(dirty.right()) + snap);
        for (Tick t = vis_t_lo; t <= vis_t_hi; t += snap) {
            const int x = tickToX(t);
            const bool is_bar = (t % (4 * kPPQ) == 0);
            const bool is_beat = (t % kPPQ == 0);
            p.setPen(is_bar ? QColor(120, 130, 146)
                            : (is_beat ? QColor(80, 88, 102) : QColor(52, 58, 66)));
            p.drawLine(x, std::max(kRulerHeight, dirty.top()), x, std::min(height(), dirty.bottom() + 1));
        }

        // 3. Ghost notes (cached — no per-frame renderEffectiveNotes!)
        if (blk && owner_->ghost_notes_allowed_ && owner_->ghost_check_->isChecked()) {
            owner_->ensureGhostCache();
            p.setPen(QColor(210, 175, 95, 130));
            p.setBrush(QColor(235, 195, 100, 56));
            for (const auto& g : owner_->cached_ghost_notes_) {
                const int x = tickToX(g.start);
                const int w = std::max(3, static_cast<int>(std::llround((g.end - g.start) * ppt)));
                const int y = pitchToY(g.pitch);
                if (x + w < dirty.left() || x > dirty.right() || y + kRowHeight < dirty.top() || y > dirty.bottom()) {
                    continue;
                }
                p.drawRect(x, y + 2, w, kRowHeight - 4);
            }
        }

        // 4. Algorithmic rendered preview overlay (cached dashed cyan outline)
        const QColor accent = UiThemeManager::instance().focusAccentColor();
        if (blk && owner_->alg_overlay_check_->isChecked() && !blk->processors().empty()) {
            owner_->ensureAlgCache();
            QColor alg_edge = accent;
            alg_edge.setAlpha(175);
            QColor alg_fill = accent;
            alg_fill.setAlpha(36);
            QPen alg_pen(alg_edge, 1, Qt::DashLine);
            p.setPen(alg_pen);
            p.setBrush(alg_fill);
            for (const auto& n : owner_->cached_alg_notes_) {
                const int x = tickToX(n.start_tick);
                const int w = std::max(4, static_cast<int>(std::llround(n.duration_tick * ppt)));
                const int y = pitchToY(n.pitch);
                if (x + w < dirty.left() || x > dirty.right() || y + kRowHeight < dirty.top() || y > dirty.bottom()) {
                    continue;
                }
                p.drawRect(x, y + 1, w, kRowHeight - 2);
            }
        }

        // 5. Editable source notes
        Tick r_lo_t = 0;
        Tick r_hi_t = 0;
        int r_lo_p = 0;
        int r_hi_p = 0;
        const bool has_range = owner_->rangeBounds(r_lo_t, r_hi_t, r_lo_p, r_hi_p);

        if (blk) {
            for (const auto& n : blk->notes()) {
                const int x = tickToX(n.start_tick);
                const int w = std::max(5, static_cast<int>(std::llround(n.duration_tick * ppt)));
                const int y = pitchToY(n.pitch);
                const bool locked_sel = owner_->note_edit_mode_ && owner_->isNoteSelected(n.id);
                const Tick note_end = n.start_tick + std::max<Tick>(1, n.duration_tick);
                const bool in_marquee = !owner_->note_edit_mode_ && has_range &&
                                        n.pitch >= r_lo_p && n.pitch <= r_hi_p &&
                                        n.start_tick < r_hi_t && note_end > r_lo_t;
                const bool selected = (n.id == owner_->selected_note_id_);
                const int vel_tint = 90 + (static_cast<int>(n.velocity) * 140) / 127;
                QColor fill = selected
                                  ? QColor(255, 193, 7)
                                  : (is_drum ? QColor(vel_tint, 110, 72)
                                             : QColor(56, vel_tint, 128));
                QPen pen(selected ? QColor(255, 255, 255) : QColor(18, 24, 30));
                if (locked_sel) {
                    fill = QColor(255, 248, 225);
                    pen = QPen(QColor(255, 193, 7), 2);
                } else if (in_marquee) {
                    fill = fill.lighter(130);
                    pen = QPen(accent, 2);
                }
                p.setBrush(fill);
                p.setPen(pen);
                p.drawRect(x, y + 1, w, kRowHeight - 2);
            }
        }

        // 5b. Range Marquee + Keyboard grid cursor / Locked Transform highlight
        {
            if (has_range) {
                const int rx1 = tickToX(r_lo_t);
                const int rx2 = tickToX(r_hi_t);
                const int ry1 = pitchToY(r_hi_p);
                const int ry2 = pitchToY(r_lo_p) + kRowHeight;
                const QRect mrect(rx1, ry1, std::max(6, rx2 - rx1), std::max(kRowHeight, ry2 - ry1));
                if (owner_->note_edit_mode_) {
                    p.setBrush(QColor(255, 213, 79, 28));
                    p.setPen(QPen(QColor(255, 213, 79, 230), 2, Qt::DashLine));
                } else {
                    QColor m_fill = accent;
                    m_fill.setAlpha(44);
                    p.setBrush(m_fill);
                    p.setPen(QPen(accent, 2, Qt::DashLine));
                }
                p.drawRect(mrect);
            }

            const Tick step = owner_->keyboardStepTicks();
            const int cx = tickToX(owner_->cursor_tick_);
            const int cw = std::max(6, static_cast<int>(std::llround(static_cast<double>(step) * ppt)));
            const int cy = pitchToY(owner_->cursor_pitch_);
            if (owner_->note_edit_mode_) {
                if (blk) {
                    for (uint64_t sid : owner_->selected_note_ids_) {
                        if (const auto* sn = blk->findNote(sid)) {
                            const int sx = tickToX(sn->start_tick);
                            const int sw = std::max(5, static_cast<int>(std::llround(sn->duration_tick * ppt)));
                            const int sy = pitchToY(sn->pitch);
                            p.setBrush(Qt::NoBrush);
                            p.setPen(QPen(QColor(255, 255, 255), 2));
                            p.drawRect(sx - 1, sy, sw + 2, kRowHeight);
                        }
                    }
                }
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(QColor(255, 193, 7, 220), 1, Qt::DashLine));
                p.drawRect(cx, cy, cw, kRowHeight - 1);
            } else {
                const bool focused = hasFocus();
                QColor c_fill = accent;
                c_fill.setAlpha(focused ? 48 : 22);
                QColor c_edge = accent;
                c_edge.setAlpha(focused ? 255 : 130);
                p.setBrush(c_fill);
                p.setPen(QPen(c_edge, 2));
                p.drawRect(cx, cy, cw, kRowHeight - 1);
            }

            if (!owner_->len_num_buf_.isEmpty()) {
                int bx = cx + cw + 6;
                int by = cy - 3;
                if (blk && owner_->selected_note_id_ != 0) {
                    if (const auto* sn = blk->findNote(owner_->selected_note_id_)) {
                        bx = tickToX(sn->start_tick) +
                             std::max(10, static_cast<int>(std::llround(sn->duration_tick * ppt))) + 6;
                        by = pitchToY(sn->pitch) - 3;
                    }
                }
                const QString badge = QStringLiteral("Len: %1_").arg(owner_->len_num_buf_);
                QFont bf = p.font();
                bf.setBold(true);
                bf.setPointSize(9);
                p.setFont(bf);
                const QFontMetrics fm(bf);
                const int bw = fm.horizontalAdvance(badge) + 12;
                const int bh = fm.height() + 4;
                if (bx + bw > width() - 4) {
                    bx = std::max(kKeyWidth + 2, cx - bw - 6);
                }
                by = std::clamp(by, kRulerHeight + 2, std::max(kRulerHeight + 2, height() - bh - 2));
                const QRect br(bx, by, bw, bh);
                p.fillRect(br, QColor(24, 34, 48, 238));
                p.setPen(QPen(QColor(255, 213, 79), 1.5));
                p.drawRect(br);
                p.setPen(QColor(255, 243, 196));
                p.drawText(br, Qt::AlignCenter, badge);
            }
        }

        // 6. Top bar/beat ruler
        p.fillRect(0, 0, width(), kRulerHeight, QColor(26, 30, 36));
        p.setPen(QColor(210, 218, 230));
        QFont rf = p.font();
        rf.setPointSize(8);
        p.setFont(rf);
        for (Tick t = 0; t <= len; t += kPPQ) {
            const int x = tickToX(t);
            const bool is_bar = (t % (4 * kPPQ) == 0);
            p.setPen(is_bar ? QColor(180, 190, 205) : QColor(90, 98, 112));
            p.drawLine(x, is_bar ? 4 : 14, x, kRulerHeight);
            if (is_bar) {
                const int bar_offset = static_cast<int>(owner_->clip_start_tick_ / (4 * kPPQ));
                const int bar = bar_offset + static_cast<int>(t / (4 * kPPQ)) + 1;
                p.setPen(QColor(230, 235, 242));
                p.drawText(x + 4, kRulerHeight - 7, QString::number(bar));
            }
        }
        p.setPen(QColor(80, 88, 102));
        p.drawLine(0, kRulerHeight - 1, width(), kRulerHeight - 1);

        // 7. Left keyboard / GM drum map gutter
        p.fillRect(0, kRulerHeight, kKeyWidth, height() - kRulerHeight, QColor(28, 32, 38));
        QFont kf = p.font();
        kf.setPointSize(7);
        p.setFont(kf);
        for (int pitch = 0; pitch < kNumPitches; ++pitch) {
            const int y = pitchToY(pitch);
            if (y + kRowHeight < kRulerHeight || y > height()) {
                continue;
            }
            const bool black = isBlackKey(pitch);
            p.fillRect(0, y, kKeyWidth - 1, kRowHeight - 1,
                       black ? QColor(42, 46, 52) : QColor(232, 235, 240));
            p.setPen(black ? QColor(210, 214, 220) : QColor(30, 34, 40));

            if (is_drum) {
                const char* dname = gmDrumName(pitch);
                if (dname) {
                    p.fillRect(0, y, kKeyWidth - 1, kRowHeight - 1, QColor(62, 68, 78));
                    p.setPen(QColor(240, 242, 245));
                    p.drawText(3, y + kRowHeight - 3, QString::fromLatin1(dname));
                } else {
                    p.drawText(4, y + kRowHeight - 3, QString::number(pitch));
                }
            } else if (pitch % 12 == 0) {
                p.drawText(4, y + kRowHeight - 3,
                           QString::fromStdString(TrackerProjection::formatNoteName(static_cast<uint8_t>(pitch))));
            }
        }
        p.setPen(QColor(16, 18, 22));
        p.drawLine(kKeyWidth - 1, 0, kKeyWidth - 1, height());

        // 8. Step Input cursor (cyan dashed vertical line)
        if (owner_->step_cursor_tick_ >= 0 && owner_->step_cursor_tick_ <= len) {
            const int sx = tickToX(owner_->step_cursor_tick_);
            p.setPen(QPen(QColor(38, 198, 218), 2, Qt::DashLine));
            p.drawLine(sx, 0, sx, height());
        }

        // 9. Red Position line + ruler marker triangle
        if (owner_->playhead_tick_ >= 0 && owner_->playhead_tick_ <= len) {
            const int px = tickToX(owner_->playhead_tick_);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(255, 82, 82));
            QPolygon marker;
            marker << QPoint(px - 4, 0) << QPoint(px + 4, 0) << QPoint(px, 7);
            p.drawPolygon(marker);
            p.setPen(QPen(QColor(255, 82, 82), 2));
            p.drawLine(px, 0, px, height());
        }
    }

    void mousePressEvent(QMouseEvent* ev) override {
        setFocus();
        auto* blk = owner_->currentBlock();
        if (!blk) {
            return;
        }

        if (ev->button() == Qt::LeftButton && !owner_->len_num_buf_.isEmpty()) {
            owner_->commitLengthInputBuffer(false);
            return;
        }

        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());
        if (my < kRulerHeight) {
            if (mx >= kKeyWidth && ev->button() == Qt::LeftButton) {
                Tick local = owner_->snapTickNearest(xToTick(mx));
                if (blk->length_ticks > 0) {
                    local = std::min<Tick>(local, std::max<Tick>(0, blk->length_ticks - 1));
                }
                emit owner_->seekRequested(owner_->clip_start_tick_ + local);
            }
            return;
        }
        const int pitch = yToPitch(my);
        if (pitch < 0 || pitch > 127) {
            return;
        }

        // Piano gutter click: preview note
        if (mx < kKeyWidth) {
            emit owner_->previewNoteRequested(blk->default_channel, static_cast<uint8_t>(pitch), 100);
            return;
        }

        const uint64_t hit_id = hitTestNote(mx, my, drag_resize_edge_);
        if (ev->button() == Qt::RightButton) {
            if (hit_id != 0) {
                owner_->deleteNoteProgrammatic(hit_id);
            }
            return;
        }

        if (ev->button() != Qt::LeftButton) {
            return;
        }

        if (owner_->note_edit_mode_) {
            owner_->commitKeyboardNoteEdit();
        }

        if (hit_id != 0) {
            owner_->clearRangeSelection();
            owner_->selected_note_id_ = hit_id;
            owner_->mouse_note_selected_ = true;
            owner_->len_num_buf_.clear();
            const auto* n = blk->findNote(hit_id);
            if (!n) return;
            owner_->cursor_tick_ = n->start_tick;
            owner_->cursor_pitch_ = n->pitch;
            owner_->updateKeyboardReadout();
            before_drag_ = *blk;
            drag_note_id_ = hit_id;
            drag_start_tick_ = n->start_tick;
            drag_start_dur_ = n->duration_tick;
            drag_start_pitch_ = n->pitch;
            drag_anchor_tick_ = xToTick(mx);
            drag_anchor_mx_ = mx;
            drag_anchor_my_ = my;
            drag_moved_ = false;
            drag_mode_ = drag_resize_edge_ ? DragMode::Resize : DragMode::Move;
            const uint8_t preview_ch = (owner_->channel_ >= 0 && owner_->channel_ < kNumChannels)
                                           ? static_cast<uint8_t>(owner_->channel_)
                                           : n->channel;
            emit owner_->previewNoteRequested(preview_ch, n->pitch, n->velocity);
            update();
        } else {
            Tick snapped_start = owner_->snapTick(xToTick(mx));
            if (blk->length_ticks > 0 && snapped_start >= blk->length_ticks) {
                snapped_start = std::max<Tick>(0, blk->length_ticks - 1);
            }
            if ((ev->modifiers() & Qt::ShiftModifier) != 0) {
                owner_->mouse_note_selected_ = false;
                owner_->len_num_buf_.clear();
                if (!owner_->has_range_sel_) {
                    owner_->sel_anchor_tick_ = owner_->cursor_tick_;
                    owner_->sel_anchor_pitch_ = owner_->cursor_pitch_;
                    owner_->has_range_sel_ = true;
                }
                owner_->cursor_tick_ = snapped_start;
                owner_->cursor_pitch_ = pitch;
                drag_mode_ = DragMode::MarqueeSelect;
                owner_->updateKeyboardReadout();
                update();
                return;
            }
            had_range_on_press_ = owner_->has_range_sel_;
            owner_->clearRangeSelection();
            owner_->mouse_note_selected_ = false;
            owner_->len_num_buf_.clear();
            drag_anchor_mx_ = mx;
            drag_anchor_my_ = my;
            drag_anchor_tick_ = snapped_start;
            drag_anchor_pitch_ = pitch;
            owner_->cursor_tick_ = snapped_start;
            owner_->cursor_pitch_ = pitch;
            drag_mode_ = DragMode::EmptyPending;
            owner_->updateKeyboardReadout();
            update();
        }
    }

    void mouseMoveEvent(QMouseEvent* ev) override;

    void mouseReleaseEvent(QMouseEvent*) override {
        if (drag_mode_ == DragMode::None) {
            return;
        }
        auto* blk = owner_->currentBlock();
        const DragMode finished = drag_mode_;
        const uint64_t note_id = drag_note_id_;
        drag_mode_ = DragMode::None;
        drag_note_id_ = 0;

        if (finished == DragMode::MarqueeSelect) {
            owner_->updateKeyboardReadout();
            update();
            return;
        }
        if (finished == DragMode::EmptyPending) {
            if (!had_range_on_press_ && blk) {
                MidiBlock before = *blk;
                const Tick start = drag_anchor_tick_;
                Tick def_dur = (PianoRollWidget::rememberLastNoteLength() &&
                                PianoRollWidget::rememberedNoteDurationTicks() > 0)
                                   ? PianoRollWidget::rememberedNoteDurationTicks()
                                   : std::max<Tick>(120, owner_->snapGridTicks());
                if (blk->length_ticks > 0 && start + def_dur > blk->length_ticks) {
                    def_dur = std::max<Tick>(1, blk->length_ticks - start);
                }
                const int note_ch = (owner_->channel_ >= 0 && owner_->channel_ < kNumChannels)
                                        ? owner_->channel_
                                        : static_cast<int>(blk->default_channel);
                MidiBlock after = *blk;
                const uint64_t new_id = after.addNote(
                    start, def_dur, static_cast<uint8_t>(std::clamp(drag_anchor_pitch_, 0, 127)),
                    100, 0, note_ch);
                owner_->selected_note_id_ = new_id;
                owner_->mouse_note_selected_ = true;
                owner_->len_num_buf_.clear();
                owner_->commitEdit(std::move(before), after, QStringLiteral("Add Note"));
                emit owner_->previewNoteRequested(
                    static_cast<uint8_t>(note_ch),
                    static_cast<uint8_t>(std::clamp(drag_anchor_pitch_, 0, 127)),
                    100);
            }
            had_range_on_press_ = false;
            owner_->updateKeyboardReadout();
            update();
            return;
        }

        if (blk) {
            const auto* n = blk->findNote(note_id);
            if (!n || (n->start_tick == drag_start_tick_ &&
                       n->duration_tick == drag_start_dur_ &&
                       n->pitch == drag_start_pitch_)) {
                // Plain click without change: skip undo entry and avoid flushing active playback.
                return;
            }
            const MidiBlock after = *blk;
            if (finished == DragMode::Resize || finished == DragMode::Move) {
                PianoRollWidget::setRememberedNoteDurationTicks(n->duration_tick);
            }
            const QString desc = (finished == DragMode::Resize)
                                     ? QStringLiteral("Resize Note")
                                     : QStringLiteral("Move Note");
            owner_->commitEdit(std::move(before_drag_), after, desc);
        }
    }

    bool event(QEvent* ev) override {
        if (ev->type() == QEvent::ShortcutOverride) {
            auto* ke = static_cast<QKeyEvent*>(ev);
            const auto mods = ke->modifiers();
            const bool ctrl = (mods & Qt::ControlModifier) != 0;
            const bool alt = (mods & Qt::AltModifier) != 0;
            if (ctrl && !alt && ke->key() == Qt::Key_C) {
                ke->accept();
                return true;
            }
            if (!ctrl && !alt) {
                const int k = ke->key();
                const bool keypad = (mods & Qt::KeypadModifier) != 0;
                const bool claim_keypad =
                    keypad && (k == Qt::Key_0 || k == Qt::Key_Period ||
                               k == Qt::Key_Insert || k == Qt::Key_Delete ||
                               k == Qt::Key_Plus || k == Qt::Key_Minus ||
                               k == Qt::Key_Asterisk || k == Qt::Key_Slash ||
                               k == Qt::Key_Enter ||
                               k == Qt::Key_1 || k == Qt::Key_2 || k == Qt::Key_3 ||
                               k == Qt::Key_4 || k == Qt::Key_6 || k == Qt::Key_7 ||
                               k == Qt::Key_8 || k == Qt::Key_9);
                const bool claim_top_digits = !keypad && (k >= Qt::Key_0 && k <= Qt::Key_9);
                const bool claim_qwerty =
                    !keypad && (PianoRollWidget::qwertyKeyToSemitoneOffset(k) >= 0);
                const bool claim_oct =
                    !keypad && (k == Qt::Key_BracketLeft || k == Qt::Key_BracketRight);
                const bool claim_edit =
                    (k == Qt::Key_Insert || k == Qt::Key_Delete || k == Qt::Key_Backspace ||
                     k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_Escape ||
                     k == Qt::Key_Plus || k == Qt::Key_Equal || k == Qt::Key_Minus ||
                     k == Qt::Key_Asterisk ||
                     k == Qt::Key_Up || k == Qt::Key_Down || k == Qt::Key_Left || k == Qt::Key_Right ||
                     k == Qt::Key_PageUp || k == Qt::Key_PageDown ||
                     k == Qt::Key_Home || k == Qt::Key_End);
                if (claim_keypad || claim_top_digits || claim_qwerty || claim_oct || claim_edit) {
                    ke->accept();
                    return true;
                }
            }
        }
        return QWidget::event(ev);
    }

    void focusInEvent(QFocusEvent* ev) override {
        update();
        QWidget::focusInEvent(ev);
    }

    void focusOutEvent(QFocusEvent* ev) override {
        if (!owner_->len_num_buf_.isEmpty()) {
            owner_->commitLengthInputBuffer(false);
        }
        if (owner_->note_edit_mode_) {
            owner_->commitKeyboardNoteEdit();
        }
        update();
        QWidget::focusOutEvent(ev);
    }

    void keyPressEvent(QKeyEvent* ev) override {
        if (owner_->handleKeyInput(ev->key(), ev->modifiers())) {
            ev->accept();
            return;
        }
        QWidget::keyPressEvent(ev);
    }

private:
    enum class DragMode { None, Move, Resize, EmptyPending, MarqueeSelect };

    int tickToX(Tick tick) const noexcept {
        return kKeyWidth + static_cast<int>(std::llround(static_cast<double>(tick) * owner_->pixelsPerTick()));
    }

    Tick xToTick(int x) const noexcept {
        const double ppt = owner_->pixelsPerTick();
        if (ppt <= 0.0) return 0;
        return std::max<Tick>(0, static_cast<Tick>(std::llround(static_cast<double>(x - kKeyWidth) / ppt)));
    }

    int pitchToY(int pitch) const noexcept {
        return kRulerHeight + (127 - pitch) * kRowHeight;
    }

    int yToPitch(int y) const noexcept {
        return 127 - ((y - kRulerHeight) / kRowHeight);
    }

    uint64_t hitTestNote(int mx, int my, bool& on_right_edge) const {
        on_right_edge = false;
        const auto* blk = owner_->currentBlock();
        if (!blk) return 0;
        const double ppt = owner_->pixelsPerTick();
        // Reverse scan so topmost note wins.
        const auto& notes = blk->notes();
        for (size_t i = notes.size(); i > 0; --i) {
            const auto& n = notes[i - 1];
            const int x = tickToX(n.start_tick);
            const int w = std::max(5, static_cast<int>(std::llround(n.duration_tick * ppt)));
            const int y = pitchToY(n.pitch);
            if (mx >= x && mx <= x + w && my >= y && my < y + kRowHeight) {
                on_right_edge = (mx >= x + w - kResizeHandlePx);
                return n.id;
            }
        }
        return 0;
    }

    PianoRollWidget* owner_ = nullptr;
    DragMode drag_mode_ = DragMode::None;
    bool drag_resize_edge_ = false;
    uint64_t drag_note_id_ = 0;
    Tick drag_start_tick_ = 0;
    Tick drag_start_dur_ = 0;
    Tick drag_anchor_tick_ = 0;
    int drag_anchor_mx_ = 0;
    int drag_anchor_my_ = 0;
    int drag_anchor_pitch_ = 60;
    bool had_range_on_press_ = false;
    bool drag_moved_ = false;
    int drag_start_pitch_ = 60;
    MidiBlock before_drag_;
};

// ===========================================================================
// Internal Controller Lane Canvas (Velocity / Pitch Bend / CC 0..127)
// ===========================================================================
class ControllerLaneCanvas : public QWidget {
public:
    explicit ControllerLaneCanvas(PianoRollWidget* owner, QWidget* parent = nullptr)
        : QWidget(parent), owner_(owner) {
        setMinimumHeight(80);
        setMouseTracking(true);
        setFocusPolicy(Qt::ClickFocus);
    }

    QSize sizeHint() const override {
        const auto* blk = owner_->currentBlock();
        const Tick len = (blk && blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
        const int w = kKeyWidth + static_cast<int>(std::ceil(len * owner_->pixelsPerTick())) + 60;
        const int vw = (owner_->note_scroll_ && owner_->note_scroll_->viewport())
                           ? owner_->note_scroll_->viewport()->width()
                           : 400;
        return {std::max({400, vw, w}), 92};
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(28, 32, 38));

        const auto mode = owner_->controllerLaneMode();
        const uint8_t cc_num = owner_->activeCcNumber();
        const int h = height();
        const int mid_y = h / 2;

        // Left label gutter
        p.fillRect(0, 0, kKeyWidth, h, QColor(22, 25, 30));
        QFont f = p.font();
        f.setPointSize(8);
        p.setFont(f);
        p.setPen(QColor(210, 218, 232));
        const QString lane_title = (mode == ControllerLaneMode::Velocity)
                                       ? QStringLiteral("Vel")
                                       : ((mode == ControllerLaneMode::PitchBend)
                                              ? QStringLiteral("PB")
                                              : QStringLiteral("CC%1").arg(cc_num));
        p.drawText(5, mid_y + 4, lane_title);

        // Gutter scale labels
        QFont sf = p.font();
        sf.setPointSize(6);
        p.setFont(sf);
        p.setPen(QColor(135, 145, 160));
        if (mode == ControllerLaneMode::PitchBend) {
            p.drawText(34, 10, QStringLiteral("+8k"));
            p.drawText(42, mid_y + 3, QStringLiteral("0"));
            p.drawText(35, h - 4, QStringLiteral("-8k"));
        } else if (mode == ControllerLaneMode::ControlChange) {
            const int max_v = owner_->activeCcMaxValue();
            const QString top_s = QString::number(max_v);
            const QString mid_s = QString::number(max_v / 2);
            p.drawText(QRect(28, 1, kKeyWidth - 32, 12), Qt::AlignRight | Qt::AlignTop, top_s);
            p.drawText(QRect(28, mid_y - 6, kKeyWidth - 32, 12), Qt::AlignRight | Qt::AlignVCenter, mid_s);
            p.drawText(QRect(28, h - 13, kKeyWidth - 32, 12), Qt::AlignRight | Qt::AlignBottom, QStringLiteral("0"));
        } else {
            p.drawText(36, 10, QStringLiteral("127"));
            p.drawText(40, mid_y + 3, QStringLiteral("64"));
            p.drawText(44, h - 4, QStringLiteral("0"));
        }
        p.setPen(QColor(16, 18, 22));
        p.drawLine(kKeyWidth - 1, 0, kKeyWidth - 1, h);

        const auto* blk = owner_->currentBlock();
        if (!blk) {
            return;
        }
        const Tick len = (blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);

        // Horizontal guides
        if (mode == ControllerLaneMode::PitchBend) {
            p.setPen(QColor(46, 52, 60));
            const int half_usable = std::max(1, h / 2 - 4);
            p.drawLine(kKeyWidth, mid_y - half_usable / 2, width(), mid_y - half_usable / 2);
            p.drawLine(kKeyWidth, mid_y + half_usable / 2, width(), mid_y + half_usable / 2);
            p.setPen(QColor(102, 114, 130));
            p.drawLine(kKeyWidth, mid_y, width(), mid_y);
        } else if (mode == ControllerLaneMode::ControlChange && owner_->activeCcMaxValue() < 127) {
            const int max_v = owner_->activeCcMaxValue();
            const int step = (max_v <= 12) ? 1 : ((max_v <= 24) ? 2 : 4);
            p.setPen(QColor(46, 52, 60));
            for (int v = step; v < max_v; v += step) {
                const int y = ccValueToY(v);
                p.drawLine(kKeyWidth, y, width(), y);
            }
        } else {
            p.setPen(QColor(46, 52, 60));
            for (int pct : {25, 50, 75}) {
                const int y = h - (h * pct) / 100;
                p.drawLine(kKeyWidth, y, width(), y);
            }
        }

        // Vertical beat/bar lines
        for (Tick t = 0; t <= len; t += kPPQ) {
            const int x = tickToX(t);
            p.setPen((t % (4 * kPPQ) == 0) ? QColor(88, 96, 110) : QColor(48, 54, 62));
            p.drawLine(x, 0, x, h);
        }

        const QColor accent = UiThemeManager::instance().focusAccentColor();
        if (mode == ControllerLaneMode::Velocity) {
            // Velocity bars
            for (const auto& n : blk->notes()) {
                const int x = tickToX(n.start_tick);
                const int bar_h = std::max(4, ((h - 8) * static_cast<int>(n.velocity)) / 127);
                const bool sel = (n.id == owner_->selected_note_id_);
                p.setPen(Qt::NoPen);
                p.setBrush(sel ? QColor(255, 193, 7) : accent);
                p.drawRect(x - 2, h - bar_h - 2, 5, bar_h);
            }
        } else if (mode == ControllerLaneMode::PitchBend) {
            const auto& pbs = blk->pitchBendEvents();
            if (!owner_->selected_lane_ticks_.empty()) {
                Tick min_st = owner_->selected_lane_ticks_.front();
                Tick max_st = min_st;
                for (Tick st : owner_->selected_lane_ticks_) {
                    min_st = std::min(min_st, st);
                    max_st = std::max(max_st, st);
                }
                const int sx1 = tickToX(min_st) - 3;
                const int sx2 = tickToX(max_st) + 3;
                p.fillRect(sx1, 0, std::max(6, sx2 - sx1), h, QColor(255, 213, 79, 28));
            }
            if (!pbs.empty()) {
                for (size_t i = 0; i < pbs.size(); ++i) {
                    const auto& ev = pbs[i];
                    const int x1 = tickToX(ev.tick);
                    const Tick end_tick = (i + 1 < pbs.size()) ? pbs[i + 1].tick : len;
                    const int x2 = std::max(x1 + 1, tickToX(std::max(ev.tick, end_tick)));
                    const int y = pbValueToY(ev.value);
                    if (ev.value > 0) {
                        p.fillRect(x1, y, x2 - x1, mid_y - y, QColor(64, 212, 168, 76));
                        p.setPen(QColor(64, 212, 168));
                    } else if (ev.value < 0) {
                        p.fillRect(x1, mid_y, x2 - x1, y - mid_y, QColor(245, 158, 66, 76));
                        p.setPen(QColor(245, 158, 66));
                    } else {
                        p.setPen(QColor(170, 182, 198));
                    }
                    p.drawLine(x1, y, x2, y);
                    if (i + 1 < pbs.size()) {
                        const int next_y = pbValueToY(pbs[i + 1].value);
                        p.drawLine(x2, y, x2, next_y);
                    }
                    const bool is_sel = isTickSelected(ev.tick);
                    if (is_sel) {
                        p.setBrush(QColor(255, 213, 79));
                        p.setPen(QPen(Qt::white, 1));
                        p.drawEllipse(QPoint(x1, y), 4, 4);
                    } else {
                        p.setBrush(p.pen().color());
                        p.setPen(Qt::NoPen);
                        p.drawEllipse(QPoint(x1, y), 2, 2);
                    }
                }
            }
        } else {
            // ControlChange stepped-hold curve
            if (!owner_->selected_lane_ticks_.empty()) {
                Tick min_st = owner_->selected_lane_ticks_.front();
                Tick max_st = min_st;
                for (Tick st : owner_->selected_lane_ticks_) {
                    min_st = std::min(min_st, st);
                    max_st = std::max(max_st, st);
                }
                const int sx1 = tickToX(min_st) - 3;
                const int sx2 = tickToX(max_st) + 3;
                p.fillRect(sx1, 0, std::max(6, sx2 - sx1), h, QColor(255, 213, 79, 28));
            }
            std::vector<const CCEvent*> filtered;
            filtered.reserve(blk->ccEvents().size());
            for (const auto& ev : blk->ccEvents()) {
                if (ev.cc_number == cc_num) {
                    filtered.push_back(&ev);
                }
            }
            if (!filtered.empty()) {
                const int bottom_y = h - 2;
                const bool show_dummy_labels = owner_->isBoundDummyCc(cc_num);
                QFont lbl_font = p.font();
                lbl_font.setPointSize(7);
                for (size_t i = 0; i < filtered.size(); ++i) {
                    const auto* ev = filtered[i];
                    const int x1 = tickToX(ev->tick);
                    const Tick end_tick = (i + 1 < filtered.size()) ? filtered[i + 1]->tick : len;
                    const int x2 = std::max(x1 + 1, tickToX(std::max(ev->tick, end_tick)));
                    const int y = ccValueToY(ev->value);
                    QColor cc_fill = accent;
                    cc_fill.setAlpha(68);
                    p.fillRect(x1, y, x2 - x1, std::max(0, bottom_y - y), cc_fill);
                    p.setPen(accent);
                    p.drawLine(x1, y, x2, y);
                    if (i + 1 < filtered.size()) {
                        const int next_y = ccValueToY(filtered[i + 1]->value);
                        p.drawLine(x2, y, x2, next_y);
                    }
                    if (show_dummy_labels && (x2 - x1) >= 26) {
                        const QString decoded = owner_->activeCcValueLabel(ev->value);
                        if (!decoded.isEmpty()) {
                            p.setFont(lbl_font);
                            p.setPen(QColor(235, 245, 255));
                            const int avail_w = (x2 - x1) - 6;
                            const QString elided = p.fontMetrics().elidedText(
                                decoded, Qt::ElideRight, avail_w);
                            const int text_y = (y >= 16) ? (y - 13) : 2;
                            p.drawText(QRect(x1 + 3, text_y, avail_w, 12),
                                       Qt::AlignLeft | Qt::AlignVCenter, elided);
                        }
                    }
                    const bool is_sel = isTickSelected(ev->tick);
                    if (is_sel) {
                        p.setBrush(QColor(255, 213, 79));
                        p.setPen(QPen(Qt::white, 1));
                        p.drawEllipse(QPoint(x1, y), 4, 4);
                    } else {
                        p.setBrush(accent.lighter(120));
                        p.setPen(Qt::NoPen);
                        p.drawEllipse(QPoint(x1, y), 2, 2);
                    }
                }
            }
        }

        // Live curve preview line
        if (drag_mode_ == DragMode::Ramp) {
            QPen rpen(QColor(255, 224, 130), 2, Qt::DashLine);
            p.setPen(rpen);
            const Tick t1 = ramp_start_tick_;
            const Tick t2 = ramp_cur_tick_;
            const int v1 = ramp_start_val_;
            const int v2 = ramp_cur_val_;
            if (active_curve_mode_ == ControllerDrawMode::StepHold) {
                const int x1 = tickToX(t1);
                const int y1 = valueToY(v1, mode);
                const int x2 = tickToX(t2);
                const int y2 = valueToY(v2, mode);
                p.drawLine(x1, y1, x2, y1);
                p.drawLine(x2, y1, x2, y2);
            } else {
                const bool rev = (t1 > t2);
                const Tick lo_t = rev ? t2 : t1;
                const Tick hi_t = rev ? t1 : t2;
                const int lo_v = rev ? v2 : v1;
                const int hi_v = rev ? v1 : v2;
                constexpr int kSegs = 32;
                QPoint prev_pt(tickToX(lo_t), valueToY(lo_v, mode));
                for (int i = 1; i <= kSegs; ++i) {
                    const double u = static_cast<double>(i) / static_cast<double>(kSegs);
                    const double f = PianoRollWidget::evalControllerCurve(
                        active_curve_mode_, u, drag_tension_);
                    const Tick t = static_cast<Tick>(std::llround(lo_t + u * static_cast<double>(hi_t - lo_t)));
                    const int v = static_cast<int>(std::llround(lo_v + f * static_cast<double>(hi_v - lo_v)));
                    const QPoint pt(tickToX(t), valueToY(v, mode));
                    p.drawLine(prev_pt, pt);
                    prev_pt = pt;
                }
            }
            p.setBrush(QColor(255, 224, 130));
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPoint(tickToX(t1), valueToY(v1, mode)), 3, 3);
            p.drawEllipse(QPoint(tickToX(t2), valueToY(v2, mode)), 3, 3);
        }

        // Marquee selection box
        if (drag_mode_ == DragMode::Marquee) {
            const QRect box = QRect(marquee_start_, marquee_cur_).normalized();
            QColor m_fill = accent;
            m_fill.setAlpha(45);
            p.fillRect(box, m_fill);
            p.setPen(QPen(accent, 1, Qt::DashLine));
            p.drawRect(box);
        }

        // Live playhead line
        if (owner_->playhead_tick_ >= 0 && owner_->playhead_tick_ <= len) {
            const int px = tickToX(owner_->playhead_tick_);
            p.setPen(QPen(QColor(255, 82, 82), 2));
            p.drawLine(px, 0, px, h);
        }
    }

    bool event(QEvent* ev) override {
        if (ev->type() == QEvent::ShortcutOverride && !owner_->selected_lane_ticks_.empty()) {
            auto* ke = static_cast<QKeyEvent*>(ev);
            const bool ctrl = (ke->modifiers() & Qt::ControlModifier) != 0;
            const bool alt = (ke->modifiers() & Qt::AltModifier) != 0;
            const int k = ke->key();
            if (!ctrl && !alt &&
                (k == Qt::Key_Left || k == Qt::Key_Right ||
                 k == Qt::Key_Up || k == Qt::Key_Down ||
                 k == Qt::Key_Delete || k == Qt::Key_Backspace ||
                 k == Qt::Key_Escape)) {
                ke->accept();
                return true;
            }
        }
        return QWidget::event(ev);
    }

    void keyPressEvent(QKeyEvent* ev) override {
        const auto mode = owner_->controllerLaneMode();
        if (mode == ControllerLaneMode::Velocity || owner_->selected_lane_ticks_.empty()) {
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
        switch (ev->key()) {
            case Qt::Key_Left:
                owner_->nudgeSelectedControllerEvents(-(shift ? owner_->effectiveControllerStepTicks() : 30), 0);
                ev->accept();
                return;
            case Qt::Key_Right:
                owner_->nudgeSelectedControllerEvents(shift ? owner_->effectiveControllerStepTicks() : 30, 0);
                ev->accept();
                return;
            case Qt::Key_Up: {
                const int dv = (mode == ControllerLaneMode::PitchBend) ? (shift ? 512 : 64) : (shift ? 10 : 1);
                owner_->nudgeSelectedControllerEvents(0, dv);
                ev->accept();
                return;
            }
            case Qt::Key_Down: {
                const int dv = (mode == ControllerLaneMode::PitchBend) ? (shift ? -512 : -64) : (shift ? -10 : -1);
                owner_->nudgeSelectedControllerEvents(0, dv);
                ev->accept();
                return;
            }
            case Qt::Key_Delete:
            case Qt::Key_Backspace:
                owner_->deleteSelectedControllerEvents();
                ev->accept();
                return;
            case Qt::Key_Escape:
                owner_->clearControllerSelection();
                ev->accept();
                return;
            default:
                break;
        }
        QWidget::keyPressEvent(ev);
    }

    void wheelEvent(QWheelEvent* ev) override {
        if (drag_mode_ == DragMode::Ramp) {
            const int dy = ev->angleDelta().y();
            if (dy != 0) {
                const double step = (dy > 0) ? 0.25 : -0.25;
                drag_tension_ = std::clamp(drag_tension_ + step, 0.25, 5.0);
                owner_->curve_tension_ = drag_tension_;
                updateReadoutForValue(owner_->controllerLaneMode(), ramp_cur_val_, drag_tension_);
                update();
                ev->accept();
                return;
            }
        }
        QWidget::wheelEvent(ev);
    }

    void mousePressEvent(QMouseEvent* ev) override {
        auto* blk = owner_->currentBlock();
        if (!blk) {
            return;
        }
        setFocus(Qt::MouseFocusReason);
        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());
        if (mx < kKeyWidth) {
            return;
        }

        const auto mode = owner_->controllerLaneMode();
        if (mode == ControllerLaneMode::Velocity) {
            if (ev->button() != Qt::LeftButton) {
                return;
            }
            before_drag_ = *blk;
            drag_mode_ = DragMode::VelocitySweep;
            last_mx_ = mx;
            applyVelocitySweep(mx, mx, my);
            return;
        }

        const Tick raw_tick = clampTickToBlock(xToTick(mx), blk);
        const Tick snapped = snapDrawTick(raw_tick);
        const int val = yToValue(my, mode);
        updateReadoutForValue(mode, val);

        if (ev->button() == Qt::RightButton) {
            owner_->clearControllerSelection();
            before_drag_ = *blk;
            drag_mode_ = DragMode::Erase;
            last_tick_ = raw_tick;
            eraseAtRange(raw_tick, raw_tick);
            update();
            return;
        }

        if (ev->button() != Qt::LeftButton) {
            return;
        }

        const bool ctrl = (ev->modifiers() & Qt::ControlModifier) != 0;
        const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
        const auto dmode = owner_->controllerDrawMode();

        if (ctrl || dmode == ControllerDrawMode::Select) {
            Tick hit_tick = -1;
            const bool hit = hitTestEvent(mx, my, hit_tick);
            if (hit) {
                if (!isTickSelected(hit_tick)) {
                    owner_->selected_lane_ticks_ = {hit_tick};
                }
                startSelectionMove(raw_tick, val, blk);
                update();
                return;
            }
            owner_->clearControllerSelection();
            drag_mode_ = DragMode::Marquee;
            marquee_start_ = QPoint(mx, my);
            marquee_cur_ = marquee_start_;
            update();
            return;
        }

        owner_->clearControllerSelection();

        if (dmode == ControllerDrawMode::Freehand && !shift) {
            before_drag_ = *blk;
            drag_mode_ = DragMode::Pencil;
            last_tick_ = snapped;
            last_val_ = val;
            writePoint(mode, snapped, val);
            update();
            return;
        }

        drag_mode_ = DragMode::Ramp;
        active_curve_mode_ = (dmode == ControllerDrawMode::Freehand)
                                 ? ControllerDrawMode::Linear
                                 : dmode;
        drag_tension_ = (dmode == ControllerDrawMode::Freehand)
                            ? 1.0
                            : owner_->curve_tension_;
        ramp_start_tick_ = snapped;
        ramp_start_val_ = val;
        ramp_cur_tick_ = snapped;
        ramp_cur_val_ = val;
        updateReadoutForValue(mode, val, drag_tension_);
        update();
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        const auto mode = owner_->controllerLaneMode();
        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());
        const int hover_val = yToValue(my, mode);
        if (drag_mode_ != DragMode::Ramp && drag_mode_ != DragMode::MoveSelection) {
            updateReadoutForValue(mode, hover_val);
        }

        auto* blk = owner_->currentBlock();
        if (!blk || drag_mode_ == DragMode::None) {
            return;
        }

        if (drag_mode_ == DragMode::VelocitySweep) {
            applyVelocitySweep(last_mx_, mx, my);
            last_mx_ = mx;
            return;
        }

        const Tick raw_tick = clampTickToBlock(xToTick(mx), blk);
        const Tick snapped = snapDrawTick(raw_tick);

        if (drag_mode_ == DragMode::Ramp) {
            ramp_cur_tick_ = snapped;
            ramp_cur_val_ = hover_val;
            updateReadoutForValue(mode, hover_val, drag_tension_);
            update();
        } else if (drag_mode_ == DragMode::Marquee) {
            marquee_cur_ = QPoint(mx, my);
            applyMarqueeSelection();
            update();
        } else if (drag_mode_ == DragMode::MoveSelection) {
            const Tick dt = raw_tick - drag_origin_tick_;
            const int dv = hover_val - drag_origin_val_;
            if (dt != 0 || dv != 0) {
                drag_moved_ = true;
                applySelectionMovePreview(dt, dv);
                owner_->setLaneReadout(
                    QStringLiteral("Move: %1%2t, %3%4")
                        .arg(dt >= 0 ? QStringLiteral("+") : QString())
                        .arg(dt)
                        .arg(dv >= 0 ? QStringLiteral("+") : QString())
                        .arg(dv));
                update();
            }
        } else if (drag_mode_ == DragMode::Pencil) {
            writeSegment(mode, last_tick_, last_val_, snapped, hover_val);
            last_tick_ = snapped;
            last_val_ = hover_val;
            update();
        } else if (drag_mode_ == DragMode::Erase) {
            eraseAtRange(last_tick_, raw_tick);
            last_tick_ = raw_tick;
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent*) override {
        if (drag_mode_ == DragMode::None) {
            return;
        }
        const DragMode finished = drag_mode_;
        drag_mode_ = DragMode::None;

        auto* blk = owner_->currentBlock();
        if (!blk) {
            return;
        }

        const auto mode = owner_->controllerLaneMode();
        if (finished == DragMode::VelocitySweep) {
            const MidiBlock after = *blk;
            owner_->commitEdit(std::move(before_drag_), after, QStringLiteral("Edit Velocity"));
        } else if (finished == DragMode::Pencil) {
            const int min_d = owner_->controllerMinDelta();
            if (mode == ControllerLaneMode::PitchBend) {
                blk->thinPitchBend(min_d);
            } else if (mode == ControllerLaneMode::ControlChange) {
                const uint8_t cc_num = owner_->activeCcNumber();
                const int eff_min_d = owner_->isBoundDummyCc(cc_num) ? 1 : min_d;
                blk->thinCC(cc_num, eff_min_d);
            }
            const MidiBlock after = *blk;
            const QString desc = (mode == ControllerLaneMode::PitchBend)
                                     ? QStringLiteral("Draw Pitch Bend")
                                     : QStringLiteral("Draw CC%1").arg(owner_->activeCcNumber());
            owner_->commitEdit(std::move(before_drag_), after, desc);
        } else if (finished == DragMode::Erase) {
            const MidiBlock after = *blk;
            const QString desc = (mode == ControllerLaneMode::PitchBend)
                                     ? QStringLiteral("Erase Pitch Bend")
                                     : QStringLiteral("Erase CC%1").arg(owner_->activeCcNumber());
            owner_->commitEdit(std::move(before_drag_), after, desc);
        } else if (finished == DragMode::Ramp) {
            const Tick step = owner_->effectiveControllerStepTicks();
            owner_->drawControllerCurveInternal(
                ramp_start_tick_, ramp_start_val_, ramp_cur_tick_, ramp_cur_val_,
                step, active_curve_mode_, drag_tension_);
            update();
        } else if (finished == DragMode::Marquee) {
            applyMarqueeSelection();
            update();
        } else if (finished == DragMode::MoveSelection) {
            if (drag_moved_) {
                const MidiBlock after = *blk;
                const QString desc = (mode == ControllerLaneMode::PitchBend)
                                         ? QStringLiteral("Move Pitch Bend")
                                         : QStringLiteral("Move CC%1").arg(owner_->activeCcNumber());
                owner_->commitEdit(std::move(before_drag_), after, desc);
            }
            update();
        }
    }

private:
    enum class DragMode { None, VelocitySweep, Pencil, Ramp, Erase, Marquee, MoveSelection };

    bool isTickSelected(Tick tick) const noexcept {
        return std::find(owner_->selected_lane_ticks_.begin(),
                         owner_->selected_lane_ticks_.end(),
                         tick) != owner_->selected_lane_ticks_.end();
    }

    bool hitTestEvent(int mx, int my, Tick& out_tick) const noexcept {
        const auto* blk = owner_->currentBlock();
        if (!blk) return false;
        const auto mode = owner_->controllerLaneMode();
        const uint8_t cc_num = owner_->activeCcNumber();
        int best_dist = 1000000;
        bool found = false;

        auto testPoint = [&](Tick t, int v) {
            const int dx = std::abs(tickToX(t) - mx);
            const int dy = std::abs(valueToY(v, mode) - my);
            if (dx <= 8 && dy <= 10) {
                const int d = dx + dy;
                if (d < best_dist) {
                    best_dist = d;
                    out_tick = t;
                    found = true;
                }
            }
        };

        if (mode == ControllerLaneMode::PitchBend) {
            for (const auto& ev : blk->pitchBendEvents()) testPoint(ev.tick, ev.value);
        } else if (mode == ControllerLaneMode::ControlChange) {
            for (const auto& ev : blk->ccEvents()) {
                if (ev.cc_number == cc_num) testPoint(ev.tick, ev.value);
            }
        }
        return found;
    }

    void startSelectionMove(Tick origin_tick, int origin_val, const MidiBlock* blk) {
        drag_mode_ = DragMode::MoveSelection;
        drag_moved_ = false;
        before_drag_ = *blk;
        drag_origin_tick_ = origin_tick;
        drag_origin_val_ = origin_val;
        selected_orig_points_.clear();
        const auto mode = owner_->controllerLaneMode();
        const uint8_t cc_num = owner_->activeCcNumber();
        if (mode == ControllerLaneMode::PitchBend) {
            for (const auto& ev : blk->pitchBendEvents()) {
                if (isTickSelected(ev.tick)) {
                    selected_orig_points_.emplace_back(ev.tick, static_cast<int>(ev.value));
                }
            }
        } else if (mode == ControllerLaneMode::ControlChange) {
            for (const auto& ev : blk->ccEvents()) {
                if (ev.cc_number == cc_num && isTickSelected(ev.tick)) {
                    selected_orig_points_.emplace_back(ev.tick, static_cast<int>(ev.value));
                }
            }
        }
    }

    void applyMarqueeSelection() {
        const auto mode = owner_->controllerLaneMode();
        if (mode == ControllerLaneMode::Velocity) return;
        const QRect box = QRect(marquee_start_, marquee_cur_).normalized();
        const Tick t_lo = xToTick(box.left() - 3);
        const Tick t_hi = xToTick(box.right() + 3);
        const int v_top = yToValue(box.top() - 4, mode);
        const int v_bot = yToValue(box.bottom() + 4, mode);
        owner_->selectControllerEventsInRange(t_lo, t_hi, std::min(v_top, v_bot), std::max(v_top, v_bot));
    }

    void applySelectionMovePreview(Tick dt, int dv) {
        auto* blk = owner_->currentBlock();
        if (!blk) return;
        const auto mode = owner_->controllerLaneMode();
        const uint8_t cc_num = owner_->activeCcNumber();
        const Tick max_tick = (blk->length_ticks > 0) ? (blk->length_ticks - 1) : 0;

        *blk = before_drag_;
        auto isOrig = [this](Tick t) {
            for (const auto& pr : selected_orig_points_) {
                if (pr.first == t) return true;
            }
            return false;
        };

        owner_->selected_lane_ticks_.clear();
        if (mode == ControllerLaneMode::PitchBend) {
            auto& pbs = blk->pitchBendEventsMutable();
            pbs.erase(std::remove_if(pbs.begin(), pbs.end(),
                                     [&](const PitchBendEvent& e) { return isOrig(e.tick); }),
                      pbs.end());
            for (const auto& pr : selected_orig_points_) {
                const Tick nt = std::clamp<Tick>(pr.first + dt, 0, max_tick);
                const int16_t nv = static_cast<int16_t>(std::clamp(pr.second + dv, -8192, 8191));
                blk->setPitchBendEvent(nt, nv);
                if (!isTickSelected(nt)) owner_->selected_lane_ticks_.push_back(nt);
            }
        } else if (mode == ControllerLaneMode::ControlChange) {
            auto& ccs = blk->ccEventsMutable();
            ccs.erase(std::remove_if(ccs.begin(), ccs.end(),
                                     [&](const CCEvent& e) {
                                         return e.cc_number == cc_num && isOrig(e.tick);
                                     }),
                      ccs.end());
            for (const auto& pr : selected_orig_points_) {
                const Tick nt = std::clamp<Tick>(pr.first + dt, 0, max_tick);
                const int max_v = owner_->activeCcMaxValue();
                const uint8_t nv = static_cast<uint8_t>(std::clamp(pr.second + dv, 0, max_v));
                blk->setCCEvent(nt, cc_num, nv);
                if (!isTickSelected(nt)) owner_->selected_lane_ticks_.push_back(nt);
            }
        }
        std::sort(owner_->selected_lane_ticks_.begin(), owner_->selected_lane_ticks_.end());
    }

    int tickToX(Tick tick) const noexcept {
        return kKeyWidth + static_cast<int>(std::llround(static_cast<double>(tick) * owner_->pixelsPerTick()));
    }

    Tick xToTick(int x) const noexcept {
        const double ppt = owner_->pixelsPerTick();
        if (ppt <= 0.0) return 0;
        return std::max<Tick>(0, static_cast<Tick>(std::llround(static_cast<double>(x - kKeyWidth) / ppt)));
    }

    Tick clampTickToBlock(Tick tick, const MidiBlock* blk) const noexcept {
        const Tick max_tick = (blk && blk->length_ticks > 0) ? (blk->length_ticks - 1) : 0;
        return std::clamp<Tick>(tick, 0, std::max<Tick>(0, max_tick));
    }

    Tick snapDrawTick(Tick tick) const noexcept {
        const Tick g = owner_->snapGridTicks();
        if (g <= 1) {
            return std::max<Tick>(0, tick);
        }
        return owner_->snapTick(tick);
    }

    int ccValueToY(int value) const noexcept {
        const int max_v = (owner_->controllerLaneMode() == ControllerLaneMode::ControlChange)
                              ? std::max(1, owner_->activeCcMaxValue())
                              : 127;
        const int usable = std::max(1, height() - 10);
        const int clamped = std::clamp(value, 0, max_v);
        return height() - 4 - (clamped * usable) / max_v;
    }

    int pbValueToY(int value) const noexcept {
        const int mid_y = height() / 2;
        const int half_usable = std::max(1, height() / 2 - 4);
        const int clamped = std::clamp(value, -8192, 8191);
        return mid_y - (clamped * half_usable) / 8192;
    }

    int valueToY(int value, ControllerLaneMode mode) const noexcept {
        return (mode == ControllerLaneMode::PitchBend) ? pbValueToY(value) : ccValueToY(value);
    }

    int yToValue(int my, ControllerLaneMode mode) const noexcept {
        if (mode == ControllerLaneMode::PitchBend) {
            const int mid_y = height() / 2;
            const int half_usable = std::max(1, height() / 2 - 4);
            const int raw = ((mid_y - my) * 8192) / half_usable;
            return std::clamp(raw, -8192, 8191);
        }
        const int max_v = (mode == ControllerLaneMode::ControlChange)
                              ? std::max(1, owner_->activeCcMaxValue())
                              : 127;
        const int usable = std::max(1, height() - 10);
        const int raw = static_cast<int>(std::llround(
            static_cast<double>(height() - 4 - my) * static_cast<double>(max_v) /
            static_cast<double>(usable)));
        return (mode == ControllerLaneMode::Velocity) ? std::clamp(raw, 1, 127) : std::clamp(raw, 0, max_v);
    }

    void updateReadoutForValue(ControllerLaneMode mode, int val, double tension = -1.0) {
        QString txt;
        if (mode == ControllerLaneMode::Velocity) {
            txt = QStringLiteral("Vel: %1").arg(val);
        } else if (mode == ControllerLaneMode::PitchBend) {
            txt = QStringLiteral("PB: %1%2").arg(val > 0 ? QStringLiteral("+") : QString()).arg(val);
        } else {
            const uint8_t cc_num = owner_->activeCcNumber();
            txt = QStringLiteral("CC%1: %2").arg(cc_num).arg(val);
            if (const auto* blk = owner_->currentBlock()) {
                const std::string eff = blk->processors().describeCcValueEffect(
                    cc_num, static_cast<uint8_t>(std::clamp(val, 0, 127)));
                if (!eff.empty()) {
                    txt += QStringLiteral(" -> %1").arg(QString::fromStdString(eff));
                }
            }
        }
        if (tension > 0.0 && mode != ControllerLaneMode::Velocity) {
            txt += QStringLiteral(" (p=%1)").arg(tension, 0, 'f', 2);
        }
        owner_->setLaneReadout(txt);
    }

    void applyVelocitySweep(int x1, int x2, int my) {
        auto* blk = owner_->currentBlock();
        if (!blk) return;
        const int lo_x = std::min(x1, x2) - 10;
        const int hi_x = std::max(x1, x2) + 10;
        const uint8_t vel = static_cast<uint8_t>(yToValue(my, ControllerLaneMode::Velocity));
        bool changed = false;
        for (auto& n : blk->notesMutable()) {
            const int nx = tickToX(n.start_tick);
            if (nx >= lo_x && nx <= hi_x) {
                n.velocity = vel;
                owner_->selected_note_id_ = n.id;
                changed = true;
            }
        }
        if (changed) {
            update();
            if (owner_->note_canvas_) {
                owner_->note_canvas_->update();
            }
        }
    }

    void writePoint(ControllerLaneMode mode, Tick tick, int val) {
        auto* blk = owner_->currentBlock();
        if (!blk) return;
        if (mode == ControllerLaneMode::PitchBend) {
            blk->setPitchBendEvent(tick, static_cast<int16_t>(std::clamp(val, -8192, 8191)));
        } else if (mode == ControllerLaneMode::ControlChange) {
            blk->setCCEvent(tick, owner_->activeCcNumber(), static_cast<uint8_t>(std::clamp(val, 0, 127)));
        }
    }

    void writeSegment(ControllerLaneMode mode, Tick t1, int v1, Tick t2, int v2) {
        const Tick step = owner_->effectiveControllerStepTicks();
        if (t1 == t2) {
            writePoint(mode, t2, v2);
            return;
        }
        const Tick span = std::llabs(t2 - t1);
        const int steps = std::max(1, static_cast<int>(span / step));
        for (int i = 0; i <= steps; ++i) {
            const double alpha = static_cast<double>(i) / static_cast<double>(steps);
            const Tick t = static_cast<Tick>(std::llround(t1 + alpha * static_cast<double>(t2 - t1)));
            const int v = static_cast<int>(std::llround(v1 + alpha * static_cast<double>(v2 - v1)));
            writePoint(mode, t, v);
        }
        writePoint(mode, t2, v2);
    }

    void eraseAtRange(Tick t1, Tick t2) {
        auto* blk = owner_->currentBlock();
        if (!blk) return;
        const double ppt = std::max(0.01, owner_->pixelsPerTick());
        const Tick tol = std::max<Tick>(15, static_cast<Tick>(std::llround(6.0 / ppt)));
        const Tick lo = std::max<Tick>(0, std::min(t1, t2) - tol);
        const Tick hi = std::max(t1, t2) + tol;
        const auto mode = owner_->controllerLaneMode();
        if (mode == ControllerLaneMode::PitchBend) {
            blk->erasePitchBendRange(lo, hi);
        } else if (mode == ControllerLaneMode::ControlChange) {
            blk->eraseCCRange(owner_->activeCcNumber(), lo, hi);
        }
    }

    PianoRollWidget* owner_ = nullptr;
    DragMode drag_mode_ = DragMode::None;
    int last_mx_ = 0;
    Tick last_tick_ = 0;
    int last_val_ = 0;
    Tick ramp_start_tick_ = 0;
    int ramp_start_val_ = 0;
    Tick ramp_cur_tick_ = 0;
    int ramp_cur_val_ = 0;
    ControllerDrawMode active_curve_mode_ = ControllerDrawMode::Linear;
    double drag_tension_ = 1.0;
    QPoint marquee_start_;
    QPoint marquee_cur_;
    Tick drag_origin_tick_ = 0;
    int drag_origin_val_ = 0;
    bool drag_moved_ = false;
    std::vector<std::pair<Tick, int>> selected_orig_points_;
    MidiBlock before_drag_;
};

// ===========================================================================
// PianoRollCanvas::mouseMoveEvent (defined after ControllerLaneCanvas is complete)
// ===========================================================================
void PianoRollCanvas::mouseMoveEvent(QMouseEvent* ev) {
    auto* blk = owner_->currentBlock();
    if (!blk) {
        return;
    }
    const int mx = static_cast<int>(ev->position().x());
    const int my = static_cast<int>(ev->position().y());

    if (drag_mode_ == DragMode::None) {
        bool on_edge = false;
        const uint64_t hid = (mx >= kKeyWidth && my >= kRulerHeight) ? hitTestNote(mx, my, on_edge) : 0;
        setCursor((hid != 0 && on_edge) ? Qt::SizeHorCursor : Qt::ArrowCursor);
        return;
    }

    if (drag_mode_ == DragMode::EmptyPending) {
        if (std::abs(mx - drag_anchor_mx_) + std::abs(my - drag_anchor_my_) >= 5) {
            drag_mode_ = DragMode::MarqueeSelect;
            owner_->sel_anchor_tick_ = drag_anchor_tick_;
            owner_->sel_anchor_pitch_ = drag_anchor_pitch_;
            owner_->has_range_sel_ = true;
            had_range_on_press_ = false;
        } else {
            return;
        }
    }

    if (drag_mode_ == DragMode::MarqueeSelect) {
        const Tick step = owner_->keyboardStepTicks();
        const Tick len = (blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
        const Tick max_cell = (len > step) ? ((len - 1) / step) * step : 0;
        const Tick snapped = std::clamp<Tick>(owner_->snapTick(xToTick(mx)), 0, max_cell);
        const int p = std::clamp(yToPitch(my), 0, 127);
        owner_->cursor_tick_ = snapped;
        owner_->cursor_pitch_ = p;
        owner_->updateKeyboardReadout();
        update();
        return;
    }

    auto* n = blk->findNote(drag_note_id_);
    if (!n) {
        return;
    }
    const Tick cur_tick = xToTick(mx);

    if (drag_mode_ == DragMode::Move) {
        const Tick delta = cur_tick - drag_anchor_tick_;
        Tick new_start = std::max<Tick>(0, owner_->snapTick(drag_start_tick_ + delta));
        if (blk->length_ticks > 0 && new_start >= blk->length_ticks) {
            new_start = std::max<Tick>(0, blk->length_ticks - 1);
        }
        const int new_pitch = std::clamp(yToPitch(my), 0, 127);
        n->start_tick = new_start;
        n->pitch = static_cast<uint8_t>(new_pitch);
    } else if (drag_mode_ == DragMode::Resize) {
        const Tick g = owner_->snapGridTicks();
        Tick end_tick = owner_->snapTickNearest(std::max<Tick>(n->start_tick + 1, cur_tick));
        if (blk->length_ticks > 0) {
            end_tick = std::min<Tick>(end_tick, blk->length_ticks);
        }
        const Tick min_dur = (g > 1) ? g : 30;
        Tick new_dur = std::max<Tick>(min_dur, end_tick - n->start_tick);
        if (blk->length_ticks > 0) {
            new_dur = std::min<Tick>(new_dur, std::max<Tick>(1, blk->length_ticks - n->start_tick));
        }
        n->duration_tick = new_dur;
        owner_->setLaneReadout(QStringLiteral("Dur: %1t").arg(n->duration_tick));
    }
    update();
    if (owner_->lane_canvas_) {
        owner_->lane_canvas_->update();
    }
}

// ===========================================================================
// PianoRollWidget
// ===========================================================================
PianoRollWidget::PianoRollWidget(Song& song,
                                 QUndoStack* undo_stack,
                                 BlockEditedCallback on_block_edited,
                                 QWidget* parent,
                                 bool split_lane_toolbar)
    : QWidget(parent),
      song_(song),
      undo_stack_(undo_stack),
      on_block_edited_(std::move(on_block_edited)),
      split_lane_toolbar_(split_lane_toolbar) {
    setMinimumWidth(0);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(2);

    // Toolbar (scrollable horizontally so narrow panes never clip or lock splitter width)
    auto* top_row = new QHBoxLayout();
    top_row->setContentsMargins(0, 0, 0, 0);
    top_row->setSpacing(4);
    auto* toolbar_scroll = new ScrollableToolbar(this);
    QWidget* bar_parent = toolbar_scroll->contentWidget();
    auto* bar = toolbar_scroll->contentLayout();
    title_label_ = new QLabel(QStringLiteral("#--"), bar_parent);
    title_label_->setObjectName(QStringLiteral("pianoRollTitleLabel"));
    title_label_->setStyleSheet(QStringLiteral("font-family: monospace; font-weight: bold; padding-right: 8px;"));
    bar->addWidget(title_label_);

    bar->addWidget(new QLabel(QStringLiteral("Snap:"), bar_parent));
    snap_combo_ = new QComboBox(bar_parent);
    snap_combo_->setToolTip(QStringLiteral("Note grid snap resolution and keyboard step size"));
    snap_combo_->addItem(QStringLiteral("1/4"), kPPQ);
    snap_combo_->addItem(QStringLiteral("1/8"), kPPQ / 2);
    snap_combo_->addItem(QStringLiteral("1/16"), kPPQ / 4);
    snap_combo_->addItem(QStringLiteral("1/16T"), kPPQ / 6);
    snap_combo_->addItem(QStringLiteral("1/32"), kPPQ / 8);
    snap_combo_->addItem(QStringLiteral("Free"), 1);
    snap_combo_->setCurrentIndex(2);  // 1/16
    bar->addWidget(snap_combo_);

    bar->addWidget(new QLabel(QStringLiteral("Zoom:"), bar_parent));
    zoom_combo_ = new QComboBox(bar_parent);
    zoom_combo_->setToolTip(QStringLiteral("Horizontal timeline zoom level (Ctrl+- / Ctrl+= / Ctrl+0 / Ctrl+Wheel)"));
    zoom_combo_->addItem(QStringLiteral("25%"), 0.02);
    zoom_combo_->addItem(QStringLiteral("50%"), 0.04);
    zoom_combo_->addItem(QStringLiteral("75%"), 0.06);
    zoom_combo_->addItem(QStringLiteral("100%"), 0.08);
    zoom_combo_->addItem(QStringLiteral("150%"), 0.12);
    zoom_combo_->addItem(QStringLiteral("200%"), 0.16);
    zoom_combo_->addItem(QStringLiteral("300%"), 0.24);
    zoom_combo_->setCurrentIndex(3);  // 100%
    bar->addWidget(zoom_combo_);

    scale_hl_check_ = new QCheckBox(QStringLiteral("Scale"), bar_parent);
    scale_hl_check_->setToolTip(QStringLiteral("Highlight notes belonging to the active song scale"));
    scale_hl_check_->setChecked(true);
    ghost_check_ = new QCheckBox(QStringLiteral("Ghost"), bar_parent);
    ghost_check_->setToolTip(QStringLiteral("Show ghost notes from overlapping channels"));
    ghost_check_->setChecked(true);
    alg_overlay_check_ = new QCheckBox(QStringLiteral("Alg"), bar_parent);
    alg_overlay_check_->setToolTip(QStringLiteral("Overlay rendered algorithmic processor output notes"));
    alg_overlay_check_->setChecked(true);
    bar->addWidget(scale_hl_check_);
    bar->addWidget(ghost_check_);
    bar->addWidget(alg_overlay_check_);

    bar->addWidget(new QLabel(QStringLiteral("Oct:"), bar_parent));
    oct_spin_ = new QSpinBox(bar_parent);
    oct_spin_->setObjectName(QStringLiteral("pianoRollOctSpin"));
    oct_spin_->setRange(1, 7);
    oct_spin_->setValue(base_octave_);
    oct_spin_->setFixedWidth(44);
    oct_spin_->setToolTip(QStringLiteral("Base octave for QWERTY note entry (1-7; [ = -Oct, ] = +Oct; keys Z,S,X,D,C,V,G,B,H,N,J,M)"));
    bar->addWidget(oct_spin_);

    follow_note_check_ = new QCheckBox(QStringLiteral("Follow"), bar_parent);
    follow_note_check_->setObjectName(QStringLiteral("pianoRollFollowNoteCheck"));
    follow_note_check_->setChecked(follow_note_on_input_);
    follow_note_check_->setToolTip(QStringLiteral("Automatically scroll the Piano Roll viewport to keep newly entered notes and octave changes in view"));
    bar->addWidget(follow_note_check_);

    ScrollableToolbar* lane_toolbar_scroll = nullptr;
    QWidget* lane_bar_parent = bar_parent;
    QHBoxLayout* lane_bar = bar;
    if (split_lane_toolbar_) {
        lane_toolbar_scroll = new ScrollableToolbar(this);
        lane_bar_parent = lane_toolbar_scroll->contentWidget();
        lane_bar = lane_toolbar_scroll->contentLayout();
    } else {
        auto* bar_sep = new QFrame(bar_parent);
        bar_sep->setFrameShape(QFrame::VLine);
        bar_sep->setFrameShadow(QFrame::Sunken);
        bar->addWidget(bar_sep);
    }

    lane_bar->addWidget(new QLabel(QStringLiteral("Lane:"), lane_bar_parent));
    lane_combo_ = new QComboBox(lane_bar_parent);
    lane_combo_->setObjectName(QStringLiteral("pianoRollLaneCombo"));
    lane_combo_->setToolTip(QStringLiteral("Select bottom controller lane (Velocity, Pitch Bend, or CC)"));
    for (const auto& preset : kLanePresets) {
        lane_combo_->addItem(QString::fromLatin1(preset.label), preset.data_id);
    }
    lane_combo_->setMinimumWidth(104);
    lane_bar->addWidget(lane_combo_);

    custom_cc_spin_ = new QSpinBox(lane_bar_parent);
    custom_cc_spin_->setRange(0, 127);
    custom_cc_spin_->setValue(custom_cc_number_);
    custom_cc_spin_->setPrefix(QStringLiteral("CC "));
    custom_cc_spin_->setMaximumWidth(64);
    custom_cc_spin_->setEnabled(false);
    custom_cc_spin_->setVisible(false);
    custom_cc_spin_->setToolTip(QStringLiteral("Custom MIDI CC number (0-127) when Custom CC is selected"));
    lane_bar->addWidget(custom_cc_spin_);

    draw_mode_combo_ = new QComboBox(lane_bar_parent);
    draw_mode_combo_->setObjectName(QStringLiteral("pianoRollDrawModeCombo"));
    draw_mode_combo_->addItem(QStringLiteral("Linear"), static_cast<int>(ControllerDrawMode::Linear));
    draw_mode_combo_->addItem(QStringLiteral("Exp"), static_cast<int>(ControllerDrawMode::ExpEaseIn));
    draw_mode_combo_->addItem(QStringLiteral("Log"), static_cast<int>(ControllerDrawMode::LogFastApproach));
    draw_mode_combo_->addItem(QStringLiteral("S-Curve"), static_cast<int>(ControllerDrawMode::SCurve));
    draw_mode_combo_->addItem(QStringLiteral("Step"), static_cast<int>(ControllerDrawMode::StepHold));
    draw_mode_combo_->addItem(QStringLiteral("Free"), static_cast<int>(ControllerDrawMode::Freehand));
    draw_mode_combo_->addItem(QStringLiteral("Select"), static_cast<int>(ControllerDrawMode::Select));
    draw_mode_combo_->setCurrentIndex(0);  // Linear default
    draw_mode_combo_->setToolTip(
        QStringLiteral("CC/PB draw & edit mode (wheel adjusts curve tension while dragging; Ctrl+Drag selects in any mode)"));
    lane_bar->addWidget(draw_mode_combo_);

    lane_res_combo_ = new QComboBox(lane_bar_parent);
    lane_res_combo_->setObjectName(QStringLiteral("pianoRollLaneResCombo"));
    lane_res_combo_->addItem(QStringLiteral("Snap"), static_cast<qlonglong>(0));
    lane_res_combo_->addItem(QStringLiteral("1/8"), static_cast<qlonglong>(kPPQ / 2));
    lane_res_combo_->addItem(QStringLiteral("1/16"), static_cast<qlonglong>(kPPQ / 4));
    lane_res_combo_->addItem(QStringLiteral("1/32"), static_cast<qlonglong>(kPPQ / 8));
    lane_res_combo_->addItem(QStringLiteral("1/64"), static_cast<qlonglong>(kPPQ / 16));
    lane_res_combo_->addItem(QStringLiteral("30t"), static_cast<qlonglong>(30));
    lane_res_combo_->addItem(QStringLiteral("15t"), static_cast<qlonglong>(15));
    lane_res_combo_->setCurrentIndex(2);  // 1/16 default
    lane_res_combo_->setToolTip(
        QStringLiteral("Minimum sampling step resolution for CC and Pitch Bend curves"));
    lane_bar->addWidget(lane_res_combo_);

    min_delta_spin_ = new QSpinBox(lane_bar_parent);
    min_delta_spin_->setObjectName(QStringLiteral("pianoRollMinDeltaSpin"));
    min_delta_spin_->setPrefix(QStringLiteral("\u0394"));
    min_delta_spin_->setRange(0, 16);
    min_delta_spin_->setValue(cc_min_delta_);
    min_delta_spin_->setMaximumWidth(64);
    min_delta_spin_->setToolTip(
        QStringLiteral("Minimum value change threshold (Min Delta) for thinning CC (default 2) or Pitch Bend (default 32)"));
    lane_bar->addWidget(min_delta_spin_);

    center_zero_btn_ = new QPushButton(QStringLiteral("Center 0"), lane_bar_parent);
    center_zero_btn_->setObjectName(QStringLiteral("pianoRollCenterBtn"));
    center_zero_btn_->setToolTip(QStringLiteral("Insert Pitch Bend 0 at tick 0 or clear bend"));
    center_zero_btn_->setStyleSheet(QStringLiteral("padding: 2px 8px;"));
    center_zero_btn_->setMinimumWidth(
        center_zero_btn_->fontMetrics().horizontalAdvance(center_zero_btn_->text()) + 20);
    center_zero_btn_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    lane_bar->addWidget(center_zero_btn_);

    clear_lane_btn_ = new QPushButton(QStringLiteral("Clear Lane"), lane_bar_parent);
    clear_lane_btn_->setObjectName(QStringLiteral("pianoRollClearLaneBtn"));
    clear_lane_btn_->setToolTip(QStringLiteral("Clear all events in the active Pitch Bend or CC lane"));
    clear_lane_btn_->setStyleSheet(QStringLiteral("padding: 2px 8px;"));
    clear_lane_btn_->setMinimumWidth(
        clear_lane_btn_->fontMetrics().horizontalAdvance(clear_lane_btn_->text()) + 20);
    clear_lane_btn_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    lane_bar->addWidget(clear_lane_btn_);
    if (split_lane_toolbar_) {
        lane_bar->addStretch(1);
    }

    lane_readout_label_ = new QLabel(QStringLiteral("Vel: -"), bar_parent);
    lane_readout_label_->setMinimumWidth(0);
    lane_readout_label_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    lane_readout_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    lane_readout_label_->setStyleSheet(QStringLiteral("font-family: monospace; color: #2b3038; padding-right: 6px;"));
    bar->addWidget(lane_readout_label_, 1);

    top_row->addWidget(toolbar_scroll, 1);

    max_btn_ = new QPushButton(QStringLiteral("\u2922 Max"), this);
    max_btn_->setCheckable(true);
    max_btn_->setToolTip(QStringLiteral("Maximize / Restore Piano Roll"));
    max_btn_->setStyleSheet(QStringLiteral("padding: 2px 8px;"));
    const int max_w = max_btn_->fontMetrics().horizontalAdvance(QStringLiteral("\u2922 Max")) + 24;
    const int res_w = max_btn_->fontMetrics().horizontalAdvance(QStringLiteral("\u2921 Restore")) + 24;
    max_btn_->setMinimumWidth(std::max(max_w, res_w));
    max_btn_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    connect(max_btn_, &QPushButton::toggled, this, [this](bool checked) {
        max_btn_->setText(checked ? QStringLiteral("\u2921 Restore") : QStringLiteral("\u2922 Max"));
        emit maximizeToggled(checked);
    });
    top_row->addWidget(max_btn_);
    root->addLayout(top_row);

    // Split note canvas + switchable controller lane
    auto* splitter = new QSplitter(Qt::Vertical, this);
    note_scroll_ = new QScrollArea(splitter);
    note_scroll_->setFocusPolicy(Qt::NoFocus);
    note_canvas_ = new PianoRollCanvas(this, note_scroll_);
    note_scroll_->setWidget(note_canvas_);
    note_scroll_->setWidgetResizable(false);
    setFocusProxy(note_canvas_);

    if (split_lane_toolbar_ && lane_toolbar_scroll) {
        auto* lane_panel = new QWidget(splitter);
        lane_panel->setMinimumWidth(0);
        lane_panel->setMaximumHeight(162);
        auto* lane_layout = new QVBoxLayout(lane_panel);
        lane_layout->setContentsMargins(0, 2, 0, 0);
        lane_layout->setSpacing(2);
        lane_layout->addWidget(lane_toolbar_scroll);

        lane_scroll_ = new LaneScrollArea(lane_panel);
        lane_scroll_->setFocusPolicy(Qt::NoFocus);
        lane_canvas_ = new ControllerLaneCanvas(this, lane_scroll_);
        lane_scroll_->setWidget(lane_canvas_);
        lane_scroll_->setWidgetResizable(false);
        lane_scroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        lane_scroll_->setMaximumHeight(124);
        lane_layout->addWidget(lane_scroll_, 1);

        splitter->setStretchFactor(0, 1);
        splitter->setStretchFactor(1, 0);
        splitter->setSizes({360, 136});
    } else {
        lane_scroll_ = new LaneScrollArea(splitter);
        lane_scroll_->setFocusPolicy(Qt::NoFocus);
        lane_canvas_ = new ControllerLaneCanvas(this, lane_scroll_);
        lane_scroll_->setWidget(lane_canvas_);
        lane_scroll_->setWidgetResizable(false);
        lane_scroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        lane_scroll_->setMaximumHeight(124);

        splitter->setStretchFactor(0, 1);
        splitter->setStretchFactor(1, 0);
        splitter->setSizes({388, 108});
    }
    root->addWidget(splitter, 1);

    note_scroll_->viewport()->installEventFilter(this);
    lane_scroll_->viewport()->installEventFilter(this);

    // Sync horizontal scrollbars
    connect(note_scroll_->horizontalScrollBar(), &QScrollBar::valueChanged,
            lane_scroll_->horizontalScrollBar(), &QScrollBar::setValue);
    connect(lane_scroll_->horizontalScrollBar(), &QScrollBar::valueChanged,
            note_scroll_->horizontalScrollBar(), &QScrollBar::setValue);

    // Wire toolbar controls
    connect(snap_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { note_canvas_->update(); });
    connect(zoom_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { updateCanvasGeometry(); });
    connect(zoom_combo_, QOverload<int>::of(&QComboBox::activated),
            this, [this] {
                QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                                   QStringLiteral("midiseq"), QStringLiteral("midiseq"));
                saveZoomSetting(settings);
            });
    connect(scale_hl_check_, &QCheckBox::toggled, this, [this] { note_canvas_->update(); });
    connect(ghost_check_, &QCheckBox::toggled, this, [this] {
        ghost_cache_dirty_ = true;
        note_canvas_->update();
    });
    connect(alg_overlay_check_, &QCheckBox::toggled, this, [this] {
        alg_cache_dirty_ = true;
        note_canvas_->update();
    });
    connect(oct_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { setBaseOctave(v); });
    connect(follow_note_check_, &QCheckBox::toggled,
            this, [this](bool checked) { setFollowNoteOnInput(checked); });

    // Wire controller lane controls
    connect(lane_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &PianoRollWidget::onLaneComboChanged);
    connect(custom_cc_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int val) {
                custom_cc_number_ = static_cast<uint8_t>(std::clamp(val, 0, 127));
                updateLaneBadges();
                if (lane_canvas_) {
                    lane_canvas_->update();
                }
            });
    connect(draw_mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (!draw_mode_combo_ || idx < 0) return;
                const auto m = static_cast<ControllerDrawMode>(draw_mode_combo_->itemData(idx).toInt());
                draw_mode_ = m;
                curve_tension_ = defaultTensionForCurve(m);
            });
    connect(lane_res_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (!lane_res_combo_ || idx < 0) return;
                lane_res_ticks_ = std::max<Tick>(0, lane_res_combo_->itemData(idx).toLongLong());
            });
    connect(min_delta_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int val) {
                if (lane_mode_ == ControllerLaneMode::PitchBend) {
                    pb_min_delta_ = std::clamp(val, 0, 512);
                } else {
                    cc_min_delta_ = std::clamp(val, 0, 16);
                }
            });
    connect(center_zero_btn_, &QPushButton::clicked, this, [this] {
        auto* blk = currentBlock();
        if (!blk || lane_mode_ != ControllerLaneMode::PitchBend) return;
        MidiBlock before = *blk;
        MidiBlock after = *blk;
        after.setPitchBendEvent(0, 0);
        commitEdit(std::move(before), after, QStringLiteral("Center Pitch Bend"));
    });
    connect(clear_lane_btn_, &QPushButton::clicked,
            this, &PianoRollWidget::clearActiveControllerLane);
    connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
            this, [this] {
                if (note_canvas_) note_canvas_->update();
                if (lane_canvas_) lane_canvas_->update();
            });

    updateLaneControlsState();
    updateCanvasGeometry();
    scrollToPitch(60);
}

MidiBlock* PianoRollWidget::currentBlock() noexcept {
    return block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
}

const MidiBlock* PianoRollWidget::currentBlock() const noexcept {
    return block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
}

void PianoRollWidget::setSnapGridTicks(Tick ticks) {
    if (!snap_combo_) return;
    for (int i = 0; i < snap_combo_->count(); ++i) {
        if (snap_combo_->itemData(i).toLongLong() == ticks) {
            snap_combo_->setCurrentIndex(i);
            return;
        }
    }
}

Tick PianoRollWidget::snapGridTicks() const noexcept {
    return snap_combo_->currentData().toLongLong();
}

Tick PianoRollWidget::snapTick(Tick raw_tick) const noexcept {
    const Tick g = snapGridTicks();
    if (g <= 1) {
        return std::max<Tick>(0, raw_tick);
    }
    return std::max<Tick>(0, (raw_tick / g) * g);
}

Tick PianoRollWidget::snapTickNearest(Tick raw_tick) const noexcept {
    const Tick t = std::max<Tick>(0, raw_tick);
    const Tick g = snapGridTicks();
    if (g <= 1) {
        return t;
    }
    return ((t + g / 2) / g) * g;
}

double PianoRollWidget::pixelsPerTick() const noexcept {
    return zoom_combo_->currentData().toDouble();
}

int PianoRollWidget::zoomLevelCount() const noexcept {
    return zoom_combo_ ? zoom_combo_->count() : 0;
}

void PianoRollWidget::setZoomSettingsKey(const QString& key) {
    if (key.isEmpty()) {
        return;
    }
    zoom_settings_key_ = key;
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    loadZoomSetting(settings);
}

void PianoRollWidget::setZoomPixelsPerTick(double ppt, bool persist) {
    if (!zoom_combo_ || zoom_combo_->count() == 0) {
        return;
    }
    int best_idx = 0;
    double best_diff = std::fabs(zoom_combo_->itemData(0).toDouble() - ppt);
    for (int i = 1; i < zoom_combo_->count(); ++i) {
        const double diff = std::fabs(zoom_combo_->itemData(i).toDouble() - ppt);
        if (diff < best_diff) {
            best_diff = diff;
            best_idx = i;
        }
    }
    {
        QSignalBlocker sb(zoom_combo_);
        zoom_combo_->setCurrentIndex(best_idx);
    }
    updateCanvasGeometry();
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveZoomSetting(settings);
    }
}

void PianoRollWidget::stepZoom(int delta, bool persist) {
    if (!zoom_combo_ || zoom_combo_->count() == 0) {
        return;
    }
    const int next_idx = std::clamp(zoom_combo_->currentIndex() + delta, 0, zoom_combo_->count() - 1);
    setZoomPixelsPerTick(zoom_combo_->itemData(next_idx).toDouble(), persist);
}

void PianoRollWidget::resetZoom(bool persist) {
    setZoomPixelsPerTick(kDefaultZoomPpt, persist);
}

void PianoRollWidget::saveZoomSetting(QSettings& settings) const {
    settings.setValue(zoom_settings_key_, pixelsPerTick());
}

void PianoRollWidget::loadZoomSetting(QSettings& settings) {
    const double saved = settings.value(zoom_settings_key_, kDefaultZoomPpt).toDouble();
    setZoomPixelsPerTick(saved > 0.0 ? saved : kDefaultZoomPpt, false);
}

bool PianoRollWidget::eventFilter(QObject* watched, QEvent* event) {
    if (event && event->type() == QEvent::Resize &&
        ((note_scroll_ && watched == note_scroll_->viewport()) ||
         (lane_scroll_ && watched == lane_scroll_->viewport()))) {
        updateCanvasGeometry();
        return false;
    }
    if (event && event->type() == QEvent::Wheel &&
        ((note_scroll_ && watched == note_scroll_->viewport()) ||
         (lane_scroll_ && watched == lane_scroll_->viewport()))) {
        auto* we = static_cast<QWheelEvent*>(event);
        if ((we->modifiers() & Qt::ControlModifier) != 0) {
            const int dy = we->angleDelta().y();
            if (dy != 0) {
                stepZoom(dy > 0 ? 1 : -1, true);
            }
            we->accept();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void PianoRollWidget::setContext(const QString& block_id, int step_idx, int channel) {
    if (note_edit_mode_) {
        commitKeyboardNoteEdit();
    }
    block_id_ = block_id;
    clip_id_ = 0;
    clip_start_tick_ = 0;
    step_idx_ = step_idx;
    channel_ = channel;
    selected_note_id_ = 0;
    selected_note_ids_.clear();
    selected_lane_ticks_.clear();
    has_range_sel_ = false;
    mouse_note_selected_ = false;
    len_num_buf_.clear();
    cursor_tick_ = 0;
    if (const auto* blk = currentBlock()) {
        cursor_pitch_ = !blk->notes().empty() ? blk->notes().front().pitch
                                              : (blk->default_channel == 9 ? 40 : 60);
    } else {
        cursor_pitch_ = 60;
    }
    refreshFromBlock();

    scrollToPitch(static_cast<uint8_t>(std::clamp(cursor_pitch_, 0, 127)));
    updateKeyboardReadout();
}

void PianoRollWidget::setClipContext(uint64_t clip_id) {
    if (note_edit_mode_) {
        commitKeyboardNoteEdit();
    }
    const TrackClip* c = song_.findClip(clip_id);
    if (!c) {
        clip_id_ = 0;
        clip_start_tick_ = 0;
        block_id_.clear();
        selected_note_ids_.clear();
        has_range_sel_ = false;
        cursor_tick_ = 0;
        cursor_pitch_ = 60;
        refreshFromBlock();
        updateKeyboardReadout();
        return;
    }
    clip_id_ = c->id;
    clip_start_tick_ = std::max<Tick>(0, c->start_tick);
    block_id_ = QString::fromStdString(c->block_id);
    step_idx_ = -1;
    channel_ = c->track;
    selected_note_id_ = 0;
    selected_note_ids_.clear();
    selected_lane_ticks_.clear();
    has_range_sel_ = false;
    mouse_note_selected_ = false;
    len_num_buf_.clear();
    cursor_tick_ = 0;
    if (const auto* blk = currentBlock()) {
        cursor_pitch_ = !blk->notes().empty() ? blk->notes().front().pitch
                                              : (c->track == 9 ? 40 : 60);
    } else {
        cursor_pitch_ = (c->track == 9 ? 40 : 60);
    }
    refreshFromBlock();

    scrollToPitch(static_cast<uint8_t>(std::clamp(cursor_pitch_, 0, 127)));
    updateKeyboardReadout();
}

void PianoRollWidget::setStepCursorTick(Tick tick) {
    if (step_cursor_tick_ != tick) {
        step_cursor_tick_ = tick;
        if (note_canvas_) note_canvas_->update();
        if (lane_canvas_) lane_canvas_->update();
    }
}

QString PianoRollWidget::titleText() const {
    return title_label_ ? title_label_->text() : QString();
}

void PianoRollWidget::invalidateOverlayCaches() const noexcept {
    alg_cache_dirty_ = true;
    ghost_cache_dirty_ = true;
}

void PianoRollWidget::ensureAlgCache() const {
    if (cached_key_ != song_.root_key || cached_scale_ != song_.scale || cached_bpm_ != song_.bpm) {
        alg_cache_dirty_ = true;
        ghost_cache_dirty_ = true;
        cached_key_ = song_.root_key;
        cached_scale_ = song_.scale;
        cached_bpm_ = song_.bpm;
    }
    if (!alg_cache_dirty_) return;
    alg_cache_dirty_ = false;
    cached_alg_notes_.clear();
    const auto* blk = currentBlock();
    if (!blk || blk->processors().empty()) return;
    const ProcessorContext ctx{song_.bpm, 0, song_.root_key, song_.scale};
    cached_alg_notes_ = blk->renderEffectiveNotes(ctx);
}

void PianoRollWidget::ensureGhostCache() const {
    if (cached_key_ != song_.root_key || cached_scale_ != song_.scale || cached_bpm_ != song_.bpm) {
        alg_cache_dirty_ = true;
        ghost_cache_dirty_ = true;
        cached_key_ = song_.root_key;
        cached_scale_ = song_.scale;
        cached_bpm_ = song_.bpm;
    }
    if (!ghost_cache_dirty_) return;
    ghost_cache_dirty_ = false;
    cached_ghost_notes_.clear();
    const auto* blk = currentBlock();
    if (!blk || !ghost_notes_allowed_) return;
    const Tick len = (blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);

    if (clip_id_ != 0) {
        const Tick my_start = clip_start_tick_;
        const Tick my_end = my_start + len;
        for (const auto& sib_clip : song_.clips) {
            if (sib_clip.id == clip_id_) continue;
            const auto* sib = song_.findBlock(sib_clip.block_id);
            if (!sib || sib_clip.track == 9 || sib->default_channel == 9) continue;
            const Tick sib_nat = (sib->length_ticks > 0) ? sib->length_ticks : len;
            const Tick sib_span = (sib_clip.length_ticks > 0) ? sib_clip.length_ticks : sib_nat;
            const Tick sib_start = std::max<Tick>(0, sib_clip.start_tick);
            const Tick sib_end = sib_start + sib_span;
            if (sib_end <= my_start || sib_start >= my_end) continue;

            ProcessorContext ctx{song_.bpm, 0, song_.root_key, song_.scale};
            const auto rendered = sib->renderEffectiveNotes(ctx);
            const int tr_shift = static_cast<int>(
                song_.tracks[std::min<size_t>(sib_clip.track, kNumChannels - 1)].transpose);
            for (Tick tile = 0; tile < sib_span; tile += sib_nat) {
                const Tick rem = sib_span - tile;
                for (const auto& n : rendered) {
                    if (n.start_tick < 0 || n.start_tick >= rem) continue;
                    const Tick dur = std::min<Tick>(std::max<Tick>(1, n.duration_tick), rem - n.start_tick);
                    const Tick g_start = sib_start + tile + n.start_tick;
                    const Tick g_end = g_start + dur;
                    if (g_end <= my_start || g_start >= my_end) continue;
                    const Tick l_start = std::max<Tick>(0, g_start - my_start);
                    const Tick l_end = std::min<Tick>(len, g_end - my_start);
                    const uint8_t pitch = static_cast<uint8_t>(
                        std::clamp(static_cast<int>(n.pitch) + tr_shift, 0, 127));
                    cached_ghost_notes_.push_back({l_start, l_end, pitch});
                }
            }
        }
    } else if (step_idx_ >= 0 && step_idx_ < static_cast<int>(song_.steps.size())) {
        const auto& step = song_.steps[static_cast<size_t>(step_idx_)];
        for (int ch = 0; ch < kNumChannels; ++ch) {
            const auto& bid = step.block_ids[static_cast<size_t>(ch)];
            if (bid.empty() || bid == blk->id) continue;
            const auto* sib = song_.findBlock(bid);
            if (!sib || sib->default_channel == 9) continue;
            const Tick sib_len = (sib->length_ticks > 0) ? sib->length_ticks : len;
            for (Tick tile = 0; tile < len; tile += sib_len) {
                for (const auto& n : sib->notes()) {
                    const Tick st = tile + n.start_tick;
                    if (st >= len) continue;
                    cached_ghost_notes_.push_back({st, std::min<Tick>(len, st + n.duration_tick), n.pitch});
                }
            }
        }
    }
}

void PianoRollWidget::refreshFromBlock() {
    invalidateOverlayCaches();
    pruneControllerSelection();
    if (const auto* blk = currentBlock()) {
        if (note_edit_mode_) {
            selected_note_ids_.erase(
                std::remove_if(selected_note_ids_.begin(), selected_note_ids_.end(),
                               [blk](uint64_t id) { return blk->findNote(id) == nullptr; }),
                selected_note_ids_.end());
            if (selected_note_ids_.empty()) {
                note_edit_mode_ = false;
                kbd_edit_dirty_ = false;
                has_range_sel_ = false;
            } else {
                selected_note_id_ = selected_note_ids_.front();
            }
        }
        if (blk->length_ticks > 0 && cursor_tick_ >= blk->length_ticks) {
            const Tick step = keyboardStepTicks();
            cursor_tick_ = (blk->length_ticks > step)
                               ? ((blk->length_ticks - 1) / step) * step
                               : 0;
        }
        const int disp_id = song_.displayIdForBlock(blk->id);
        title_label_->setText(disp_id > 0 ? QStringLiteral("#%1").arg(disp_id)
                                          : QString::fromStdString(blk->id));
        title_label_->setToolTip(
            QStringLiteral("%1 — %2").arg(QString::fromStdString(blk->id),
                                          QString::fromStdString(blk->name)));
    } else {
        note_edit_mode_ = false;
        kbd_edit_dirty_ = false;
        selected_note_ids_.clear();
        has_range_sel_ = false;
        title_label_->setText(QStringLiteral("#--"));
        title_label_->setToolTip(QString());
    }
    updateLaneBadges();
    updateCanvasGeometry();
}

void PianoRollWidget::setPlayheadTick(Tick block_local_tick) {
    if (playhead_tick_ != block_local_tick) {
        playhead_tick_ = block_local_tick;
        note_canvas_->update();
        if (lane_canvas_) {
            lane_canvas_->update();
        }
    }
}

void PianoRollWidget::syncLaneViewportMargin() {
    if (!note_scroll_ || !lane_scroll_) {
        return;
    }
    const int right_m = (note_scroll_->verticalScrollBar() &&
                         note_scroll_->verticalScrollBar()->isVisible())
                            ? note_scroll_->verticalScrollBar()->width()
                            : 0;
    static_cast<LaneScrollArea*>(lane_scroll_)->setRightViewportMargin(right_m);
}

void PianoRollWidget::updateCanvasGeometry() {
    syncLaneViewportMargin();
    if (note_canvas_) {
        const QSize nsz = note_canvas_->sizeHint();
        if (note_canvas_->minimumSize() != nsz) {
            note_canvas_->setMinimumSize(nsz);
        }
        if (note_canvas_->size() != nsz) {
            note_canvas_->resize(nsz);
        }
        note_canvas_->update();
    }
    if (lane_canvas_) {
        const QSize lsz = lane_canvas_->sizeHint();
        if (lane_canvas_->minimumSize() != lsz) {
            lane_canvas_->setMinimumSize(lsz);
        }
        if (lane_canvas_->size() != lsz) {
            lane_canvas_->resize(lsz);
        }
        lane_canvas_->update();
    }
}

void PianoRollWidget::scrollToPitch(uint8_t pitch) {
    const int target_y = kRulerHeight + (127 - static_cast<int>(pitch)) * kRowHeight;
    const int half = note_scroll_->viewport()->height() / 2;
    note_scroll_->verticalScrollBar()->setValue(std::max(0, target_y - half));
}

void PianoRollWidget::commitEdit(MidiBlock before,
                                 const MidiBlock& after,
                                 const QString& description,
                                 int merge_id,
                                 uint64_t merge_key) {
    pushBlockEdit(undo_stack_, song_, block_id_, std::move(before), after, description,
                  on_block_edited_, merge_id, merge_key);
}

bool PianoRollWidget::adjustLaneValuesForNotes(MidiBlock& target_blk,
                                               const std::vector<uint64_t>& note_ids,
                                               int dir,
                                               bool fine,
                                               uint8_t fallback_ch,
                                               QString* readout_out) const {
    if (note_ids.empty() || dir == 0) {
        return false;
    }

    if (lane_mode_ == ControllerLaneMode::Velocity) {
        bool changed = false;
        const int step_v = fine ? 1 : 8;
        int lead_vel = -1;
        int lead_pitch = 60;
        for (uint64_t id : note_ids) {
            if (auto* n = target_blk.findNote(id)) {
                const int nv = std::clamp(static_cast<int>(n->velocity) + dir * step_v, 1, 127);
                if (nv != n->velocity) {
                    n->velocity = static_cast<uint8_t>(nv);
                    changed = true;
                }
                if (lead_vel < 0) {
                    lead_vel = n->velocity;
                    lead_pitch = n->pitch;
                }
            }
        }
        if (changed && readout_out && lead_vel >= 0) {
            if (note_ids.size() > 1) {
                *readout_out = QStringLiteral("Vel (%1 notes): %2")
                                   .arg(note_ids.size())
                                   .arg(lead_vel);
            } else {
                const QString nn = QString::fromStdString(
                    TrackerProjection::formatNoteName(static_cast<uint8_t>(std::clamp(lead_pitch, 0, 127))));
                *readout_out = QStringLiteral("Vel: %1 %2").arg(nn).arg(lead_vel);
            }
        }
        return changed;
    }

    std::vector<Tick> ticks;
    ticks.reserve(note_ids.size());
    for (uint64_t id : note_ids) {
        if (const auto* n = target_blk.findNote(id)) {
            ticks.push_back(n->start_tick);
        }
    }
    if (ticks.empty()) {
        return false;
    }
    std::sort(ticks.begin(), ticks.end());
    ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());

    if (lane_mode_ == ControllerLaneMode::PitchBend) {
        const int step_pb = fine ? 64 : 512;
        std::vector<std::pair<Tick, int16_t>> updates;
        updates.reserve(ticks.size());
        bool changed = false;
        for (Tick t : ticks) {
            int cur_pb = 0;
            bool exact = false;
            for (const auto& ev : target_blk.pitchBendEvents()) {
                if (ev.tick <= t) cur_pb = ev.value;
                if (ev.tick == t) exact = true;
            }
            const int16_t new_pb = static_cast<int16_t>(std::clamp(cur_pb + dir * step_pb, -8192, 8191));
            if (new_pb != cur_pb || !exact) {
                changed = true;
            }
            updates.emplace_back(t, new_pb);
        }
        for (const auto& [t, new_pb] : updates) {
            target_blk.setPitchBendEvent(t, new_pb, fallback_ch);
        }
        if (changed && readout_out && !updates.empty()) {
            const int v = updates.front().second;
            if (updates.size() > 1) {
                *readout_out = QStringLiteral("PB (%1 pts): %2%3")
                                   .arg(updates.size())
                                   .arg(v > 0 ? QStringLiteral("+") : QString())
                                   .arg(v);
            } else {
                *readout_out = QStringLiteral("PB: %1%2")
                                   .arg(v > 0 ? QStringLiteral("+") : QString())
                                   .arg(v);
            }
        }
        return changed;
    }

    // ControlChange lane (supports discrete bound Dummy CC step=1 within 0..max_v)
    const uint8_t cc_num = activeCcNumber();
    const int max_v = activeCcMaxValue();
    const int step_cc = (max_v < 127) ? 1 : (fine ? 1 : 8);
    const int default_cc = (max_v < 127) ? 0 : 64;
    std::vector<std::pair<Tick, uint8_t>> updates;
    updates.reserve(ticks.size());
    bool changed = false;
    for (Tick t : ticks) {
        int cur_cc = default_cc;
        bool exact = false;
        for (const auto& ev : target_blk.ccEvents()) {
            if (ev.cc_number == cc_num && ev.tick <= t) cur_cc = ev.value;
            if (ev.cc_number == cc_num && ev.tick == t) exact = true;
        }
        const uint8_t new_cc = static_cast<uint8_t>(std::clamp(cur_cc + dir * step_cc, 0, max_v));
        if (new_cc != cur_cc || !exact) {
            changed = true;
        }
        updates.emplace_back(t, new_cc);
    }
    for (const auto& [t, new_cc] : updates) {
        target_blk.setCCEvent(t, cc_num, new_cc, fallback_ch);
    }
    if (changed && readout_out && !updates.empty()) {
        const QString val_lbl = activeCcValueLabel(updates.front().second);
        if (updates.size() > 1) {
            *readout_out = QStringLiteral("CC%1 (%2 pts): %3")
                               .arg(cc_num)
                               .arg(updates.size())
                               .arg(val_lbl);
        } else {
            *readout_out = QStringLiteral("CC%1: %2").arg(cc_num).arg(val_lbl);
        }
    }
    return changed;
}

uint64_t PianoRollWidget::addNoteProgrammatic(Tick start_tick,
                                              Tick duration_tick,
                                              uint8_t pitch,
                                              uint8_t velocity) {
    auto* blk = currentBlock();
    if (!blk) return 0;
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    const uint64_t new_id = after.addNote(start_tick, duration_tick, pitch, velocity);
    selected_note_id_ = new_id;
    commitEdit(std::move(before), after, QStringLiteral("Add Note"));
    return new_id;
}

bool PianoRollWidget::resizeNoteProgrammatic(uint64_t note_id, Tick new_duration_tick) {
    auto* blk = currentBlock();
    if (!blk || note_id == 0) return false;
    const auto* existing = blk->findNote(note_id);
    if (!existing) return false;
    Tick dur = std::max<Tick>(1, new_duration_tick);
    if (blk->length_ticks > 0) {
        dur = std::min<Tick>(dur, std::max<Tick>(1, blk->length_ticks - existing->start_tick));
    }
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    if (auto* n = after.findNote(note_id)) {
        n->duration_tick = dur;
    } else {
        return false;
    }
    selected_note_id_ = note_id;
    commitEdit(std::move(before), after, QStringLiteral("Resize Note"));
    setRememberedNoteDurationTicks(dur);
    return true;
}

bool PianoRollWidget::rememberLastNoteLength() {
    if (!g_remember_note_len.has_value()) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        g_remember_note_len =
            settings.value(QStringLiteral("ui/piano_roll_remember_note_length"), true).toBool();
    }
    return *g_remember_note_len;
}

void PianoRollWidget::setRememberLastNoteLength(bool enabled, bool persist) {
    g_remember_note_len = enabled;
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        settings.setValue(QStringLiteral("ui/piano_roll_remember_note_length"), enabled);
    }
}

Tick PianoRollWidget::rememberedNoteDurationTicks() noexcept {
    return g_remembered_note_dur_ticks;
}

void PianoRollWidget::setRememberedNoteDurationTicks(Tick ticks) noexcept {
    g_remembered_note_dur_ticks = (ticks > 0) ? ticks : 0;
}

void PianoRollWidget::resetRememberedNoteDuration() noexcept {
    g_remembered_note_dur_ticks = 0;
}

bool PianoRollWidget::captureSelectedNoteDuration() {
    const MidiBlock* blk = currentBlock();
    if (!blk) {
        return false;
    }
    const NoteEvent* target = nullptr;
    if (const uint64_t hit = findNoteAtCell(cursor_tick_, cursor_pitch_); hit != 0) {
        target = blk->findNote(hit);
    }
    if (!target && selected_note_id_ != 0) {
        target = blk->findNote(selected_note_id_);
    }
    if (!target && !selected_note_ids_.empty()) {
        target = blk->findNote(selected_note_ids_.front());
    }
    if (!target || target->duration_tick <= 0) {
        setLaneReadout(QStringLiteral("No note selected to copy length"));
        return false;
    }
    setRememberedNoteDurationTicks(target->duration_tick);
    if (rememberLastNoteLength()) {
        setLaneReadout(QStringLiteral("Copied Len: %1t").arg(target->duration_tick));
    } else {
        setLaneReadout(QStringLiteral("Copied Len: %1t (enable in Settings)").arg(target->duration_tick));
    }
    return true;
}

bool PianoRollWidget::deleteNoteProgrammatic(uint64_t note_id) {
    auto* blk = currentBlock();
    if (!blk || note_id == 0) return false;
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    if (!after.removeNote(note_id)) return false;
    if (selected_note_id_ == note_id) {
        selected_note_id_ = 0;
    }
    commitEdit(std::move(before), after, QStringLiteral("Delete Note"));
    return true;
}

Tick PianoRollWidget::keyboardStepTicks() const noexcept {
    const Tick g = snapGridTicks();
    return (g > 1) ? g : (kPPQ / 4);
}

uint64_t PianoRollWidget::findNoteAtCell(Tick tick, int pitch) const noexcept {
    const auto* blk = currentBlock();
    if (!blk) return 0;
    const auto& notes = blk->notes();
    // Primary match: note covering the cursor tick on this pitch (topmost wins).
    for (size_t i = notes.size(); i > 0; --i) {
        const auto& n = notes[i - 1];
        const Tick dur = std::max<Tick>(1, n.duration_tick);
        if (n.pitch == pitch && n.start_tick <= tick && tick < n.start_tick + dur) {
            return n.id;
        }
    }
    // Fallback: note starting within the cursor grid cell (handles slightly off-grid notes).
    const Tick step = keyboardStepTicks();
    for (size_t i = notes.size(); i > 0; --i) {
        const auto& n = notes[i - 1];
        if (n.pitch == pitch && n.start_tick >= tick && n.start_tick < tick + step) {
            return n.id;
        }
    }
    return 0;
}

uint64_t PianoRollWidget::findNoteStartingAtCell(Tick tick, int pitch) const noexcept {
    const auto* blk = currentBlock();
    if (!blk) return 0;
    const auto& notes = blk->notes();
    const Tick step = keyboardStepTicks();
    for (size_t i = notes.size(); i > 0; --i) {
        const auto& n = notes[i - 1];
        if (n.pitch == pitch && n.start_tick >= tick && n.start_tick < tick + step) {
            return n.id;
        }
    }
    return 0;
}

int PianoRollWidget::qwertyKeyToSemitoneOffset(int qt_key) noexcept {
    switch (qt_key) {
        // Unified single-octave entry (Scheme Q2: C..B). Use [ / ] to change octave.
        case Qt::Key_Z: return 0;   // C
        case Qt::Key_S: return 1;   // C#
        case Qt::Key_X: return 2;   // D
        case Qt::Key_D: return 3;   // D#
        case Qt::Key_C: return 4;   // E
        case Qt::Key_V: return 5;   // F
        case Qt::Key_G: return 6;   // F#
        case Qt::Key_B: return 7;   // G
        case Qt::Key_H: return 8;   // G#
        case Qt::Key_N: return 9;   // A
        case Qt::Key_J: return 10;  // A#
        case Qt::Key_M: return 11;  // B
        default: return -1;
    }
}

void PianoRollWidget::setBaseOctave(int oct) {
    base_octave_ = std::clamp(oct, 1, 7);
    if (oct_spin_) {
        QSignalBlocker sb(oct_spin_);
        oct_spin_->setValue(base_octave_);
    }
    setLaneReadout(QStringLiteral("Oct: %1 (C%1–B%1)").arg(base_octave_));
    if (follow_note_on_input_) {
        const int center_pitch = std::clamp((base_octave_ + 1) * 12 + 5, 0, 127);
        scrollToPitch(static_cast<uint8_t>(center_pitch));
    }
}

void PianoRollWidget::setFollowNoteOnInput(bool follow) {
    follow_note_on_input_ = follow;
    if (follow_note_check_) {
        QSignalBlocker sb(follow_note_check_);
        follow_note_check_->setChecked(follow_note_on_input_);
    }
}

void PianoRollWidget::scrollToNote(Tick tick, uint8_t pitch) {
    if (!note_scroll_) return;
    const double ppt = pixelsPerTick();
    const Tick step = keyboardStepTicks();
    const int cx = kKeyWidth + static_cast<int>(std::llround(static_cast<double>(std::max<Tick>(0, tick)) * ppt));
    const int cw = std::max(8, static_cast<int>(std::llround(static_cast<double>(step) * ppt)));
    const int cy = kRulerHeight + (127 - std::clamp<int>(pitch, 0, 127)) * kRowHeight;
    note_scroll_->ensureVisible(cx + cw / 2, cy + kRowHeight / 2, std::max(40, cw), kRowHeight * 2);
}

void PianoRollWidget::followEnteredNote(Tick tick, uint8_t pitch) {
    if (follow_note_on_input_) {
        scrollToNote(tick, pitch);
    }
}

void PianoRollWidget::clearRangeSelection() {
    len_num_buf_.clear();
    if (!has_range_sel_) {
        return;
    }
    has_range_sel_ = false;
    updateKeyboardReadout();
    if (note_canvas_) {
        note_canvas_->update();
    }
}

void PianoRollWidget::setRangeSelection(Tick anchor_tick, int anchor_pitch,
                                        Tick cursor_tick, int cursor_pitch) {
    const auto* blk = currentBlock();
    const Tick len = (blk && blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
    const Tick step = keyboardStepTicks();
    const Tick max_cell = (len > step) ? ((len - 1) / step) * step : 0;
    sel_anchor_tick_ = std::clamp<Tick>(snapTick(anchor_tick), 0, max_cell);
    sel_anchor_pitch_ = std::clamp(anchor_pitch, 0, 127);
    cursor_tick_ = std::clamp<Tick>(snapTick(cursor_tick), 0, max_cell);
    cursor_pitch_ = std::clamp(cursor_pitch, 0, 127);
    has_range_sel_ = true;
    ensureCursorVisible();
    updateKeyboardReadout();
    if (note_canvas_) {
        note_canvas_->update();
    }
}

bool PianoRollWidget::rangeBounds(Tick& lo_tick, Tick& hi_tick_excl,
                                  int& lo_pitch, int& hi_pitch) const noexcept {
    if (!has_range_sel_) {
        return false;
    }
    const Tick step = keyboardStepTicks();
    lo_tick = std::min(sel_anchor_tick_, cursor_tick_);
    hi_tick_excl = std::max(sel_anchor_tick_, cursor_tick_) + step;
    lo_pitch = std::min(sel_anchor_pitch_, cursor_pitch_);
    hi_pitch = std::max(sel_anchor_pitch_, cursor_pitch_);
    return true;
}

std::vector<uint64_t> PianoRollWidget::findNotesInRange() const {
    std::vector<uint64_t> out;
    Tick lo_t = 0;
    Tick hi_t = 0;
    int lo_p = 0;
    int hi_p = 0;
    if (!rangeBounds(lo_t, hi_t, lo_p, hi_p)) {
        return out;
    }
    const auto* blk = currentBlock();
    if (!blk) {
        return out;
    }
    for (const auto& n : blk->notes()) {
        const Tick note_end = n.start_tick + std::max<Tick>(1, n.duration_tick);
        if (n.pitch >= lo_p && n.pitch <= hi_p &&
            n.start_tick < hi_t && note_end > lo_t) {
            out.push_back(n.id);
        }
    }
    return out;
}

bool PianoRollWidget::isNoteSelected(uint64_t note_id) const noexcept {
    return std::find(selected_note_ids_.begin(), selected_note_ids_.end(), note_id) !=
           selected_note_ids_.end();
}

void PianoRollWidget::setKeyboardCursor(Tick tick, int pitch) {
    mouse_note_selected_ = false;
    len_num_buf_.clear();
    const auto* blk = currentBlock();
    const Tick len = (blk && blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
    const Tick step = keyboardStepTicks();
    const Tick max_cell = (len > step) ? ((len - 1) / step) * step : 0;
    cursor_tick_ = std::clamp<Tick>(snapTick(tick), 0, max_cell);
    cursor_pitch_ = std::clamp(pitch, 0, 127);
    ensureCursorVisible();
    updateKeyboardReadout();
    if (note_canvas_) {
        note_canvas_->update();
    }
}

void PianoRollWidget::ensureCursorVisible() {
    if (!note_scroll_) return;
    const double ppt = pixelsPerTick();
    const Tick step = keyboardStepTicks();
    const int cx = kKeyWidth + static_cast<int>(std::llround(static_cast<double>(cursor_tick_) * ppt));
    const int cw = std::max(8, static_cast<int>(std::llround(static_cast<double>(step) * ppt)));
    const int cy = kRulerHeight + (127 - std::clamp(cursor_pitch_, 0, 127)) * kRowHeight;
    note_scroll_->ensureVisible(cx + cw / 2, cy + kRowHeight / 2, std::max(40, cw), kRowHeight * 2);
}

bool PianoRollWidget::commitLengthInputBuffer(bool keep_mouse_selected) {
    if (len_num_buf_.isEmpty()) {
        return false;
    }
    const int units = len_num_buf_.toInt();
    len_num_buf_.clear();
    MidiBlock* blk = currentBlock();
    if (!blk || units < 1) {
        updateKeyboardReadout();
        if (note_canvas_) note_canvas_->update();
        return false;
    }

    const Tick step = keyboardStepTicks();
    const Tick len = (blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);

    if (note_edit_mode_) {
        bool changed = false;
        Tick applied_lead = 0;
        for (uint64_t id : selected_note_ids_) {
            if (auto* n = blk->findNote(id)) {
                const Tick raw_d = static_cast<Tick>(units) * step;
                const Tick max_dur = (len > 0)
                                         ? std::max<Tick>(1, len - n->start_tick)
                                         : raw_d;
                const Tick new_dur = std::clamp<Tick>(raw_d, 1, max_dur);
                if (new_dur != n->duration_tick) {
                    n->duration_tick = new_dur;
                    changed = true;
                }
                if (id == selected_note_id_) {
                    applied_lead = new_dur;
                }
            }
        }
        if (applied_lead > 0) {
            setRememberedNoteDurationTicks(applied_lead);
        }
        if (changed) {
            kbd_edit_dirty_ = true;
        }
        updateKeyboardReadout();
        if (note_canvas_) note_canvas_->update();
        if (lane_canvas_) lane_canvas_->update();
        return true;
    }

    if (selected_note_id_ != 0 && blk->findNote(selected_note_id_) != nullptr) {
        const NoteEvent* existing = blk->findNote(selected_note_id_);
        const Tick raw_d = static_cast<Tick>(units) * step;
        const Tick max_dur = (len > 0)
                                 ? std::max<Tick>(1, len - existing->start_tick)
                                 : raw_d;
        const Tick new_dur = std::clamp<Tick>(raw_d, 1, max_dur);
        MidiBlock before = *blk;
        MidiBlock after = *blk;
        if (auto* n = after.findNote(selected_note_id_)) {
            n->duration_tick = new_dur;
        }
        commitEdit(std::move(before), after, QStringLiteral("Resize Note"));
        setRememberedNoteDurationTicks(new_dur);
        mouse_note_selected_ = keep_mouse_selected;
        setLaneReadout(QStringLiteral("Len: %1 steps (%2t)").arg(units).arg(new_dur));
        if (note_canvas_) note_canvas_->update();
        if (lane_canvas_) lane_canvas_->update();
        return true;
    }

    mouse_note_selected_ = false;
    updateKeyboardReadout();
    if (note_canvas_) note_canvas_->update();
    return false;
}

void PianoRollWidget::commitKeyboardNoteEdit() {
    len_num_buf_.clear();
    mouse_note_selected_ = false;
    if (!note_edit_mode_) {
        return;
    }
    const bool dirty = kbd_edit_dirty_;
    const bool multi = selected_note_ids_.size() > 1;
    note_edit_mode_ = false;
    kbd_edit_dirty_ = false;
    selected_note_ids_.clear();
    has_range_sel_ = false;
    if (auto* blk = currentBlock(); blk && dirty) {
        if (const auto* lead = (selected_note_id_ != 0) ? blk->findNote(selected_note_id_) : nullptr) {
            setRememberedNoteDurationTicks(lead->duration_tick);
        }
        const MidiBlock after = *blk;
        commitEdit(std::move(kbd_edit_before_), after,
                   multi ? QStringLiteral("Edit Notes") : QStringLiteral("Edit Note"));
    }
    updateKeyboardReadout();
    if (note_canvas_) note_canvas_->update();
    if (lane_canvas_) lane_canvas_->update();
}

void PianoRollWidget::cancelKeyboardNoteEdit() {
    len_num_buf_.clear();
    mouse_note_selected_ = false;
    if (!note_edit_mode_) {
        return;
    }
    const bool dirty = kbd_edit_dirty_;
    note_edit_mode_ = false;
    kbd_edit_dirty_ = false;
    selected_note_ids_.clear();
    has_range_sel_ = false;
    if (auto* blk = currentBlock(); blk && dirty) {
        *blk = std::move(kbd_edit_before_);
        if (const auto* n = blk->findNote(selected_note_id_)) {
            cursor_tick_ = n->start_tick;
            cursor_pitch_ = n->pitch;
        }
        updateLaneBadges();
        updateCanvasGeometry();
    }
    updateKeyboardReadout();
    if (note_canvas_) note_canvas_->update();
    if (lane_canvas_) lane_canvas_->update();
}

void PianoRollWidget::updateKeyboardReadout() {
    if (!lane_readout_label_) return;
    if (!len_num_buf_.isEmpty()) {
        setLaneReadout(QStringLiteral("LEN: %1_ (Enter=Apply, Esc=Cancel)").arg(len_num_buf_));
        return;
    }
    const QString nn = QString::fromStdString(
        TrackerProjection::formatNoteName(static_cast<uint8_t>(std::clamp(cursor_pitch_, 0, 127))));
    if (note_edit_mode_) {
        if (selected_note_ids_.size() > 1) {
            if (lane_mode_ == ControllerLaneMode::Velocity) {
                setLaneReadout(QStringLiteral("LOCKED (%1 notes) %2").arg(selected_note_ids_.size()).arg(nn));
            } else if (lane_mode_ == ControllerLaneMode::PitchBend) {
                setLaneReadout(QStringLiteral("LOCKED (%1 notes) PB").arg(selected_note_ids_.size()));
            } else {
                setLaneReadout(QStringLiteral("LOCKED (%1 notes) CC%2")
                                   .arg(selected_note_ids_.size())
                                   .arg(activeCcNumber()));
            }
            return;
        }
        if (const auto* blk = currentBlock()) {
            const uint64_t lead_id = !selected_note_ids_.empty() ? selected_note_ids_.front() : selected_note_id_;
            if (const auto* n = blk->findNote(lead_id)) {
                if (lane_mode_ == ControllerLaneMode::Velocity) {
                    setLaneReadout(QStringLiteral("EDIT %1 V:%2 D:%3t")
                                       .arg(nn)
                                       .arg(n->velocity)
                                       .arg(n->duration_tick));
                    return;
                }
                if (lane_mode_ == ControllerLaneMode::PitchBend) {
                    int pb = 0;
                    for (const auto& ev : blk->pitchBendEvents()) {
                        if (ev.tick <= n->start_tick) pb = ev.value;
                    }
                    setLaneReadout(QStringLiteral("EDIT %1 PB:%2").arg(nn).arg(pb));
                    return;
                }
                const uint8_t cc_num = activeCcNumber();
                int cc_val = 64;
                for (const auto& ev : blk->ccEvents()) {
                    if (ev.cc_number == cc_num && ev.tick <= n->start_tick) cc_val = ev.value;
                }
                setLaneReadout(QStringLiteral("EDIT %1 CC%2:%3").arg(nn).arg(cc_num).arg(cc_val));
                return;
            }
        }
    }
    if (has_range_sel_) {
        const auto ids = findNotesInRange();
        setLaneReadout(QStringLiteral("SEL (%1 notes) %2").arg(ids.size()).arg(nn));
        return;
    }
    if (lane_mode_ == ControllerLaneMode::Velocity) {
        setLaneReadout(QStringLiteral("NAV %1 @%2").arg(nn).arg(cursor_tick_));
    }
}

bool PianoRollWidget::adjustBlockLengthBars(int delta_bars) {
    if (delta_bars == 0) {
        return false;
    }
    if (note_edit_mode_) {
        commitKeyboardNoteEdit();
    }
    auto* blk = currentBlock();
    if (!blk) {
        return false;
    }
    constexpr Tick kBarTicks = 4 * kPPQ;
    const Tick cur_len = (blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
    if (delta_bars > 0) {
        const Tick new_len = std::min<Tick>(64 * kBarTicks,
                                            cur_len + static_cast<Tick>(delta_bars) * kBarTicks);
        if (new_len == cur_len) {
            return false;
        }
        MidiBlock before = *blk;
        MidiBlock after = *blk;
        after.length_ticks = new_len;
        if (clip_id_ != 0) {
            if (auto* c = song_.findClip(clip_id_); c && c->length_ticks == cur_len) {
                c->length_ticks = 0;
            }
        }
        commitEdit(std::move(before), after, QStringLiteral("Extend Block (+1 Bar)"));
        setLaneReadout(QStringLiteral("Len: %1 bar(s)").arg(new_len / kBarTicks));
        return true;
    }

    if (cur_len <= kBarTicks) {
        setLaneReadout(QStringLiteral("Min length: 1 bar"));
        return false;
    }
    const Tick new_len = std::max<Tick>(kBarTicks,
                                        cur_len + static_cast<Tick>(delta_bars) * kBarTicks);
    for (const auto& n : blk->notes()) {
        const Tick note_end = n.start_tick + std::max<Tick>(1, n.duration_tick);
        if (n.start_tick >= new_len || note_end > new_len) {
            setLaneReadout(QStringLiteral("Bar has notes (clear first)"));
            return false;
        }
    }
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    after.length_ticks = new_len;
    if (clip_id_ != 0) {
        if (auto* c = song_.findClip(clip_id_); c && c->length_ticks == cur_len) {
            c->length_ticks = 0;
        }
    }
    const Tick step = keyboardStepTicks();
    if (cursor_tick_ >= new_len) {
        cursor_tick_ = (new_len > step) ? ((new_len - 1) / step) * step : 0;
    }
    commitEdit(std::move(before), after, QStringLiteral("Shrink Block (-1 Bar)"));
    setLaneReadout(QStringLiteral("Len: %1 bar(s)").arg(new_len / kBarTicks));
    return true;
}

bool PianoRollWidget::handleKeyInput(int qt_key, Qt::KeyboardModifiers modifiers) {
    const bool ctrl = (modifiers & Qt::ControlModifier) != 0;
    const bool alt = (modifiers & Qt::AltModifier) != 0;
    if (ctrl && !alt && qt_key == Qt::Key_C) {
        return captureSelectedNoteDuration();
    }
    if (ctrl || alt) {
        return false;
    }

    auto* blk = currentBlock();
    if (!blk) {
        return false;
    }

    const bool keypad = (modifiers & Qt::KeypadModifier) != 0;
    if (qt_key == Qt::Key_Asterisk) {
        adjustBlockLengthBars(1);
        return true;
    }
    if (keypad && qt_key == Qt::Key_Slash) {
        adjustBlockLengthBars(-1);
        return true;
    }
    const bool shift = (modifiers & Qt::ShiftModifier) != 0;
    const bool is_top_digit = !keypad && (qt_key >= Qt::Key_0 && qt_key <= Qt::Key_9);
    const int digit_units = is_top_digit ? ((qt_key == Qt::Key_0) ? 10 : (qt_key - Qt::Key_0)) : 0;
    const bool is_ins = (qt_key == Qt::Key_Insert) || (qt_key == Qt::Key_0 && keypad);
    const bool is_del_key = (qt_key == Qt::Key_Delete) || (qt_key == Qt::Key_Period && keypad);
    const bool is_backspace = (qt_key == Qt::Key_Backspace);
    const bool is_enter = (qt_key == Qt::Key_Return || qt_key == Qt::Key_Enter);
    const bool is_plus = (qt_key == Qt::Key_Plus) || (qt_key == Qt::Key_Equal);
    const bool is_minus = (qt_key == Qt::Key_Minus);
    const bool is_up = (qt_key == Qt::Key_Up) || (keypad && qt_key == Qt::Key_8);
    const bool is_down = (qt_key == Qt::Key_Down) || (keypad && qt_key == Qt::Key_2);
    const bool is_left = (qt_key == Qt::Key_Left) || (keypad && qt_key == Qt::Key_4);
    const bool is_right = (qt_key == Qt::Key_Right) || (keypad && qt_key == Qt::Key_6);
    const bool is_oct_up = (qt_key == Qt::Key_PageUp) || (keypad && qt_key == Qt::Key_9);
    const bool is_oct_down = (qt_key == Qt::Key_PageDown) || (keypad && qt_key == Qt::Key_3);

    const Tick step = keyboardStepTicks();
    const Tick len = (blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
    const Tick max_cell = (len > step) ? ((len - 1) / step) * step : 0;

    // -----------------------------------------------------------------------
    // Locked Transform Mode (entered with Enter on a range or single note)
    // -----------------------------------------------------------------------
    if (note_edit_mode_) {
        selected_note_ids_.erase(
            std::remove_if(selected_note_ids_.begin(), selected_note_ids_.end(),
                           [blk](uint64_t id) { return blk->findNote(id) == nullptr; }),
            selected_note_ids_.end());
        if (selected_note_ids_.empty() && selected_note_id_ != 0 && blk->findNote(selected_note_id_)) {
            selected_note_ids_.push_back(selected_note_id_);
        }
        if (selected_note_ids_.empty()) {
            note_edit_mode_ = false;
            kbd_edit_dirty_ = false;
            has_range_sel_ = false;
            updateKeyboardReadout();
            if (note_canvas_) note_canvas_->update();
            return true;
        }
        selected_note_id_ = selected_note_ids_.front();

        const NoteEvent* lead = blk->findNote(selected_note_id_);
        const uint8_t note_ch = (channel_ >= 0 && channel_ < kNumChannels)
                                    ? static_cast<uint8_t>(channel_)
                                    : (lead ? lead->channel : blk->default_channel);

        // 2-digit duration entry (1..99 steps) while note(s) are locked via Enter
        if (is_top_digit) {
            const QChar ch(QLatin1Char('0' + (qt_key - Qt::Key_0)));
            if (len_num_buf_.isEmpty()) {
                if (ch == QLatin1Char('0')) {
                    return true;
                }
                len_num_buf_ = QString(ch);
            } else if (len_num_buf_.size() == 1) {
                len_num_buf_.append(ch);
            } else {
                len_num_buf_ = (ch != QLatin1Char('0')) ? QString(ch) : QString();
            }
            updateKeyboardReadout();
            if (note_canvas_) note_canvas_->update();
            return true;
        }
        if (!len_num_buf_.isEmpty()) {
            if (is_backspace) {
                len_num_buf_.chop(1);
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
                return true;
            }
            if (qt_key == Qt::Key_Escape) {
                len_num_buf_.clear();
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
                return true;
            }
            if (is_enter) {
                commitLengthInputBuffer(true);
                return true;
            }
            len_num_buf_.clear();
        }

        if (is_enter) {
            commitKeyboardNoteEdit();
            return true;
        }
        if (qt_key == Qt::Key_Escape) {
            cancelKeyboardNoteEdit();
            return true;
        }
        if (is_backspace) {
            const bool multi = selected_note_ids_.size() > 1;
            const auto to_remove = selected_note_ids_;
            for (uint64_t id : to_remove) {
                blk->removeNote(id);
            }
            MidiBlock before = std::move(kbd_edit_before_);
            const MidiBlock after = *blk;
            note_edit_mode_ = false;
            kbd_edit_dirty_ = false;
            selected_note_ids_.clear();
            has_range_sel_ = false;
            selected_note_id_ = 0;
            commitEdit(std::move(before), after,
                       multi ? QStringLiteral("Delete Selected Notes") : QStringLiteral("Delete Note"));
            updateKeyboardReadout();
            if (note_canvas_) note_canvas_->update();
            if (lane_canvas_) lane_canvas_->update();
            return true;
        }
        if (is_up || is_down || is_oct_up || is_oct_down) {
            const int req_delta = is_up ? 1 : (is_down ? -1 : (is_oct_up ? 12 : -12));
            int min_p = 127;
            int max_p = 0;
            for (uint64_t id : selected_note_ids_) {
                if (const auto* n = blk->findNote(id)) {
                    min_p = std::min(min_p, static_cast<int>(n->pitch));
                    max_p = std::max(max_p, static_cast<int>(n->pitch));
                }
            }
            int delta = req_delta;
            if (delta > 0) {
                delta = std::min(delta, 127 - max_p);
            } else {
                delta = std::max(delta, -min_p);
            }
            if (delta != 0) {
                for (uint64_t id : selected_note_ids_) {
                    if (auto* n = blk->findNote(id)) {
                        n->pitch = static_cast<uint8_t>(std::clamp(static_cast<int>(n->pitch) + delta, 0, 127));
                    }
                }
                cursor_pitch_ = std::clamp(cursor_pitch_ + delta, 0, 127);
                if (has_range_sel_) {
                    sel_anchor_pitch_ = std::clamp(sel_anchor_pitch_ + delta, 0, 127);
                }
                kbd_edit_dirty_ = true;
                if (const auto* pn = blk->findNote(selected_note_id_)) {
                    emit previewNoteRequested(note_ch, pn->pitch, pn->velocity);
                }
                ensureCursorVisible();
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
                if (lane_canvas_) lane_canvas_->update();
            }
            return true;
        }
        if (is_left || is_right) {
            const Tick req_delta = is_right ? step : -step;
            Tick min_s = std::numeric_limits<Tick>::max();
            Tick max_s = 0;
            for (uint64_t id : selected_note_ids_) {
                if (const auto* n = blk->findNote(id)) {
                    min_s = std::min(min_s, n->start_tick);
                    max_s = std::max(max_s, n->start_tick);
                }
            }
            const Tick max_start = (len > 0) ? std::max<Tick>(0, len - 1) : (max_s + step);
            Tick delta = req_delta;
            if (delta > 0) {
                delta = std::min<Tick>(delta, std::max<Tick>(0, max_start - max_s));
            } else {
                delta = std::max<Tick>(delta, -min_s);
            }
            if (delta != 0) {
                for (uint64_t id : selected_note_ids_) {
                    if (auto* n = blk->findNote(id)) {
                        n->start_tick = std::max<Tick>(0, n->start_tick + delta);
                        if (len > 0 && n->start_tick + n->duration_tick > len) {
                            n->duration_tick = std::max<Tick>(1, len - n->start_tick);
                        }
                    }
                }
                cursor_tick_ = std::clamp<Tick>(cursor_tick_ + delta, 0, max_start);
                if (has_range_sel_) {
                    sel_anchor_tick_ = std::clamp<Tick>(sel_anchor_tick_ + delta, 0, max_start);
                }
                kbd_edit_dirty_ = true;
                ensureCursorVisible();
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
                if (lane_canvas_) lane_canvas_->update();
            }
            return true;
        }
        if (is_ins) {
            bool changed = false;
            for (uint64_t id : selected_note_ids_) {
                if (auto* n = blk->findNote(id)) {
                    const Tick max_dur = (len > 0)
                                             ? std::max<Tick>(1, len - n->start_tick)
                                             : (n->duration_tick + step);
                    const Tick new_dur = std::min<Tick>(max_dur, n->duration_tick + step);
                    if (new_dur != n->duration_tick) {
                        n->duration_tick = new_dur;
                        changed = true;
                    }
                }
            }
            if (changed) {
                kbd_edit_dirty_ = true;
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
                if (lane_canvas_) lane_canvas_->update();
            }
            return true;
        }
        if (is_del_key) {
            bool changed = false;
            for (uint64_t id : selected_note_ids_) {
                if (auto* n = blk->findNote(id)) {
                    const Tick min_dur = std::min<Tick>(
                        n->duration_tick, (snapGridTicks() > 1) ? snapGridTicks() : 30);
                    const Tick new_dur = std::max<Tick>(min_dur, n->duration_tick - step);
                    if (new_dur != n->duration_tick) {
                        n->duration_tick = new_dur;
                        changed = true;
                    }
                }
            }
            if (changed) {
                kbd_edit_dirty_ = true;
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
                if (lane_canvas_) lane_canvas_->update();
            }
            return true;
        }
        if (is_plus || is_minus) {
            const int dir = is_plus ? 1 : -1;
            const bool changed = adjustLaneValuesForNotes(*blk, selected_note_ids_, dir, shift, note_ch);
            if (changed) {
                kbd_edit_dirty_ = true;
                if (lane_mode_ == ControllerLaneMode::Velocity) {
                    if (const auto* pn = blk->findNote(selected_note_id_)) {
                        emit previewNoteRequested(note_ch, pn->pitch, pn->velocity);
                    }
                    if (note_canvas_) note_canvas_->update();
                } else {
                    updateLaneBadges();
                }
                if (lane_canvas_) lane_canvas_->update();
            }
            updateKeyboardReadout();
            return true;
        }
        return false;
    }

    // -----------------------------------------------------------------------
    // Active 2-digit duration entry (mouse-selected OR cursor-on-start Scheme A+A1)
    // -----------------------------------------------------------------------
    const bool is_home = (qt_key == Qt::Key_Home) || (keypad && qt_key == Qt::Key_7);
    const bool is_end = (qt_key == Qt::Key_End) || (keypad && qt_key == Qt::Key_1);
    const bool is_nav_key =
        (is_up || is_down || is_oct_up || is_oct_down || is_left || is_right || is_home || is_end);
    const int qwerty_semi = !keypad ? qwertyKeyToSemitoneOffset(qt_key) : -1;

    if (!keypad && (qt_key == Qt::Key_BracketLeft || qt_key == Qt::Key_BracketRight)) {
        if (!len_num_buf_.isEmpty()) {
            commitLengthInputBuffer(false);
        }
        setBaseOctave(base_octave_ + (qt_key == Qt::Key_BracketRight ? 1 : -1));
        return true;
    }

    if ((mouse_note_selected_ || !len_num_buf_.isEmpty()) &&
        selected_note_id_ != 0 && blk->findNote(selected_note_id_) != nullptr) {
        if (is_top_digit) {
            const QChar ch(QLatin1Char('0' + (qt_key - Qt::Key_0)));
            if (len_num_buf_.isEmpty()) {
                if (ch == QLatin1Char('0')) {
                    return true;
                }
                len_num_buf_ = QString(ch);
            } else if (len_num_buf_.size() == 1) {
                len_num_buf_.append(ch);
            } else {
                len_num_buf_ = (ch != QLatin1Char('0')) ? QString(ch) : QString();
            }
            updateKeyboardReadout();
            if (note_canvas_) note_canvas_->update();
            return true;
        }
        if (!len_num_buf_.isEmpty()) {
            if (is_backspace) {
                len_num_buf_.chop(1);
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
                return true;
            }
            if (qt_key == Qt::Key_Escape) {
                len_num_buf_.clear();
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
                return true;
            }
            if (is_enter) {
                commitLengthInputBuffer(mouse_note_selected_);
                return true;
            }
            if (is_nav_key || qwerty_semi >= 0 || is_plus || is_minus) {
                // Scheme A1: auto-commit buffered length when moving away, entering a note, or nudging +/-.
                commitLengthInputBuffer(false);
            } else {
                len_num_buf_.clear();
            }
        }
    }

    // -----------------------------------------------------------------------
    // Navigate / RangeSelect Mode (grid cell cursor)
    // -----------------------------------------------------------------------
    if (is_nav_key) {
        Tick next_tick = cursor_tick_;
        int next_pitch = cursor_pitch_;
        if (is_up) {
            next_pitch = cursor_pitch_ + 1;
        } else if (is_down) {
            next_pitch = cursor_pitch_ - 1;
        } else if (is_oct_up) {
            next_pitch = cursor_pitch_ + 12;
        } else if (is_oct_down) {
            next_pitch = cursor_pitch_ - 12;
        } else if (is_left) {
            next_tick = std::max<Tick>(0, cursor_tick_ - step);
        } else if (is_right) {
            next_tick = std::min<Tick>(max_cell, cursor_tick_ + step);
        } else if (is_home) {
            next_tick = 0;
        } else if (is_end) {
            next_tick = max_cell;
        }
        if (shift) {
            if (!has_range_sel_) {
                sel_anchor_tick_ = cursor_tick_;
                sel_anchor_pitch_ = cursor_pitch_;
                has_range_sel_ = true;
            }
            cursor_tick_ = std::clamp<Tick>(snapTick(next_tick), 0, max_cell);
            cursor_pitch_ = std::clamp(next_pitch, 0, 127);
            ensureCursorVisible();
            updateKeyboardReadout();
            if (note_canvas_) note_canvas_->update();
        } else {
            has_range_sel_ = false;
            setKeyboardCursor(next_tick, next_pitch);
        }
        return true;
    }

    if (qt_key == Qt::Key_Escape) {
        if (has_range_sel_) {
            clearRangeSelection();
            return true;
        }
        return false;
    }

    if (is_top_digit) {
        // Scheme A + A1: if cursor sits on a note's starting cell, start 2-digit length entry
        // directly instead of stacking a duplicate note.
        if (const uint64_t start_hit = findNoteStartingAtCell(cursor_tick_, cursor_pitch_);
            start_hit != 0) {
            has_range_sel_ = false;
            mouse_note_selected_ = false;
            selected_note_id_ = start_hit;
            const QChar ch(QLatin1Char('0' + (qt_key - Qt::Key_0)));
            if (ch != QLatin1Char('0')) {
                len_num_buf_ = QString(ch);
            }
            updateKeyboardReadout();
            if (note_canvas_) note_canvas_->update();
            return true;
        }
    }

    if (qwerty_semi >= 0) {
        has_range_sel_ = false;
        mouse_note_selected_ = false;
        len_num_buf_.clear();
        const int note_ch = (channel_ >= 0 && channel_ < kNumChannels)
                                ? channel_
                                : static_cast<int>(blk->default_channel);
        const int pitch_i = std::clamp((base_octave_ + 1) * 12 + qwerty_semi, 0, 127);
        const uint8_t pitch = static_cast<uint8_t>(pitch_i);
        Tick raw_dur = step;
        if (rememberLastNoteLength() && rememberedNoteDurationTicks() > 0) {
            raw_dur = rememberedNoteDurationTicks();
        }
        const Tick dur = std::max<Tick>(1, (len > 0) ? std::min<Tick>(raw_dur, len - cursor_tick_) : raw_dur);
        MidiBlock before = *blk;
        MidiBlock after = *blk;
        const uint64_t new_id = after.addNote(cursor_tick_, dur, pitch, 100, 0, note_ch);
        selected_note_id_ = new_id;
        cursor_pitch_ = pitch_i;
        commitEdit(std::move(before), after, QStringLiteral("Add Note"));
        emit previewNoteRequested(static_cast<uint8_t>(note_ch), pitch, 100);
        followEnteredNote(cursor_tick_, pitch);
        updateKeyboardReadout();
        if (note_canvas_) note_canvas_->update();
        if (lane_canvas_) lane_canvas_->update();
        return true;
    }

    if (is_ins || (is_top_digit && digit_units >= 1)) {
        has_range_sel_ = false;
        mouse_note_selected_ = false;
        len_num_buf_.clear();
        const int note_ch = (channel_ >= 0 && channel_ < kNumChannels)
                                ? channel_
                                : static_cast<int>(blk->default_channel);
        Tick raw_dur = step;
        if (is_top_digit) {
            raw_dur = static_cast<Tick>(digit_units) * step;
        } else if (rememberLastNoteLength() && rememberedNoteDurationTicks() > 0) {
            raw_dur = rememberedNoteDurationTicks();
        }
        const Tick dur = std::max<Tick>(1, (len > 0) ? std::min<Tick>(raw_dur, len - cursor_tick_) : raw_dur);
        MidiBlock before = *blk;
        MidiBlock after = *blk;
        const uint8_t note_pitch = static_cast<uint8_t>(std::clamp(cursor_pitch_, 0, 127));
        const uint64_t new_id = after.addNote(cursor_tick_, dur, note_pitch, 100, 0, note_ch);
        if (is_top_digit && digit_units >= 1) {
            setRememberedNoteDurationTicks(dur);
        }
        selected_note_id_ = new_id;
        commitEdit(std::move(before), after, QStringLiteral("Add Note"));
        emit previewNoteRequested(static_cast<uint8_t>(note_ch), note_pitch, 100);
        followEnteredNote(cursor_tick_, note_pitch);
        // Stay in Navigate Mode after adding a note.
        updateKeyboardReadout();
        if (note_canvas_) note_canvas_->update();
        if (lane_canvas_) lane_canvas_->update();
        return true;
    }

    if (is_plus || is_minus) {
        std::vector<uint64_t> target_ids;
        if (has_range_sel_) {
            target_ids = findNotesInRange();
        } else if (const uint64_t start_hit = findNoteStartingAtCell(cursor_tick_, cursor_pitch_);
                   start_hit != 0) {
            target_ids = {start_hit};
        }
        if (target_ids.empty()) {
            return false;
        }
        const int dir = is_plus ? 1 : -1;
        const auto* lead_in = blk->findNote(target_ids.front());
        const uint8_t note_ch = (channel_ >= 0 && channel_ < kNumChannels)
                                    ? static_cast<uint8_t>(channel_)
                                    : (lead_in ? lead_in->channel : blk->default_channel);
        MidiBlock before = *blk;
        MidiBlock after = *blk;
        QString readout;
        const bool changed = adjustLaneValuesForNotes(after, target_ids, dir, shift, note_ch, &readout);
        if (changed) {
            uint64_t merge_key = 14695981039346656037ULL;
            auto mix = [&](uint64_t v) noexcept {
                merge_key ^= v;
                merge_key *= 1099511628211ULL;
            };
            mix(static_cast<uint64_t>(lane_mode_));
            mix(static_cast<uint64_t>(activeCcNumber()));
            mix(static_cast<uint64_t>(target_ids.size()));
            for (uint64_t id : target_ids) {
                mix(id);
            }
            const QString desc =
                (lane_mode_ == ControllerLaneMode::Velocity)
                    ? (target_ids.size() > 1 ? QStringLiteral("Adjust Notes Velocity")
                                             : QStringLiteral("Adjust Note Velocity"))
                    : (lane_mode_ == ControllerLaneMode::PitchBend
                           ? QStringLiteral("Adjust Pitch Bend")
                           : QStringLiteral("Adjust CC%1").arg(activeCcNumber()));
            commitEdit(std::move(before), after, desc, /*merge_id=*/1001, merge_key);
            selected_note_id_ = target_ids.front();
            if (lane_mode_ == ControllerLaneMode::Velocity) {
                if (const auto* pn = blk->findNote(selected_note_id_)) {
                    emit previewNoteRequested(note_ch, pn->pitch, pn->velocity);
                }
                if (note_canvas_) note_canvas_->update();
            } else {
                updateLaneBadges();
            }
            if (!readout.isEmpty()) {
                setLaneReadout(readout);
            }
            if (lane_canvas_) lane_canvas_->update();
        }
        return true;
    }

    if (is_del_key || is_backspace) {
        if (has_range_sel_) {
            const auto ids = findNotesInRange();
            has_range_sel_ = false;
            if (!ids.empty()) {
                MidiBlock before = *blk;
                MidiBlock after = *blk;
                for (uint64_t id : ids) {
                    after.removeNote(id);
                    if (selected_note_id_ == id) {
                        selected_note_id_ = 0;
                    }
                }
                commitEdit(std::move(before), after,
                           ids.size() > 1 ? QStringLiteral("Delete Selected Notes")
                                          : QStringLiteral("Delete Note"));
            }
            updateKeyboardReadout();
            if (note_canvas_) note_canvas_->update();
            if (lane_canvas_) lane_canvas_->update();
            return true;
        }
        const uint64_t hit_id = findNoteAtCell(cursor_tick_, cursor_pitch_);
        if (hit_id != 0) {
            deleteNoteProgrammatic(hit_id);
        }
        return true;
    }

    if (is_enter) {
        if (has_range_sel_) {
            auto ids = findNotesInRange();
            if (!ids.empty()) {
                kbd_edit_before_ = *blk;
                kbd_edit_dirty_ = false;
                selected_note_ids_ = std::move(ids);
                selected_note_id_ = selected_note_ids_.front();
                note_edit_mode_ = true;
                if (const auto* n = blk->findNote(selected_note_id_)) {
                    const uint8_t note_ch = (channel_ >= 0 && channel_ < kNumChannels)
                                                ? static_cast<uint8_t>(channel_)
                                                : n->channel;
                    emit previewNoteRequested(note_ch, n->pitch, n->velocity);
                }
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
            }
            return true;
        }
        const uint64_t hit_id = findNoteAtCell(cursor_tick_, cursor_pitch_);
        if (hit_id != 0) {
            const auto* n = blk->findNote(hit_id);
            if (n) {
                kbd_edit_before_ = *blk;
                kbd_edit_dirty_ = false;
                selected_note_ids_ = {hit_id};
                selected_note_id_ = hit_id;
                note_edit_mode_ = true;
                cursor_tick_ = n->start_tick;
                cursor_pitch_ = n->pitch;
                const uint8_t note_ch = (channel_ >= 0 && channel_ < kNumChannels)
                                            ? static_cast<uint8_t>(channel_)
                                            : n->channel;
                emit previewNoteRequested(note_ch, n->pitch, n->velocity);
                ensureCursorVisible();
                updateKeyboardReadout();
                if (note_canvas_) note_canvas_->update();
            }
        }
        return true;
    }

    return false;
}

void PianoRollWidget::onLaneComboChanged(int index) {
    if (!lane_combo_ || index < 0) {
        return;
    }
    const int data_id = lane_combo_->itemData(index).toInt();
    if (data_id == kLaneDataVelocity) {
        lane_mode_ = ControllerLaneMode::Velocity;
        setLaneReadout(QStringLiteral("Vel: -"));
    } else if (data_id == kLaneDataPitchBend) {
        lane_mode_ = ControllerLaneMode::PitchBend;
        setLaneReadout(QStringLiteral("PB: 0"));
    } else {
        lane_mode_ = ControllerLaneMode::ControlChange;
        if (data_id == kLaneDataCustomCC && custom_cc_spin_) {
            custom_cc_number_ = static_cast<uint8_t>(std::clamp(custom_cc_spin_->value(), 0, 127));
        }
        setLaneReadout(QStringLiteral("CC%1: -").arg(activeCcNumber()));
    }
    updateLaneControlsState();
    if (lane_canvas_) {
        lane_canvas_->update();
    }
}

void PianoRollWidget::setControllerLaneMode(ControllerLaneMode mode, uint8_t cc_number) {
    lane_mode_ = mode;
    if (!lane_combo_) {
        return;
    }
    if (mode == ControllerLaneMode::Velocity) {
        const int idx = lane_combo_->findData(kLaneDataVelocity);
        if (idx >= 0) lane_combo_->setCurrentIndex(idx);
    } else if (mode == ControllerLaneMode::PitchBend) {
        const int idx = lane_combo_->findData(kLaneDataPitchBend);
        if (idx >= 0) lane_combo_->setCurrentIndex(idx);
    } else {
        const int num = static_cast<int>(cc_number & 0x7F);
        const int preset_idx = lane_combo_->findData(num);
        if (preset_idx >= 0) {
            lane_combo_->setCurrentIndex(preset_idx);
        } else {
            custom_cc_number_ = static_cast<uint8_t>(num);
            if (custom_cc_spin_) {
                QSignalBlocker sb(custom_cc_spin_);
                custom_cc_spin_->setValue(num);
            }
            const int custom_idx = lane_combo_->findData(kLaneDataCustomCC);
            if (custom_idx >= 0) {
                lane_combo_->setCurrentIndex(custom_idx);
            }
        }
    }
    selected_lane_ticks_.clear();
    updateLaneControlsState();
    updateLaneBadges();
    if (lane_canvas_) {
        lane_canvas_->update();
    }
}

void PianoRollWidget::selectCcLane(uint8_t cc_number) {
    setControllerLaneMode(ControllerLaneMode::ControlChange, cc_number);
    if (activeCcMaxValue() < 127) {
        setControllerDrawMode(ControllerDrawMode::StepHold);
    }
    if (lane_canvas_) {
        lane_canvas_->update();
    }
}

bool PianoRollWidget::isBoundDummyCc(uint8_t cc_number) const noexcept {
    const auto* blk = currentBlock();
    if (!blk) {
        return false;
    }
    return blk->processors().boundCcMask(false)[cc_number & 0x7F];
}

int PianoRollWidget::activeCcMaxValue() const noexcept {
    if (lane_mode_ != ControllerLaneMode::ControlChange) {
        return 127;
    }
    const auto* blk = currentBlock();
    if (!blk) {
        return 127;
    }
    const uint8_t cc_num = activeCcNumber();
    size_t max_items = 0;
    const auto matrix = blk->processors().collectCcMatrix(true);
    for (const auto& e : matrix) {
        if (e.binding.cc_number == cc_num &&
            e.spec.kind == ParamControlKind::Combo &&
            e.binding.mode == CcMapMode::Direct &&
            e.spec.combo_items.size() > 1) {
            max_items = std::max(max_items, e.spec.combo_items.size());
        }
    }
    return (max_items > 1) ? static_cast<int>(max_items - 1) : 127;
}

QString PianoRollWidget::activeCcValueLabel(uint8_t cc_val) const {
    const auto* blk = currentBlock();
    if (!blk) {
        return {};
    }
    const uint8_t cc_num = activeCcNumber();
    QStringList parts;
    const auto matrix = blk->processors().collectCcMatrix(true);
    for (const auto& e : matrix) {
        if (e.binding.cc_number != cc_num) {
            continue;
        }
        const double eval = evaluateCcBindingValue(e.spec, e.binding, cc_val);
        parts.push_back(QString::fromStdString(formatEvaluatedParamValue(e.spec, eval)));
    }
    return parts.join(QStringLiteral(" / "));
}

uint8_t PianoRollWidget::activeCcNumber() const noexcept {
    if (!lane_combo_) {
        return custom_cc_number_;
    }
    const int data_id = lane_combo_->currentData().toInt();
    if (data_id >= 0 && data_id <= 127) {
        return static_cast<uint8_t>(data_id);
    }
    return static_cast<uint8_t>(custom_cc_number_ & 0x7F);
}

double PianoRollWidget::defaultTensionForCurve(ControllerDrawMode mode) noexcept {
    switch (mode) {
        case ControllerDrawMode::ExpEaseIn:       return 2.5;
        case ControllerDrawMode::LogFastApproach: return 2.5;
        case ControllerDrawMode::SCurve:          return 2.0;
        default:                                  return 1.0;
    }
}

double PianoRollWidget::evalControllerCurve(ControllerDrawMode mode,
                                            double u,
                                            double tension) noexcept {
    const double x = std::clamp(u, 0.0, 1.0);
    const double p = std::clamp(tension, 0.25, 5.0);
    switch (mode) {
        case ControllerDrawMode::Linear:
            return (std::abs(p - 1.0) < 1e-6) ? x : std::pow(x, p);
        case ControllerDrawMode::ExpEaseIn:
            return std::pow(x, p);
        case ControllerDrawMode::LogFastApproach:
            return 1.0 - std::pow(1.0 - x, p);
        case ControllerDrawMode::SCurve:
            return (x < 0.5)
                       ? (0.5 * std::pow(2.0 * x, p))
                       : (1.0 - 0.5 * std::pow(2.0 * (1.0 - x), p));
        case ControllerDrawMode::StepHold:
            return (x < 1.0) ? 0.0 : 1.0;
        case ControllerDrawMode::Freehand:
        case ControllerDrawMode::Select:
            return x;
    }
    return x;
}

void PianoRollWidget::setControllerDrawMode(ControllerDrawMode mode) {
    draw_mode_ = mode;
    curve_tension_ = defaultTensionForCurve(mode);
    if (draw_mode_combo_) {
        const int idx = draw_mode_combo_->findData(static_cast<int>(mode));
        if (idx >= 0) {
            QSignalBlocker sb(draw_mode_combo_);
            draw_mode_combo_->setCurrentIndex(idx);
        }
    }
}

void PianoRollWidget::setControllerLaneResolution(Tick res_ticks) {
    lane_res_ticks_ = std::max<Tick>(0, res_ticks);
    if (lane_res_combo_) {
        const int idx = lane_res_combo_->findData(static_cast<qlonglong>(lane_res_ticks_));
        if (idx >= 0) {
            QSignalBlocker sb(lane_res_combo_);
            lane_res_combo_->setCurrentIndex(idx);
        }
    }
}

Tick PianoRollWidget::effectiveControllerStepTicks() const noexcept {
    if (lane_res_ticks_ <= 0) {
        return std::max<Tick>(15, snapGridTicks());
    }
    return std::max<Tick>(1, lane_res_ticks_);
}

void PianoRollWidget::setControllerMinDelta(int delta) {
    if (lane_mode_ == ControllerLaneMode::PitchBend) {
        pb_min_delta_ = std::clamp(delta, 0, 512);
    } else {
        cc_min_delta_ = std::clamp(delta, 0, 16);
    }
    updateLaneControlsState();
}

int PianoRollWidget::controllerMinDelta() const noexcept {
    return (lane_mode_ == ControllerLaneMode::PitchBend) ? pb_min_delta_ : cc_min_delta_;
}

void PianoRollWidget::setControllerCurveTension(double tension) {
    curve_tension_ = std::clamp(tension, 0.25, 5.0);
}

void PianoRollWidget::clearControllerSelection() {
    if (!selected_lane_ticks_.empty()) {
        selected_lane_ticks_.clear();
        if (lane_canvas_) {
            lane_canvas_->update();
        }
    }
}

void PianoRollWidget::pruneControllerSelection() {
    if (selected_lane_ticks_.empty()) {
        return;
    }
    const auto* blk = currentBlock();
    if (!blk || lane_mode_ == ControllerLaneMode::Velocity) {
        selected_lane_ticks_.clear();
        return;
    }
    const uint8_t cc_num = activeCcNumber();
    selected_lane_ticks_.erase(
        std::remove_if(selected_lane_ticks_.begin(), selected_lane_ticks_.end(),
                       [&](Tick t) {
                           if (lane_mode_ == ControllerLaneMode::PitchBend) {
                               for (const auto& ev : blk->pitchBendEvents()) {
                                   if (ev.tick == t) return false;
                               }
                               return true;
                           }
                           for (const auto& ev : blk->ccEvents()) {
                               if (ev.cc_number == cc_num && ev.tick == t) return false;
                           }
                           return true;
                       }),
        selected_lane_ticks_.end());
}

void PianoRollWidget::selectControllerEventsInRange(Tick start_tick,
                                                    Tick end_tick,
                                                    int min_val,
                                                    int max_val) {
    selected_lane_ticks_.clear();
    const auto* blk = currentBlock();
    if (!blk || lane_mode_ == ControllerLaneMode::Velocity) {
        if (lane_canvas_) lane_canvas_->update();
        return;
    }
    const Tick t_lo = std::min(start_tick, end_tick);
    const Tick t_hi = std::max(start_tick, end_tick);
    const int v_lo = std::min(min_val, max_val);
    const int v_hi = std::max(min_val, max_val);
    const uint8_t cc_num = activeCcNumber();

    if (lane_mode_ == ControllerLaneMode::PitchBend) {
        for (const auto& ev : blk->pitchBendEvents()) {
            if (ev.tick >= t_lo && ev.tick <= t_hi && ev.value >= v_lo && ev.value <= v_hi) {
                selected_lane_ticks_.push_back(ev.tick);
            }
        }
    } else {
        for (const auto& ev : blk->ccEvents()) {
            if (ev.cc_number == cc_num && ev.tick >= t_lo && ev.tick <= t_hi &&
                ev.value >= v_lo && ev.value <= v_hi) {
                selected_lane_ticks_.push_back(ev.tick);
            }
        }
    }
    std::sort(selected_lane_ticks_.begin(), selected_lane_ticks_.end());
    selected_lane_ticks_.erase(std::unique(selected_lane_ticks_.begin(), selected_lane_ticks_.end()),
                               selected_lane_ticks_.end());
    if (lane_canvas_) {
        lane_canvas_->update();
    }
}

bool PianoRollWidget::nudgeSelectedControllerEvents(Tick delta_ticks, int delta_value) {
    auto* blk = currentBlock();
    if (!blk || lane_mode_ == ControllerLaneMode::Velocity || selected_lane_ticks_.empty()) {
        return false;
    }
    const Tick max_tick = (blk->length_ticks > 0) ? (blk->length_ticks - 1) : 0;
    const uint8_t cc_num = activeCcNumber();

    auto isSel = [this](Tick t) {
        return std::find(selected_lane_ticks_.begin(), selected_lane_ticks_.end(), t) !=
               selected_lane_ticks_.end();
    };

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    std::vector<Tick> next_sel;

    if (lane_mode_ == ControllerLaneMode::PitchBend) {
        std::vector<std::pair<Tick, int16_t>> moved;
        auto& pbs = after.pitchBendEventsMutable();
        for (const auto& ev : pbs) {
            if (isSel(ev.tick)) {
                moved.emplace_back(ev.tick, ev.value);
            }
        }
        if (moved.empty()) return false;
        pbs.erase(std::remove_if(pbs.begin(), pbs.end(),
                                 [&](const PitchBendEvent& ev) { return isSel(ev.tick); }),
                  pbs.end());
        for (const auto& pr : moved) {
            const Tick nt = std::clamp<Tick>(pr.first + delta_ticks, 0, max_tick);
            const int16_t nv = static_cast<int16_t>(std::clamp(static_cast<int>(pr.second) + delta_value, -8192, 8191));
            after.setPitchBendEvent(nt, nv);
            next_sel.push_back(nt);
        }
        std::sort(next_sel.begin(), next_sel.end());
        next_sel.erase(std::unique(next_sel.begin(), next_sel.end()), next_sel.end());
        selected_lane_ticks_ = std::move(next_sel);
        commitEdit(std::move(before), after, QStringLiteral("Nudge Pitch Bend"));
    } else {
        std::vector<std::pair<Tick, uint8_t>> moved;
        auto& ccs = after.ccEventsMutable();
        for (const auto& ev : ccs) {
            if (ev.cc_number == cc_num && isSel(ev.tick)) {
                moved.emplace_back(ev.tick, ev.value);
            }
        }
        if (moved.empty()) return false;
        ccs.erase(std::remove_if(ccs.begin(), ccs.end(),
                                 [&](const CCEvent& ev) {
                                     return ev.cc_number == cc_num && isSel(ev.tick);
                                 }),
                  ccs.end());
        const int max_v = activeCcMaxValue();
        for (const auto& pr : moved) {
            const Tick nt = std::clamp<Tick>(pr.first + delta_ticks, 0, max_tick);
            const uint8_t nv = static_cast<uint8_t>(std::clamp(static_cast<int>(pr.second) + delta_value, 0, max_v));
            after.setCCEvent(nt, cc_num, nv);
            next_sel.push_back(nt);
        }
        std::sort(next_sel.begin(), next_sel.end());
        next_sel.erase(std::unique(next_sel.begin(), next_sel.end()), next_sel.end());
        selected_lane_ticks_ = std::move(next_sel);
        commitEdit(std::move(before), after, QStringLiteral("Nudge CC%1").arg(cc_num));
    }
    return true;
}

bool PianoRollWidget::deleteSelectedControllerEvents() {
    auto* blk = currentBlock();
    if (!blk || lane_mode_ == ControllerLaneMode::Velocity || selected_lane_ticks_.empty()) {
        return false;
    }
    const uint8_t cc_num = activeCcNumber();
    auto isSel = [this](Tick t) {
        return std::find(selected_lane_ticks_.begin(), selected_lane_ticks_.end(), t) !=
               selected_lane_ticks_.end();
    };

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    bool removed = false;
    if (lane_mode_ == ControllerLaneMode::PitchBend) {
        auto& pbs = after.pitchBendEventsMutable();
        const size_t n0 = pbs.size();
        pbs.erase(std::remove_if(pbs.begin(), pbs.end(),
                                 [&](const PitchBendEvent& ev) { return isSel(ev.tick); }),
                  pbs.end());
        removed = (pbs.size() != n0);
        selected_lane_ticks_.clear();
        if (removed) commitEdit(std::move(before), after, QStringLiteral("Delete Pitch Bend"));
    } else {
        auto& ccs = after.ccEventsMutable();
        const size_t n0 = ccs.size();
        ccs.erase(std::remove_if(ccs.begin(), ccs.end(),
                                 [&](const CCEvent& ev) {
                                     return ev.cc_number == cc_num && isSel(ev.tick);
                                 }),
                  ccs.end());
        removed = (ccs.size() != n0);
        selected_lane_ticks_.clear();
        if (removed) commitEdit(std::move(before), after, QStringLiteral("Delete CC%1").arg(cc_num));
    }
    return removed;
}

QWidget* PianoRollWidget::controllerLaneCanvasWidget() const noexcept {
    return lane_canvas_;
}

void PianoRollWidget::drawControllerRampProgrammatic(Tick start_tick,
                                                     int start_val,
                                                     Tick end_tick,
                                                     int end_val,
                                                     Tick step_ticks) {
    const ControllerDrawMode curve_mode =
        (draw_mode_ == ControllerDrawMode::Freehand || draw_mode_ == ControllerDrawMode::Select)
            ? ControllerDrawMode::Linear
            : draw_mode_;
    const double tension =
        (draw_mode_ == ControllerDrawMode::Freehand || draw_mode_ == ControllerDrawMode::Select)
            ? 1.0
            : curve_tension_;
    drawControllerCurveInternal(start_tick, start_val, end_tick, end_val,
                                step_ticks, curve_mode, tension);
}

void PianoRollWidget::drawControllerCurveInternal(Tick start_tick,
                                                  int start_val,
                                                  Tick end_tick,
                                                  int end_val,
                                                  Tick step_ticks,
                                                  ControllerDrawMode curve_mode,
                                                  double tension) {
    auto* blk = currentBlock();
    if (!blk || lane_mode_ == ControllerLaneMode::Velocity) {
        return;
    }

    Tick t1 = std::max<Tick>(0, start_tick);
    Tick t2 = std::max<Tick>(0, end_tick);
    int v1 = start_val;
    int v2 = end_val;
    if (t1 > t2) {
        std::swap(t1, t2);
        std::swap(v1, v2);
    }
    const Tick step = (step_ticks > 0) ? step_ticks : effectiveControllerStepTicks();
    const int min_delta = controllerMinDelta();

    MidiBlock before = *blk;
    MidiBlock after = *blk;

    if (lane_mode_ == ControllerLaneMode::PitchBend) {
        after.erasePitchBendRange(t1, t2);
        const int16_t sv1 = static_cast<int16_t>(std::clamp(v1, -8192, 8191));
        const int16_t sv2 = static_cast<int16_t>(std::clamp(v2, -8192, 8191));
        if (t1 == t2) {
            after.setPitchBendEvent(t1, sv2);
        } else if (curve_mode == ControllerDrawMode::StepHold) {
            after.setPitchBendEvent(t1, sv1);
            if (sv2 != sv1) after.setPitchBendEvent(t2, sv2);
        } else {
            after.setPitchBendEvent(t1, sv1);
            int last_val = sv1;
            const int steps = std::max(1, static_cast<int>((t2 - t1) / step));
            for (int i = 1; i < steps; ++i) {
                const double alpha = static_cast<double>(i) / static_cast<double>(steps);
                const Tick t = static_cast<Tick>(std::llround(t1 + alpha * static_cast<double>(t2 - t1)));
                if (t <= t1 || t >= t2) continue;
                const double f = evalControllerCurve(curve_mode, alpha, tension);
                const int v = std::clamp(static_cast<int>(std::llround(v1 + f * static_cast<double>(v2 - v1))),
                                         -8192, 8191);
                if (min_delta == 0 || std::abs(v - last_val) >= min_delta) {
                    after.setPitchBendEvent(t, static_cast<int16_t>(v));
                    last_val = v;
                }
            }
            if (sv2 != last_val || min_delta == 0) {
                after.setPitchBendEvent(t2, sv2);
            }
        }
        after.thinPitchBend(1);
        commitEdit(std::move(before), after, QStringLiteral("Draw Pitch Bend Curve"));
    } else {
        const uint8_t cc_num = activeCcNumber();
        const int eff_min_delta = isBoundDummyCc(cc_num) ? std::min(min_delta, 1) : min_delta;
        after.eraseCCRange(cc_num, t1, t2);
        const uint8_t sv1 = static_cast<uint8_t>(std::clamp(v1, 0, 127));
        const uint8_t sv2 = static_cast<uint8_t>(std::clamp(v2, 0, 127));
        if (t1 == t2) {
            after.setCCEvent(t1, cc_num, sv2);
        } else if (curve_mode == ControllerDrawMode::StepHold) {
            after.setCCEvent(t1, cc_num, sv1);
            if (sv2 != sv1) after.setCCEvent(t2, cc_num, sv2);
        } else {
            after.setCCEvent(t1, cc_num, sv1);
            int last_val = sv1;
            const int steps = std::max(1, static_cast<int>((t2 - t1) / step));
            for (int i = 1; i < steps; ++i) {
                const double alpha = static_cast<double>(i) / static_cast<double>(steps);
                const Tick t = static_cast<Tick>(std::llround(t1 + alpha * static_cast<double>(t2 - t1)));
                if (t <= t1 || t >= t2) continue;
                const double f = evalControllerCurve(curve_mode, alpha, tension);
                const int v = std::clamp(static_cast<int>(std::llround(v1 + f * static_cast<double>(v2 - v1))),
                                         0, 127);
                if (eff_min_delta == 0 || std::abs(v - last_val) >= eff_min_delta) {
                    after.setCCEvent(t, cc_num, static_cast<uint8_t>(v));
                    last_val = v;
                }
            }
            if (sv2 != last_val || eff_min_delta == 0) {
                after.setCCEvent(t2, cc_num, sv2);
            }
        }
        after.thinCC(cc_num, 1);
        commitEdit(std::move(before), after, QStringLiteral("Draw CC%1 Curve").arg(cc_num));
    }
}

void PianoRollWidget::clearActiveControllerLane() {
    auto* blk = currentBlock();
    if (!blk || lane_mode_ == ControllerLaneMode::Velocity) {
        return;
    }
    selected_lane_ticks_.clear();
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    if (lane_mode_ == ControllerLaneMode::PitchBend) {
        after.clearPitchBend();
        commitEdit(std::move(before), after, QStringLiteral("Clear Pitch Bend"));
    } else {
        const uint8_t cc_num = activeCcNumber();
        after.clearCC(cc_num);
        commitEdit(std::move(before), after, QStringLiteral("Clear CC%1").arg(cc_num));
    }
}

void PianoRollWidget::updateLaneBadges() {
    if (!lane_combo_) {
        return;
    }
    const auto* blk = currentBlock();
    QSignalBlocker blocker(lane_combo_);
    const int count = lane_combo_->count();
    for (int i = 0; i < count; ++i) {
        const int data_id = lane_combo_->itemData(i).toInt();
        QString base_label;
        for (const auto& preset : kLanePresets) {
            if (preset.data_id == data_id) {
                base_label = QString::fromLatin1(preset.label);
                break;
            }
        }
        bool has_data = false;
        QString bind_suffix;
        if (blk) {
            if (data_id == kLaneDataPitchBend) {
                has_data = blk->hasPitchBend();
            } else if (data_id == kLaneDataCustomCC) {
                has_data = blk->hasCC(custom_cc_number_);
                const std::string desc = blk->processors().describeCcBindings(custom_cc_number_);
                if (!desc.empty()) {
                    bind_suffix = QStringLiteral(" [%1]").arg(QString::fromStdString(desc));
                }
            } else if (data_id >= 0 && data_id <= 127) {
                const auto cc = static_cast<uint8_t>(data_id);
                has_data = blk->hasCC(cc);
                const std::string desc = blk->processors().describeCcBindings(cc);
                if (!desc.empty()) {
                    bind_suffix = QStringLiteral(" [%1]").arg(QString::fromStdString(desc));
                }
            }
        }
        const QString full_label = base_label + bind_suffix;
        lane_combo_->setItemText(i, has_data ? (QStringLiteral("\u2022 ") + full_label) : full_label);
    }
}

void PianoRollWidget::updateLaneControlsState() {
    const int data_id = lane_combo_ ? lane_combo_->currentData().toInt() : kLaneDataVelocity;
    const bool is_pb = (lane_mode_ == ControllerLaneMode::PitchBend);
    const bool is_vel = (lane_mode_ == ControllerLaneMode::Velocity);
    const bool is_custom_cc = (data_id == kLaneDataCustomCC);

    if (custom_cc_spin_) {
        custom_cc_spin_->setEnabled(is_custom_cc);
        custom_cc_spin_->setVisible(is_custom_cc);
    }
    if (draw_mode_combo_) {
        draw_mode_combo_->setEnabled(!is_vel);
    }
    if (lane_res_combo_) {
        lane_res_combo_->setEnabled(!is_vel);
    }
    if (min_delta_spin_) {
        min_delta_spin_->setEnabled(!is_vel);
        QSignalBlocker sb(min_delta_spin_);
        if (is_pb) {
            min_delta_spin_->setRange(0, 512);
            min_delta_spin_->setSingleStep(8);
            min_delta_spin_->setValue(pb_min_delta_);
        } else {
            min_delta_spin_->setRange(0, 16);
            min_delta_spin_->setSingleStep(1);
            min_delta_spin_->setValue(cc_min_delta_);
        }
    }
    if (center_zero_btn_) {
        center_zero_btn_->setEnabled(is_pb);
    }
    if (clear_lane_btn_) {
        clear_lane_btn_->setEnabled(!is_vel);
    }
}

void PianoRollWidget::setLaneReadout(const QString& text) {
    if (lane_readout_label_) {
        lane_readout_label_->setText(text);
    }
}

void PianoRollWidget::setMaximized(bool maximized) {
    if (!max_btn_) return;
    if (max_btn_->isChecked() != maximized) {
        max_btn_->setChecked(maximized);
    }
}

bool PianoRollWidget::isMaximized() const noexcept {
    return max_btn_ && max_btn_->isChecked();
}

void PianoRollWidget::focusCanvas() {
    if (note_canvas_) {
        note_canvas_->setFocus(Qt::TabFocusReason);
        ensureCursorVisible();
        note_canvas_->update();
    }
}

QWidget* PianoRollWidget::canvasWidget() const noexcept {
    return note_canvas_;
}

void PianoRollWidget::setGhostNotesAllowed(bool allowed) {
    ghost_notes_allowed_ = allowed;
    if (ghost_check_) {
        if (!allowed) {
            ghost_check_->setChecked(false);
        }
        ghost_check_->setVisible(allowed);
    }
    if (note_canvas_) {
        note_canvas_->update();
    }
}

}  // namespace midiseq::gui
