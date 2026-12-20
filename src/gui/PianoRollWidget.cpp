#include "PianoRollWidget.hpp"

#include "UndoCommands.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/TrackerProjection.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <vector>

namespace midiseq::gui {

namespace {

constexpr int kKeyWidth = 60;
constexpr int kRulerHeight = 24;
constexpr int kRowHeight = 14;
constexpr int kNumPitches = 128;
constexpr int kResizeHandlePx = 7;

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
        const int h = kRulerHeight + kNumPitches * kRowHeight;
        return {std::max(400, w), h};
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, false);

        const auto* blk = owner_->currentBlock();
        const Tick len = (blk && blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
        const double ppt = owner_->pixelsPerTick();
        const bool is_drum = blk && (blk->default_channel == 9);
        const bool show_scale = owner_->scale_hl_check_->isChecked() && !is_drum;
        const uint16_t sc_mask = scaleBitmask(owner_->song_.scale);
        const int root_key = owner_->song_.root_key % 12;

        // 1. Background rows
        for (int pitch = 0; pitch < kNumPitches; ++pitch) {
            const int y = pitchToY(pitch);
            if (y + kRowHeight < kRulerHeight || y > height()) {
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

        // 2. Vertical grid lines (snap, beats, bars)
        const Tick snap = std::max<Tick>(120, owner_->snapGridTicks());
        for (Tick t = 0; t <= len; t += snap) {
            const int x = tickToX(t);
            const bool is_bar = (t % (4 * kPPQ) == 0);
            const bool is_beat = (t % kPPQ == 0);
            p.setPen(is_bar ? QColor(120, 130, 146)
                            : (is_beat ? QColor(80, 88, 102) : QColor(52, 58, 66)));
            p.drawLine(x, kRulerHeight, x, height());
        }

        // 3. Ghost notes from sibling tracks in the same SongStep
        if (blk && owner_->ghost_check_->isChecked() && owner_->step_idx_ >= 0 &&
            owner_->step_idx_ < static_cast<int>(owner_->song_.steps.size())) {
            const auto& step = owner_->song_.steps[static_cast<size_t>(owner_->step_idx_)];
            p.setPen(QColor(150, 135, 100, 110));
            p.setBrush(QColor(180, 160, 110, 48));
            for (int ch = 0; ch < kNumChannels; ++ch) {
                const auto& bid = step.block_ids[static_cast<size_t>(ch)];
                if (bid.empty() || bid == blk->id) {
                    continue;
                }
                const auto* sib = owner_->song_.findBlock(bid);
                if (!sib || sib->default_channel == 9) {
                    continue;
                }
                const Tick sib_len = (sib->length_ticks > 0) ? sib->length_ticks : len;
                for (Tick tile = 0; tile < len; tile += sib_len) {
                    for (const auto& n : sib->notes()) {
                        const Tick st = tile + n.start_tick;
                        if (st >= len) continue;
                        const int x = tickToX(st);
                        const int w = std::max(3, static_cast<int>(std::llround(n.duration_tick * ppt)));
                        const int y = pitchToY(n.pitch);
                        p.drawRect(x, y + 2, w, kRowHeight - 4);
                    }
                }
            }
        }

        // 4. Algorithmic rendered preview overlay (dashed cyan outline)
        if (blk && owner_->alg_overlay_check_->isChecked() && !blk->processors().empty()) {
            const ProcessorContext ctx{owner_->song_.bpm, 0, owner_->song_.root_key, owner_->song_.scale};
            const auto rendered = blk->renderEffectiveNotes(ctx);
            QPen alg_pen(QColor(79, 195, 247, 175), 1, Qt::DashLine);
            p.setPen(alg_pen);
            p.setBrush(QColor(79, 195, 247, 36));
            for (const auto& n : rendered) {
                const int x = tickToX(n.start_tick);
                const int w = std::max(4, static_cast<int>(std::llround(n.duration_tick * ppt)));
                const int y = pitchToY(n.pitch);
                p.drawRect(x, y + 1, w, kRowHeight - 2);
            }
        }

        // 5. Editable source notes
        if (blk) {
            for (const auto& n : blk->notes()) {
                const int x = tickToX(n.start_tick);
                const int w = std::max(5, static_cast<int>(std::llround(n.duration_tick * ppt)));
                const int y = pitchToY(n.pitch);
                const bool selected = (n.id == owner_->selected_note_id_);
                const int vel_tint = 90 + (static_cast<int>(n.velocity) * 140) / 127;
                const QColor fill = selected
                                        ? QColor(255, 193, 7)
                                        : (is_drum ? QColor(vel_tint, 110, 72)
                                                   : QColor(56, vel_tint, 128));
                p.setBrush(fill);
                p.setPen(selected ? QColor(255, 255, 255) : QColor(18, 24, 30));
                p.drawRect(x, y + 1, w, kRowHeight - 2);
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
                const int bar = static_cast<int>(t / (4 * kPPQ)) + 1;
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

        // 8. Live playhead line
        if (owner_->playhead_tick_ >= 0 && owner_->playhead_tick_ <= len) {
            const int px = tickToX(owner_->playhead_tick_);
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

        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());
        if (my < kRulerHeight) {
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

        if (hit_id != 0) {
            owner_->selected_note_id_ = hit_id;
            const auto* n = blk->findNote(hit_id);
            if (!n) return;
            before_drag_ = *blk;
            drag_note_id_ = hit_id;
            drag_start_tick_ = n->start_tick;
            drag_start_dur_ = n->duration_tick;
            drag_start_pitch_ = n->pitch;
            drag_anchor_tick_ = xToTick(mx);
            drag_mode_ = drag_resize_edge_ ? DragMode::Resize : DragMode::Move;
            emit owner_->previewNoteRequested(n->channel, n->pitch, n->velocity);
            update();
        } else {
            // Create new note and allow dragging its length right away.
            before_drag_ = *blk;
            const Tick start = owner_->snapTick(xToTick(mx));
            const Tick def_dur = std::max<Tick>(120, owner_->snapGridTicks());
            const uint64_t new_id = blk->addNote(start, def_dur, static_cast<uint8_t>(pitch), 100);
            owner_->selected_note_id_ = new_id;
            drag_note_id_ = new_id;
            drag_start_tick_ = start;
            drag_start_dur_ = def_dur;
            drag_start_pitch_ = pitch;
            drag_anchor_tick_ = start;
            drag_mode_ = DragMode::CreateResize;
            emit owner_->previewNoteRequested(blk->default_channel, static_cast<uint8_t>(pitch), 100);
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
        drag_mode_ = DragMode::None;
        drag_note_id_ = 0;

        if (blk) {
            const MidiBlock after = *blk;
            const QString desc = (finished == DragMode::CreateResize)
                                     ? QStringLiteral("Add Note")
                                     : (finished == DragMode::Resize
                                            ? QStringLiteral("Resize Note")
                                            : QStringLiteral("Move Note"));
            owner_->commitEdit(std::move(before_drag_), after, desc);
        }
    }

    void keyPressEvent(QKeyEvent* ev) override {
        if (ev->key() == Qt::Key_Delete || ev->key() == Qt::Key_Backspace) {
            owner_->deleteSelectedNote();
            ev->accept();
            return;
        }
        QWidget::keyPressEvent(ev);
    }

private:
    enum class DragMode { None, Move, Resize, CreateResize };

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
    int drag_start_pitch_ = 60;
    MidiBlock before_drag_;
};

// ===========================================================================
// Internal Velocity Lane Canvas
// ===========================================================================
class VelocityLaneCanvas : public QWidget {
public:
    explicit VelocityLaneCanvas(PianoRollWidget* owner, QWidget* parent = nullptr)
        : QWidget(parent), owner_(owner) {
        setMinimumHeight(72);
    }

    QSize sizeHint() const override {
        const auto* blk = owner_->currentBlock();
        const Tick len = (blk && blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
        const int w = kKeyWidth + static_cast<int>(std::ceil(len * owner_->pixelsPerTick())) + 60;
        return {std::max(400, w), 80};
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(28, 32, 38));

        // Left label gutter
        p.fillRect(0, 0, kKeyWidth, height(), QColor(22, 25, 30));
        p.setPen(QColor(170, 178, 192));
        QFont f = p.font();
        f.setPointSize(8);
        p.setFont(f);
        p.drawText(6, height() / 2 + 4, QStringLiteral("Vel"));

        const auto* blk = owner_->currentBlock();
        if (!blk) {
            return;
        }
        const Tick len = (blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
        const double ppt = owner_->pixelsPerTick();

        // Subtle horizontal guides (25%, 50%, 75%)
        p.setPen(QColor(46, 52, 60));
        for (int pct : {25, 50, 75}) {
            const int y = height() - (height() * pct) / 100;
            p.drawLine(kKeyWidth, y, width(), y);
        }

        // Vertical beat lines
        for (Tick t = 0; t <= len; t += kPPQ) {
            const int x = kKeyWidth + static_cast<int>(std::llround(t * ppt));
            p.setPen((t % (4 * kPPQ) == 0) ? QColor(88, 96, 110) : QColor(48, 54, 62));
            p.drawLine(x, 0, x, height());
        }

        // Velocity bars
        for (const auto& n : blk->notes()) {
            const int x = kKeyWidth + static_cast<int>(std::llround(n.start_tick * ppt));
            const int bar_h = std::max(4, ((height() - 8) * static_cast<int>(n.velocity)) / 127);
            const bool sel = (n.id == owner_->selected_note_id_);
            p.setPen(Qt::NoPen);
            p.setBrush(sel ? QColor(255, 193, 7) : QColor(79, 195, 247));
            p.drawRect(x - 2, height() - bar_h - 2, 5, bar_h);
        }
    }

    void mousePressEvent(QMouseEvent* ev) override {
        auto* blk = owner_->currentBlock();
        if (!blk || ev->button() != Qt::LeftButton) {
            return;
        }
        const int mx = static_cast<int>(ev->position().x());
        const double ppt = owner_->pixelsPerTick();
        uint64_t best_id = 0;
        int best_dist = 12;
        for (const auto& n : blk->notes()) {
            const int x = kKeyWidth + static_cast<int>(std::llround(n.start_tick * ppt));
            const int d = std::abs(mx - x);
            if (d <= best_dist) {
                best_dist = d;
                best_id = n.id;
            }
        }
        if (best_id != 0) {
            before_drag_ = *blk;
            drag_note_id_ = best_id;
            owner_->selected_note_id_ = best_id;
            applyVelocityAtY(static_cast<int>(ev->position().y()));
        }
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        if (drag_note_id_ != 0) {
            applyVelocityAtY(static_cast<int>(ev->position().y()));
        }
    }

    void mouseReleaseEvent(QMouseEvent*) override {
        if (drag_note_id_ == 0) {
            return;
        }
        drag_note_id_ = 0;
        if (auto* blk = owner_->currentBlock()) {
            const MidiBlock after = *blk;
            owner_->commitEdit(std::move(before_drag_), after, QStringLiteral("Edit Velocity"));
        }
    }

private:
    void applyVelocityAtY(int my) {
        auto* blk = owner_->currentBlock();
        if (!blk) return;
        if (auto* n = blk->findNote(drag_note_id_)) {
            const int usable = std::max(1, height() - 8);
            const int raw = ((height() - 2 - my) * 127) / usable;
            n->velocity = static_cast<uint8_t>(std::clamp(raw, 1, 127));
            update();
            if (owner_->note_canvas_) {
                owner_->note_canvas_->update();
            }
        }
    }

    PianoRollWidget* owner_ = nullptr;
    uint64_t drag_note_id_ = 0;
    MidiBlock before_drag_;
};

// ===========================================================================
// PianoRollCanvas::mouseMoveEvent (defined after VelocityLaneCanvas is complete)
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

    auto* n = blk->findNote(drag_note_id_);
    if (!n) {
        return;
    }
    const Tick cur_tick = xToTick(mx);

    if (drag_mode_ == DragMode::Move) {
        const Tick delta = cur_tick - drag_anchor_tick_;
        const Tick new_start = std::max<Tick>(0, owner_->snapTick(drag_start_tick_ + delta));
        const int new_pitch = std::clamp(yToPitch(my), 0, 127);
        n->start_tick = new_start;
        n->pitch = static_cast<uint8_t>(new_pitch);
    } else {
        const Tick end_tick = owner_->snapTick(std::max<Tick>(n->start_tick + 1, cur_tick));
        const Tick min_dur = std::max<Tick>(1, owner_->snapGridTicks());
        n->duration_tick = std::max<Tick>(min_dur, end_tick - n->start_tick);
    }
    update();
    if (owner_->vel_canvas_) {
        owner_->vel_canvas_->update();
    }
}

// ===========================================================================
// PianoRollWidget
// ===========================================================================
PianoRollWidget::PianoRollWidget(Song& song,
                                 QUndoStack* undo_stack,
                                 BlockEditedCallback on_block_edited,
                                 QWidget* parent)
    : QWidget(parent),
      song_(song),
      undo_stack_(undo_stack),
      on_block_edited_(std::move(on_block_edited)) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(2);

    // Toolbar
    auto* bar = new QHBoxLayout();
    title_label_ = new QLabel(QStringLiteral("Piano Roll: (none)"), this);
    title_label_->setStyleSheet(QStringLiteral("font-weight: bold; padding-right: 8px;"));
    bar->addWidget(title_label_);

    bar->addWidget(new QLabel(QStringLiteral("Snap:"), this));
    snap_combo_ = new QComboBox(this);
    snap_combo_->addItem(QStringLiteral("1/4"), kPPQ);
    snap_combo_->addItem(QStringLiteral("1/8"), kPPQ / 2);
    snap_combo_->addItem(QStringLiteral("1/16"), kPPQ / 4);
    snap_combo_->addItem(QStringLiteral("1/16T"), kPPQ / 6);
    snap_combo_->addItem(QStringLiteral("1/32"), kPPQ / 8);
    snap_combo_->addItem(QStringLiteral("Free"), 1);
    snap_combo_->setCurrentIndex(2);  // 1/16
    bar->addWidget(snap_combo_);

    bar->addWidget(new QLabel(QStringLiteral("Zoom:"), this));
    zoom_combo_ = new QComboBox(this);
    zoom_combo_->addItem(QStringLiteral("50%"), 0.04);
    zoom_combo_->addItem(QStringLiteral("100%"), 0.08);
    zoom_combo_->addItem(QStringLiteral("150%"), 0.12);
    zoom_combo_->addItem(QStringLiteral("200%"), 0.16);
    zoom_combo_->setCurrentIndex(1);  // 100%
    bar->addWidget(zoom_combo_);

    scale_hl_check_ = new QCheckBox(QStringLiteral("Scale"), this);
    scale_hl_check_->setChecked(true);
    ghost_check_ = new QCheckBox(QStringLiteral("Ghost"), this);
    ghost_check_->setChecked(true);
    alg_overlay_check_ = new QCheckBox(QStringLiteral("Alg"), this);
    alg_overlay_check_->setChecked(true);
    bar->addWidget(scale_hl_check_);
    bar->addWidget(ghost_check_);
    bar->addWidget(alg_overlay_check_);

    auto* q_btn = new QPushButton(QStringLiteral("Q"), this);
    q_btn->setToolTip(QStringLiteral("Quantize to Snap Grid"));
    q_btn->setMaximumWidth(28);
    auto* up_btn = new QPushButton(QStringLiteral("+Oct"), this);
    up_btn->setMaximumWidth(40);
    auto* dn_btn = new QPushButton(QStringLiteral("-Oct"), this);
    dn_btn->setMaximumWidth(40);
    auto* del_btn = new QPushButton(QStringLiteral("Del"), this);
    del_btn->setMaximumWidth(36);
    bar->addWidget(q_btn);
    bar->addWidget(up_btn);
    bar->addWidget(dn_btn);
    bar->addWidget(del_btn);
    bar->addStretch(1);
    root->addLayout(bar);

    // Split note canvas + velocity lane
    auto* splitter = new QSplitter(Qt::Vertical, this);
    note_scroll_ = new QScrollArea(splitter);
    note_canvas_ = new PianoRollCanvas(this, note_scroll_);
    note_scroll_->setWidget(note_canvas_);
    note_scroll_->setWidgetResizable(false);

    vel_scroll_ = new QScrollArea(splitter);
    vel_canvas_ = new VelocityLaneCanvas(this, vel_scroll_);
    vel_scroll_->setWidget(vel_canvas_);
    vel_scroll_->setWidgetResizable(false);
    vel_scroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    vel_scroll_->setMaximumHeight(96);

    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 0);
    splitter->setSizes({380, 80});
    root->addWidget(splitter, 1);

    // Sync horizontal scrollbars
    connect(note_scroll_->horizontalScrollBar(), &QScrollBar::valueChanged,
            vel_scroll_->horizontalScrollBar(), &QScrollBar::setValue);
    connect(vel_scroll_->horizontalScrollBar(), &QScrollBar::valueChanged,
            note_scroll_->horizontalScrollBar(), &QScrollBar::setValue);

    // Wire toolbar controls
    connect(snap_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { note_canvas_->update(); });
    connect(zoom_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { updateCanvasGeometry(); });
    connect(scale_hl_check_, &QCheckBox::toggled, this, [this] { note_canvas_->update(); });
    connect(ghost_check_, &QCheckBox::toggled, this, [this] { note_canvas_->update(); });
    connect(alg_overlay_check_, &QCheckBox::toggled, this, [this] { note_canvas_->update(); });
    connect(q_btn, &QPushButton::clicked, this, &PianoRollWidget::quantizeBlock);
    connect(up_btn, &QPushButton::clicked, this, [this] { transposeBlock(12); });
    connect(dn_btn, &QPushButton::clicked, this, [this] { transposeBlock(-12); });
    connect(del_btn, &QPushButton::clicked, this, &PianoRollWidget::deleteSelectedNote);

    updateCanvasGeometry();
    scrollToPitch(60);
}

MidiBlock* PianoRollWidget::currentBlock() noexcept {
    return block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
}

const MidiBlock* PianoRollWidget::currentBlock() const noexcept {
    return block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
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

double PianoRollWidget::pixelsPerTick() const noexcept {
    return zoom_combo_->currentData().toDouble();
}

void PianoRollWidget::setContext(const QString& block_id, int step_idx, int channel) {
    block_id_ = block_id;
    step_idx_ = step_idx;
    channel_ = channel;
    selected_note_id_ = 0;
    refreshFromBlock();

    if (const auto* blk = currentBlock()) {
        if (!blk->notes().empty()) {
            scrollToPitch(blk->notes().front().pitch);
        } else {
            scrollToPitch(blk->default_channel == 9 ? 40 : 60);
        }
    }
}

void PianoRollWidget::refreshFromBlock() {
    if (const auto* blk = currentBlock()) {
        title_label_->setText(
            QStringLiteral("Piano Roll: %1 — %2 (%3 notes%4)")
                .arg(QString::fromStdString(blk->id))
                .arg(QString::fromStdString(blk->name))
                .arg(blk->notes().size())
                .arg(blk->processors().empty() ? QString() : QStringLiteral(" +Alg")));
    } else {
        title_label_->setText(QStringLiteral("Piano Roll: (none)"));
    }
    updateCanvasGeometry();
}

void PianoRollWidget::setPlayheadTick(Tick block_local_tick) {
    if (playhead_tick_ != block_local_tick) {
        playhead_tick_ = block_local_tick;
        note_canvas_->update();
    }
}

void PianoRollWidget::updateCanvasGeometry() {
    const QSize nsz = note_canvas_->sizeHint();
    note_canvas_->setMinimumSize(nsz);
    note_canvas_->resize(nsz);
    note_canvas_->update();

    const QSize vsz = vel_canvas_->sizeHint();
    vel_canvas_->setMinimumSize(vsz);
    vel_canvas_->resize(vsz);
    vel_canvas_->update();
}

void PianoRollWidget::scrollToPitch(uint8_t pitch) {
    const int target_y = kRulerHeight + (127 - static_cast<int>(pitch)) * kRowHeight;
    const int half = note_scroll_->viewport()->height() / 2;
    note_scroll_->verticalScrollBar()->setValue(std::max(0, target_y - half));
}

void PianoRollWidget::commitEdit(MidiBlock before, const MidiBlock& after, const QString& description) {
    pushBlockEdit(undo_stack_, song_, block_id_, std::move(before), after, description, on_block_edited_);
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

void PianoRollWidget::deleteSelectedNote() {
    if (selected_note_id_ != 0) {
        deleteNoteProgrammatic(selected_note_id_);
    }
}

void PianoRollWidget::quantizeBlock() {
    auto* blk = currentBlock();
    if (!blk) return;
    const Tick g = snapGridTicks();
    if (g <= 1) return;
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    after.quantize(g, 1.0);
    commitEdit(std::move(before), after, QStringLiteral("Quantize Notes"));
}

void PianoRollWidget::transposeBlock(int semitones) {
    auto* blk = currentBlock();
    if (!blk || semitones == 0) return;
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    after.transpose(semitones);
    commitEdit(std::move(before), after,
               semitones > 0 ? QStringLiteral("Transpose Up") : QStringLiteral("Transpose Down"));
}

}  // namespace midiseq::gui
