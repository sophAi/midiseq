#include "TrackerEditorWidget.hpp"

#include "UndoCommands.hpp"

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdio>

namespace midiseq::gui {

namespace {

constexpr int kRowNumWidth = 44;
constexpr int kColWidth = 112;
constexpr int kHeaderHeight = 24;
constexpr int kRowHeight = 20;

}  // namespace

class TrackerGridCanvas : public QWidget {
public:
    explicit TrackerGridCanvas(TrackerEditorWidget* owner, QWidget* parent = nullptr)
        : QWidget(parent), owner_(owner) {
        setFocusPolicy(Qt::StrongFocus);
    }

    QSize sizeHint() const override {
        const int cols = std::max(1, owner_->grid_.num_columns);
        const int rows = std::max(1, owner_->grid_.num_rows);
        return {kRowNumWidth + cols * kColWidth + 8, kHeaderHeight + rows * kRowHeight + 8};
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(24, 28, 34));

        QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        mono.setPointSize(10);
        p.setFont(mono);

        const auto& grid = owner_->grid_;
        const int lpb = std::max(1, grid.lpb);
        const int sel_lo = owner_->selectionStartRow();
        const int sel_hi = owner_->selectionEndRow();

        // Header bar
        p.fillRect(0, 0, width(), kHeaderHeight, QColor(34, 40, 48));
        p.setPen(QColor(180, 192, 208));
        p.drawText(6, kHeaderHeight - 7, QStringLiteral("ROW"));
        for (int c = 0; c < grid.num_columns; ++c) {
            const int x = kRowNumWidth + c * kColWidth;
            p.setPen(QColor(70, 78, 92));
            p.drawLine(x, 0, x, kHeaderHeight);
            p.setPen(QColor(180, 205, 232));
            p.drawText(x + 8, kHeaderHeight - 7,
                       QStringLiteral("COL%1  N  V  D").arg(c, 2, 10, QLatin1Char('0')));
        }
        p.setPen(QColor(82, 92, 108));
        p.drawLine(0, kHeaderHeight - 1, width(), kHeaderHeight - 1);

        // Rows
        for (int r = 0; r < grid.num_rows; ++r) {
            const int y = kHeaderHeight + r * kRowHeight;
            const bool is_bar = (r % (lpb * 4) == 0);
            const bool is_beat = (r % lpb == 0);
            const bool is_playhead = (r == owner_->playhead_row_);

            QColor row_bg = QColor(24, 28, 34);
            if (is_bar) {
                row_bg = QColor(38, 46, 58);
            } else if (is_beat) {
                row_bg = QColor(31, 37, 46);
            }
            if (is_playhead) {
                row_bg = QColor(42, 74, 52);
            }
            p.fillRect(0, y, width(), kRowHeight, row_bg);

            // Row index gutter
            p.setPen(is_beat ? QColor(210, 220, 235) : QColor(110, 120, 134));
            p.drawText(6, y + kRowHeight - 5, QStringLiteral("%1").arg(r, 3, 10, QLatin1Char('0')));

            const auto& row = grid.rows[static_cast<size_t>(r)];
            for (int c = 0; c < grid.num_columns; ++c) {
                const int x = kRowNumWidth + c * kColWidth;
                if (c == owner_->cursor_col_ && r >= sel_lo && r <= sel_hi && sel_lo != sel_hi) {
                    p.fillRect(x + 1, y + 1, kColWidth - 2, kRowHeight - 2, QColor(42, 68, 104));
                }

                p.setPen(QColor(52, 58, 70));
                p.drawLine(x, y, x, y + kRowHeight);

                const auto& cell = row.columns[static_cast<size_t>(c)];
                if (cell.kind == TrackerCellKind::Empty) {
                    p.setPen(QColor(92, 100, 114));
                    p.drawText(x + 8, y + kRowHeight - 5, QStringLiteral("---  ..  .."));
                } else if (cell.kind == TrackerCellKind::NoteOff) {
                    p.setPen(QColor(239, 132, 110));
                    char buf[32];
                    std::snprintf(buf, sizeof(buf), "OFF  -- d%02X",
                                  static_cast<unsigned int>(cell.delay_ticks & 0xFF));
                    p.drawText(x + 8, y + kRowHeight - 5, QString::fromLatin1(buf));
                } else {
                    const std::string nn = TrackerProjection::formatNoteName(cell.pitch);
                    char buf[40];
                    std::snprintf(buf, sizeof(buf), "%-3s  %02X d%02X",
                                  nn.c_str(),
                                  static_cast<unsigned int>(cell.velocity),
                                  static_cast<unsigned int>(cell.delay_ticks & 0xFF));
                    p.setPen(QColor(134, 224, 255));
                    p.drawText(x + 8, y + kRowHeight - 5, QString::fromLatin1(buf));
                }

                // Active cursor highlight box
                if (r == owner_->cursor_row_ && c == owner_->cursor_col_) {
                    p.setPen(QPen(QColor(79, 195, 247), 2));
                    p.drawRect(x + 1, y + 1, kColWidth - 2, kRowHeight - 2);
                }
            }
        }
    }

    void mousePressEvent(QMouseEvent* ev) override {
        setFocus();
        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());
        if (my < kHeaderHeight || mx < kRowNumWidth) {
            return;
        }
        const int row = (my - kHeaderHeight) / kRowHeight;
        const int col = (mx - kRowNumWidth) / kColWidth;
        const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
        owner_->setCursor(row, col, shift);
    }

    void keyPressEvent(QKeyEvent* ev) override {
        if (owner_->handleKeyInput(ev->key(), ev->modifiers())) {
            ev->accept();
            return;
        }
        QWidget::keyPressEvent(ev);
    }

private:
    TrackerEditorWidget* owner_ = nullptr;
};

// ===========================================================================
// TrackerEditorWidget
// ===========================================================================
TrackerEditorWidget::TrackerEditorWidget(Song& song,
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

    // Top control strip
    auto* bar = new QHBoxLayout();
    title_label_ = new QLabel(QStringLiteral("Tracker: (none)"), this);
    title_label_->setStyleSheet(QStringLiteral("font-weight: bold; padding-right: 6px;"));
    bar->addWidget(title_label_);

    bar->addWidget(new QLabel(QStringLiteral("Oct:"), this));
    oct_spin_ = new QSpinBox(this);
    oct_spin_->setRange(1, 7);
    oct_spin_->setValue(base_octave_);
    bar->addWidget(oct_spin_);

    bar->addWidget(new QLabel(QStringLiteral("Step:"), this));
    step_spin_ = new QSpinBox(this);
    step_spin_->setRange(0, 16);
    step_spin_->setValue(edit_step_);
    bar->addWidget(step_spin_);

    bar->addWidget(new QLabel(QStringLiteral("Vel:"), this));
    vel_spin_ = new QSpinBox(this);
    vel_spin_->setRange(1, 127);
    vel_spin_->setValue(default_velocity_);
    bar->addWidget(vel_spin_);

    auto* add_col_btn = new QPushButton(QStringLiteral("+Col"), this);
    add_col_btn->setMaximumWidth(44);
    auto* off_btn = new QPushButton(QStringLiteral("OFF"), this);
    off_btn->setMaximumWidth(38);
    auto* interp_btn = new QPushButton(QStringLiteral("Interp Vel"), this);
    auto* up_btn = new QPushButton(QStringLiteral("+1"), this);
    up_btn->setMaximumWidth(30);
    auto* dn_btn = new QPushButton(QStringLiteral("-1"), this);
    dn_btn->setMaximumWidth(30);
    auto* oct_up_btn = new QPushButton(QStringLiteral("+12"), this);
    oct_up_btn->setMaximumWidth(36);
    auto* oct_dn_btn = new QPushButton(QStringLiteral("-12"), this);
    oct_dn_btn->setMaximumWidth(36);

    bar->addWidget(add_col_btn);
    bar->addWidget(off_btn);
    bar->addWidget(interp_btn);
    bar->addWidget(up_btn);
    bar->addWidget(dn_btn);
    bar->addWidget(oct_up_btn);
    bar->addWidget(oct_dn_btn);
    bar->addStretch(1);
    root->addLayout(bar);

    auto* hint = new QLabel(
        QStringLiteral("Keys: Z-M / Q-I (2 oct) | ` or = : OFF | Del: Clear | Shift+Arrows: Select | Ctrl+Up/Dn: Delay | Alt+Up/Dn: Semi | F1-F7: Oct"),
        this);
    hint->setStyleSheet(QStringLiteral("color: #666; font-size: 10px; padding: 0 4px;"));
    root->addWidget(hint);

    scroll_area_ = new QScrollArea(this);
    canvas_ = new TrackerGridCanvas(this, scroll_area_);
    scroll_area_->setWidget(canvas_);
    scroll_area_->setWidgetResizable(false);
    root->addWidget(scroll_area_, 1);

    connect(oct_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { base_octave_ = v; });
    connect(step_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { edit_step_ = v; });
    connect(vel_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { default_velocity_ = static_cast<uint8_t>(v); });
    connect(add_col_btn, &QPushButton::clicked, this, [this] {
        min_columns_ = std::min(16, std::max(min_columns_, grid_.num_columns) + 1);
        refreshFromBlock();
    });
    connect(off_btn, &QPushButton::clicked, this, &TrackerEditorWidget::insertNoteOffAtCursor);
    connect(up_btn, &QPushButton::clicked, this, [this] { transposeSelection(1); });
    connect(dn_btn, &QPushButton::clicked, this, [this] { transposeSelection(-1); });
    connect(oct_up_btn, &QPushButton::clicked, this, [this] { transposeSelection(12); });
    connect(oct_dn_btn, &QPushButton::clicked, this, [this] { transposeSelection(-12); });
    connect(interp_btn, &QPushButton::clicked, this, [this] {
        bool ok1 = false;
        bool ok2 = false;
        const int v1 = QInputDialog::getInt(this, QStringLiteral("Interpolate Velocity"),
                                            QStringLiteral("Start Velocity (1-127):"), 48, 1, 127, 1, &ok1);
        if (!ok1) return;
        const int v2 = QInputDialog::getInt(this, QStringLiteral("Interpolate Velocity"),
                                            QStringLiteral("End Velocity (1-127):"), 120, 1, 127, 1, &ok2);
        if (!ok2) return;
        interpolateSelectionVelocity(static_cast<uint8_t>(v1), static_cast<uint8_t>(v2));
    });

    refreshFromBlock();
}

MidiBlock* TrackerEditorWidget::currentBlock() noexcept {
    return block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
}

const MidiBlock* TrackerEditorWidget::currentBlock() const noexcept {
    return block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
}

void TrackerEditorWidget::setBlock(const QString& block_id) {
    block_id_ = block_id;
    cursor_row_ = 0;
    cursor_col_ = 0;
    sel_anchor_row_ = 0;
    playhead_row_ = -1;
    refreshFromBlock();
}

void TrackerEditorWidget::refreshFromBlock() {
    if (const auto* blk = currentBlock()) {
        grid_ = TrackerProjection::fromBlock(*blk, min_columns_);
        title_label_->setText(
            QStringLiteral("Tracker: %1 — %2 (LPB %3, %4 rows)")
                .arg(QString::fromStdString(blk->id))
                .arg(QString::fromStdString(blk->name))
                .arg(grid_.lpb)
                .arg(grid_.num_rows));
        cursor_row_ = std::clamp(cursor_row_, 0, std::max(0, grid_.num_rows - 1));
        cursor_col_ = std::clamp(cursor_col_, 0, std::max(0, grid_.num_columns - 1));
        sel_anchor_row_ = std::clamp(sel_anchor_row_, 0, std::max(0, grid_.num_rows - 1));
    } else {
        grid_ = TrackerGrid{};
        title_label_->setText(QStringLiteral("Tracker: (none)"));
    }
    updateCanvasGeometry();
}

void TrackerEditorWidget::setPlayheadTick(Tick block_local_tick) {
    int new_row = -1;
    if (block_local_tick >= 0 && grid_.ticks_per_row > 0 && grid_.num_rows > 0) {
        new_row = static_cast<int>(block_local_tick / grid_.ticks_per_row) % grid_.num_rows;
    }
    if (new_row != playhead_row_) {
        playhead_row_ = new_row;
        canvas_->update();
    }
}

void TrackerEditorWidget::updateCanvasGeometry() {
    const QSize sz = canvas_->sizeHint();
    canvas_->setMinimumSize(sz);
    canvas_->resize(sz);
    canvas_->update();
}

void TrackerEditorWidget::setCursor(int row, int col, bool extend_selection) {
    if (grid_.num_rows <= 0 || grid_.num_columns <= 0) {
        return;
    }
    cursor_row_ = std::clamp(row, 0, grid_.num_rows - 1);
    cursor_col_ = std::clamp(col, 0, grid_.num_columns - 1);
    if (!extend_selection) {
        sel_anchor_row_ = cursor_row_;
    }
    ensureCursorVisible();
    canvas_->update();
}

void TrackerEditorWidget::ensureCursorVisible() {
    const int x = kRowNumWidth + cursor_col_ * kColWidth;
    const int y = kHeaderHeight + cursor_row_ * kRowHeight;
    scroll_area_->ensureVisible(x + kColWidth / 2, y + kRowHeight / 2, kColWidth / 2, kRowHeight * 2);
}

void TrackerEditorWidget::setBaseOctave(int oct) {
    base_octave_ = std::clamp(oct, 1, 7);
    oct_spin_->setValue(base_octave_);
}

void TrackerEditorWidget::setEditStep(int step) {
    edit_step_ = std::clamp(step, 0, 16);
    step_spin_->setValue(edit_step_);
}

int TrackerEditorWidget::selectionStartRow() const noexcept {
    return std::min(sel_anchor_row_, cursor_row_);
}

int TrackerEditorWidget::selectionEndRow() const noexcept {
    return std::max(sel_anchor_row_, cursor_row_);
}

void TrackerEditorWidget::commitEdit(MidiBlock before, const MidiBlock& after, const QString& description) {
    pushBlockEdit(undo_stack_, song_, block_id_, std::move(before), after, description, on_block_edited_);
}

int TrackerEditorWidget::qwertyKeyToSemitoneOffset(int qt_key) noexcept {
    switch (qt_key) {
        // Lower octave (base_octave)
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

        // Upper octave (base_octave + 1)
        case Qt::Key_Q: return 12;  // C+1
        case Qt::Key_2: return 13;  // C#+1
        case Qt::Key_W: return 14;  // D+1
        case Qt::Key_3: return 15;  // D#+1
        case Qt::Key_E: return 16;  // E+1
        case Qt::Key_R: return 17;  // F+1
        case Qt::Key_5: return 18;  // F#+1
        case Qt::Key_T: return 19;  // G+1
        case Qt::Key_6: return 20;  // G#+1
        case Qt::Key_Y: return 21;  // A+1
        case Qt::Key_7: return 22;  // A#+1
        case Qt::Key_U: return 23;  // B+1
        case Qt::Key_I: return 24;  // C+2
        default: return -1;
    }
}

bool TrackerEditorWidget::handleKeyInput(int qt_key, Qt::KeyboardModifiers mods) {
    auto* blk = currentBlock();
    if (!blk || grid_.num_rows <= 0 || grid_.num_columns <= 0) {
        return false;
    }

    const bool ctrl = (mods & Qt::ControlModifier) != 0;
    const bool alt = (mods & Qt::AltModifier) != 0;
    const bool shift = (mods & Qt::ShiftModifier) != 0;

    // Octave switching (F1-F7 or [ / ])
    if (qt_key >= Qt::Key_F1 && qt_key <= Qt::Key_F7) {
        setBaseOctave(1 + (qt_key - Qt::Key_F1));
        return true;
    }
    if (qt_key == Qt::Key_BracketLeft) {
        setBaseOctave(base_octave_ - 1);
        return true;
    }
    if (qt_key == Qt::Key_BracketRight) {
        setBaseOctave(base_octave_ + 1);
        return true;
    }

    // Delay nudge: Ctrl+Up / Ctrl+Down
    if (ctrl && qt_key == Qt::Key_Up) {
        nudgeCursorDelay(-10);
        return true;
    }
    if (ctrl && qt_key == Qt::Key_Down) {
        nudgeCursorDelay(10);
        return true;
    }

    // Semitone transpose: Alt+Up / Alt+Down
    if (alt && qt_key == Qt::Key_Up) {
        transposeSelection(1);
        return true;
    }
    if (alt && qt_key == Qt::Key_Down) {
        transposeSelection(-1);
        return true;
    }

    // Navigation
    switch (qt_key) {
        case Qt::Key_Up:
            setCursor(cursor_row_ - 1, cursor_col_, shift);
            return true;
        case Qt::Key_Down:
            setCursor(cursor_row_ + 1, cursor_col_, shift);
            return true;
        case Qt::Key_Left:
        case Qt::Key_Backtab:
            setCursor(cursor_row_, cursor_col_ - 1, false);
            return true;
        case Qt::Key_Right:
        case Qt::Key_Tab:
            setCursor(cursor_row_, cursor_col_ + 1, false);
            return true;
        case Qt::Key_PageUp:
            setCursor(cursor_row_ - std::max(1, grid_.lpb * 2), cursor_col_, shift);
            return true;
        case Qt::Key_PageDown:
            setCursor(cursor_row_ + std::max(1, grid_.lpb * 2), cursor_col_, shift);
            return true;
        case Qt::Key_Home:
            setCursor(0, cursor_col_, shift);
            return true;
        case Qt::Key_End:
            setCursor(grid_.num_rows - 1, cursor_col_, shift);
            return true;
        case Qt::Key_Delete:
        case Qt::Key_Backspace:
            clearCursorCell();
            return true;
        case Qt::Key_QuoteLeft:
        case Qt::Key_Equal:
            insertNoteOffAtCursor();
            return true;
        default:
            break;
    }

    // Ignore note shortcuts when Ctrl/Alt are held (preserve Ctrl+Z Undo, etc.)
    if (ctrl || alt) {
        return false;
    }

    const int semi = qwertyKeyToSemitoneOffset(qt_key);
    if (semi >= 0) {
        const int pitch_i = std::clamp((base_octave_ + 1) * 12 + semi, 0, 127);
        const uint8_t pitch = static_cast<uint8_t>(pitch_i);

        MidiBlock before = *blk;
        MidiBlock after = *blk;
        TrackerProjection::putNoteAtCell(after, cursor_row_, cursor_col_, pitch, default_velocity_,
                                         0, after.ticksPerRow());
        commitEdit(std::move(before), after, QStringLiteral("Tracker Note Entry"));
        emit previewNoteRequested(after.default_channel, pitch, default_velocity_);

        if (edit_step_ > 0 && grid_.num_rows > 0) {
            setCursor((cursor_row_ + edit_step_) % grid_.num_rows, cursor_col_, false);
        }
        return true;
    }

    return false;
}

void TrackerEditorWidget::insertNoteOffAtCursor() {
    auto* blk = currentBlock();
    if (!blk) return;
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    if (TrackerProjection::putNoteOffAtCell(after, cursor_row_, cursor_col_, 0)) {
        commitEdit(std::move(before), after, QStringLiteral("Tracker Note Off"));
        if (edit_step_ > 0 && grid_.num_rows > 0) {
            setCursor((cursor_row_ + edit_step_) % grid_.num_rows, cursor_col_, false);
        }
    }
}

void TrackerEditorWidget::clearCursorCell() {
    auto* blk = currentBlock();
    if (!blk) return;
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    if (TrackerProjection::clearCell(after, cursor_row_, cursor_col_)) {
        commitEdit(std::move(before), after, QStringLiteral("Tracker Clear Cell"));
    }
}

void TrackerEditorWidget::nudgeCursorDelay(int delta_ticks) {
    auto* blk = currentBlock();
    if (!blk || cursor_row_ < 0 || cursor_row_ >= grid_.num_rows ||
        cursor_col_ < 0 || cursor_col_ >= grid_.num_columns) {
        return;
    }
    const auto& cell = grid_.rows[static_cast<size_t>(cursor_row_)].columns[static_cast<size_t>(cursor_col_)];
    if (cell.kind != TrackerCellKind::NoteOn || cell.note_id == 0) {
        return;
    }
    const Tick tpr = std::max<Tick>(1, grid_.ticks_per_row);
    const Tick new_delay = std::clamp<Tick>(static_cast<Tick>(cell.delay_ticks) + delta_ticks, 0, tpr - 1);
    const Tick row_base = static_cast<Tick>(cursor_row_) * tpr;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    if (auto* n = after.findNote(cell.note_id)) {
        n->start_tick = row_base + new_delay;
        commitEdit(std::move(before), after, QStringLiteral("Tracker Nudge Delay"));
    }
}

void TrackerEditorWidget::transposeSelection(int semitones) {
    auto* blk = currentBlock();
    if (!blk || semitones == 0 || cursor_col_ >= grid_.num_columns) {
        return;
    }
    const int lo = selectionStartRow();
    const int hi = selectionEndRow();
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    bool changed = false;
    for (int r = lo; r <= hi; ++r) {
        const auto& cell = grid_.rows[static_cast<size_t>(r)].columns[static_cast<size_t>(cursor_col_)];
        if (cell.kind == TrackerCellKind::NoteOn && cell.note_id != 0) {
            if (auto* n = after.findNote(cell.note_id)) {
                n->pitch = static_cast<uint8_t>(std::clamp(static_cast<int>(n->pitch) + semitones, 0, 127));
                changed = true;
            }
        }
    }
    if (changed) {
        commitEdit(std::move(before), after, QStringLiteral("Tracker Transpose"));
    }
}

void TrackerEditorWidget::interpolateSelectionVelocity(uint8_t start_vel, uint8_t end_vel) {
    auto* blk = currentBlock();
    if (!blk) return;
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    TrackerProjection::interpolateVelocity(after, selectionStartRow(), selectionEndRow(),
                                           cursor_col_, start_vel, end_vel);
    commitEdit(std::move(before), after, QStringLiteral("Tracker Interpolate Velocity"));
}

}  // namespace midiseq::gui
