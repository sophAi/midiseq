#include "TrackerEditorWidget.hpp"

#include "ScrollableToolbar.hpp"
#include "UiThemeManager.hpp"
#include "UndoCommands.hpp"

#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cstdio>
#include <limits>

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
        return {owner_->row_num_width_ + cols * owner_->col_width_ + 8,
                owner_->header_height_ + rows * owner_->row_height_ + 8};
    }

protected:
    void paintEvent(QPaintEvent* ev) override {
        QPainter p(this);
        p.fillRect(ev ? ev->rect() : rect(), QColor(24, 28, 34));
        const QRect dirty = ev ? ev->rect() : rect();

        p.setFont(owner_->mono_font_);

        const int row_num_w = owner_->row_num_width_;
        const int col_w = owner_->col_width_;
        const int hdr_h = owner_->header_height_;
        const int row_h = owner_->row_height_;

        const auto& grid = owner_->grid_;
        const int lpb = std::max(1, grid.lpb);
        const int safe_rows = std::min(grid.num_rows, static_cast<int>(grid.rows.size()));
        const int safe_cols = std::max(0, grid.num_columns);
        const int sel_lo_r = owner_->selectionStartRow();
        const int sel_hi_r = owner_->selectionEndRow();
        const int sel_lo_c = owner_->selectionStartCol();
        const int sel_hi_c = owner_->selectionEndCol();
        const bool has_sel = owner_->hasRangeSelection();

        // Header bar (clipped inside each column rect so labels never overwrite neighbors)
        p.fillRect(0, 0, width(), hdr_h, QColor(34, 40, 48));
        p.setPen(QColor(180, 192, 208));
        p.drawText(QRect(4, 0, std::max(1, row_num_w - 6), hdr_h),
                   Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("ROW"));
        for (int c = 0; c < safe_cols; ++c) {
            const int x = row_num_w + c * col_w;
            p.setPen(QColor(70, 78, 92));
            p.drawLine(x, 0, x, hdr_h);
            p.setPen(QColor(180, 205, 232));
            p.drawText(QRect(x + 6, 0, std::max(1, col_w - 10), hdr_h),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       QStringLiteral("COL%1 N V D").arg(c, 2, 10, QLatin1Char('0')));
        }
        p.setPen(QColor(82, 92, 108));
        p.drawLine(0, hdr_h - 1, width(), hdr_h - 1);

        if (safe_rows <= 0 || safe_cols <= 0) {
            p.setPen(QColor(140, 150, 166));
            p.drawText(QRect(0, hdr_h, width(), std::max(row_h * 2, height() - hdr_h)),
                       Qt::AlignCenter,
                       QStringLiteral("(No clip on selected channel/lane)"));
            return;
        }

        // Rows (clipped to dirty rect)
        for (int r = 0; r < safe_rows; ++r) {
            const int y = hdr_h + r * row_h;
            if (y + row_h < dirty.top() || y > dirty.bottom()) continue;
            const bool is_bar = (r % (lpb * 4) == 0);
            const bool is_beat = (r % lpb == 0);
            const bool is_playhead = (r == owner_->playhead_row_);

            QColor row_bg = QColor(24, 28, 34);
            if (is_bar) {
                row_bg = QColor(38, 46, 58);
            } else if (is_beat) {
                row_bg = QColor(31, 37, 46);
            }
            p.fillRect(0, y, width(), row_h, row_bg);

            if (is_playhead && safe_cols > 0) {
                p.fillRect(row_num_w, y, safe_cols * col_w, row_h,
                           QColor(156, 166, 180, 40));
            }

            // Row index gutter
            p.setPen(is_playhead ? QColor(235, 240, 248)
                                 : (is_beat ? QColor(210, 220, 235) : QColor(110, 120, 134)));
            p.drawText(6, y + row_h - 5, QStringLiteral("%1").arg(r, 3, 10, QLatin1Char('0')));

            const auto& row = grid.rows[static_cast<size_t>(r)];
            const int row_cols = std::min(safe_cols, static_cast<int>(row.columns.size()));
            for (int c = 0; c < row_cols; ++c) {
                const int x = row_num_w + c * col_w;
                const auto& cell = row.columns[static_cast<size_t>(c)];
                const bool in_sel = has_sel && r >= sel_lo_r && r <= sel_hi_r &&
                                    c >= sel_lo_c && c <= sel_hi_c;
                const bool is_locked = owner_->lock_mode_ &&
                                       cell.kind == TrackerCellKind::NoteOn &&
                                       owner_->isNoteLocked(cell.note_id);
                if (is_locked) {
                    p.fillRect(x + 1, y + 1, col_w - 2, row_h - 2, QColor(255, 248, 225));
                } else if (in_sel) {
                    p.fillRect(x + 1, y + 1, col_w - 2, row_h - 2, QColor(42, 68, 104));
                }

                p.setPen(QColor(52, 58, 70));
                p.drawLine(x, y, x, y + row_h);

                QFont prev_font = p.font();
                if (is_locked) {
                    QFont bf = prev_font;
                    bf.setBold(true);
                    p.setFont(bf);
                }
                if (cell.kind == TrackerCellKind::Empty) {
                    p.setPen(QColor(92, 100, 114));
                    p.drawText(x + 8, y + row_h - 5, QStringLiteral("---  ..  .."));
                } else if (cell.kind == TrackerCellKind::NoteOff) {
                    p.setPen(QColor(239, 132, 110));
                    char buf[32];
                    std::snprintf(buf, sizeof(buf), "OFF  -- d%02X",
                                  static_cast<unsigned int>(cell.delay_ticks & 0xFF));
                    p.drawText(x + 8, y + row_h - 5, QString::fromLatin1(buf));
                } else {
                    const std::string nn = TrackerProjection::formatNoteName(cell.pitch);
                    char buf[40];
                    std::snprintf(buf, sizeof(buf), "%-3s  %02X d%02X",
                                  nn.c_str(),
                                  static_cast<unsigned int>(cell.velocity),
                                  static_cast<unsigned int>(cell.delay_ticks & 0xFF));
                    p.setPen(is_locked ? QColor(22, 26, 34) : QColor(134, 224, 255));
                    p.drawText(x + 8, y + row_h - 5, QString::fromLatin1(buf));
                }
                if (is_locked) {
                    p.setFont(prev_font);
                    p.setPen(QPen(QColor(255, 193, 7), 2));
                    p.setBrush(Qt::NoBrush);
                    p.drawRect(x + 1, y + 1, col_w - 2, row_h - 2);
                }
            }

            // Gray playback / record position box (full row across tracker columns)
            if (is_playhead && safe_cols > 0) {
                p.setPen(QPen(QColor(180, 188, 200), 2));
                p.setBrush(Qt::NoBrush);
                p.drawRect(row_num_w + 1, y + 1, safe_cols * col_w - 2, row_h - 2);
            }

            // Accent editing cursor box (inset slightly when overlapping the gray position box)
            const QColor accent = UiThemeManager::instance().focusAccentColor();
            if (r == owner_->cursor_row_ &&
                owner_->cursor_col_ >= 0 && owner_->cursor_col_ < row_cols) {
                const int cx = row_num_w + owner_->cursor_col_ * col_w;
                p.setPen(QPen(accent, 2));
                p.setBrush(Qt::NoBrush);
                if (is_playhead) {
                    p.drawRect(cx + 2, y + 2, col_w - 4, row_h - 4);
                } else {
                    p.drawRect(cx + 1, y + 1, col_w - 2, row_h - 2);
                }
            }
        }

        // Dashed 2D range selection / locked transform bounding rectangle
        if (has_sel && safe_rows > 0 && safe_cols > 0) {
            const int x1 = row_num_w + std::clamp(sel_lo_c, 0, safe_cols - 1) * col_w;
            const int x2 = row_num_w + (std::clamp(sel_hi_c, 0, safe_cols - 1) + 1) * col_w;
            const int y1 = hdr_h + std::clamp(sel_lo_r, 0, safe_rows - 1) * row_h;
            const int y2 = hdr_h + (std::clamp(sel_hi_r, 0, safe_rows - 1) + 1) * row_h;
            p.setBrush(Qt::NoBrush);
            p.setPen(owner_->lock_mode_
                         ? QPen(QColor(255, 213, 79, 230), 2, Qt::DashLine)
                         : QPen(UiThemeManager::instance().focusAccentColor(), 2, Qt::DashLine));
            p.drawRect(x1 + 1, y1 + 1, std::max(4, x2 - x1 - 2), std::max(4, y2 - y1 - 2));
        }
    }

    void mousePressEvent(QMouseEvent* ev) override {
        setFocus();
        if (ev->button() != Qt::LeftButton) {
            return;
        }
        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());
        if (my < owner_->header_height_ || mx < owner_->row_num_width_) {
            return;
        }
        if (owner_->lock_mode_) {
            owner_->commitLockedTransform();
        }
        const int max_r = std::max(0, owner_->grid_.num_rows - 1);
        const int max_c = std::max(0, owner_->grid_.num_columns - 1);
        const int row = std::clamp((my - owner_->header_height_) / owner_->row_height_, 0, max_r);
        const int col = std::clamp((mx - owner_->row_num_width_) / owner_->col_width_, 0, max_c);
        const bool shift = (ev->modifiers() & Qt::ShiftModifier) != 0;
        if (shift) {
            owner_->setCursor(row, col, true);
            dragging_sel_ = true;
        } else {
            owner_->setCursor(row, col, false);
            dragging_sel_ = true;
            drag_start_row_ = row;
            drag_start_col_ = col;
        }
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        if (!dragging_sel_ || !(ev->buttons() & Qt::LeftButton)) {
            return;
        }
        const int max_r = std::max(0, owner_->grid_.num_rows - 1);
        const int max_c = std::max(0, owner_->grid_.num_columns - 1);
        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());
        const int row = std::clamp((my - owner_->header_height_) / owner_->row_height_, 0, max_r);
        const int col = std::clamp((mx - owner_->row_num_width_) / owner_->col_width_, 0, max_c);
        if (row != drag_start_row_ || col != drag_start_col_ || owner_->hasRangeSelection()) {
            owner_->setCursor(row, col, true);
        }
    }

    void mouseReleaseEvent(QMouseEvent*) override {
        dragging_sel_ = false;
    }

    void focusInEvent(QFocusEvent* ev) override {
        update();
        QWidget::focusInEvent(ev);
    }

    void focusOutEvent(QFocusEvent* ev) override {
        if (owner_->lock_mode_) {
            owner_->commitLockedTransform();
        }
        update();
        QWidget::focusOutEvent(ev);
    }

    bool event(QEvent* ev) override {
        if (ev->type() == QEvent::ShortcutOverride) {
            auto* ke = static_cast<QKeyEvent*>(ev);
            const auto mods = ke->modifiers();
            const bool ctrl = (mods & Qt::ControlModifier) != 0;
            const bool alt = (mods & Qt::AltModifier) != 0;
            const bool keypad = (mods & Qt::KeypadModifier) != 0;
            const int k = ke->key();
            if (!ctrl && !alt) {
                const bool claim_qwerty = !keypad && (TrackerEditorWidget::qwertyKeyToSemitoneOffset(k) >= 0);
                const bool claim_edit =
                    (k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_Escape ||
                     k == Qt::Key_Delete || k == Qt::Key_Backspace ||
                     k == Qt::Key_Up || k == Qt::Key_Down || k == Qt::Key_Left || k == Qt::Key_Right ||
                     k == Qt::Key_PageUp || k == Qt::Key_PageDown ||
                     k == Qt::Key_Home || k == Qt::Key_End ||
                     k == Qt::Key_Plus || k == Qt::Key_Minus ||
                     k == Qt::Key_BracketLeft || k == Qt::Key_BracketRight ||
                     k == Qt::Key_QuoteLeft || k == Qt::Key_Equal ||
                     (k >= Qt::Key_F1 && k <= Qt::Key_F7));
                const bool claim_keypad =
                    keypad && (k == Qt::Key_0 || k == Qt::Key_Period ||
                               k == Qt::Key_1 || k == Qt::Key_2 || k == Qt::Key_3 ||
                               k == Qt::Key_4 || k == Qt::Key_6 || k == Qt::Key_7 ||
                               k == Qt::Key_8 || k == Qt::Key_9 ||
                               k == Qt::Key_Plus || k == Qt::Key_Minus || k == Qt::Key_Enter);
                if (claim_qwerty || claim_edit || claim_keypad) {
                    ke->accept();
                    return true;
                }
            }
        }
        return QWidget::event(ev);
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
    bool dragging_sel_ = false;
    int drag_start_row_ = 0;
    int drag_start_col_ = 0;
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

    // Top control strip (scrollable horizontally so narrow panes never lock splitter width)
    auto* toolbar_scroll = new ScrollableToolbar(this);
    QWidget* bar_parent = toolbar_scroll->contentWidget();
    auto* bar = toolbar_scroll->contentLayout();
    title_label_ = new QLabel(QStringLiteral("#--"), bar_parent);
    title_label_->setObjectName(QStringLiteral("trackerTitleLabel"));
    title_label_->setStyleSheet(QStringLiteral("font-family: monospace; font-weight: bold; padding-right: 6px;"));
    bar->addWidget(title_label_);

    bar->addWidget(new QLabel(QStringLiteral("Oct:"), bar_parent));
    oct_spin_ = new QSpinBox(bar_parent);
    oct_spin_->setRange(1, 7);
    oct_spin_->setValue(base_octave_);
    oct_spin_->setToolTip(QStringLiteral("Base octave for QWERTY keyboard note entry (F1-F7, [ / ])"));
    bar->addWidget(oct_spin_);

    bar->addWidget(new QLabel(QStringLiteral("Step:"), bar_parent));
    step_spin_ = new QSpinBox(bar_parent);
    step_spin_->setRange(0, 16);
    step_spin_->setValue(edit_step_);
    step_spin_->setToolTip(QStringLiteral("Rows to advance cursor after note entry (Edit Step)"));
    bar->addWidget(step_spin_);

    bar->addWidget(new QLabel(QStringLiteral("Vel:"), bar_parent));
    vel_spin_ = new QSpinBox(bar_parent);
    vel_spin_->setRange(1, 127);
    vel_spin_->setValue(default_velocity_);
    vel_spin_->setToolTip(QStringLiteral("Default MIDI velocity for entered notes (1-127)"));
    bar->addWidget(vel_spin_);

    auto configureCompactButton = [](QPushButton* btn) {
        btn->setStyleSheet(QStringLiteral("padding: 2px 7px;"));
        btn->setMinimumWidth(btn->fontMetrics().horizontalAdvance(btn->text()) + 18);
        btn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    };

    auto* add_col_btn = new QPushButton(QStringLiteral("+Col"), bar_parent);
    configureCompactButton(add_col_btn);
    add_col_btn->setToolTip(QStringLiteral("Add another polyphonic note column to this Tracker view"));
    auto* off_btn = new QPushButton(QStringLiteral("OFF"), bar_parent);
    configureCompactButton(off_btn);
    off_btn->setToolTip(QStringLiteral("Insert Note-Off event at cursor (` or =)"));
    auto* interp_btn = new QPushButton(QStringLiteral("Interp Vel"), bar_parent);
    configureCompactButton(interp_btn);
    interp_btn->setToolTip(QStringLiteral("Linearly interpolate note velocity across selected cells"));
    auto* up_btn = new QPushButton(QStringLiteral("+1"), bar_parent);
    configureCompactButton(up_btn);
    up_btn->setToolTip(QStringLiteral("Transpose selected notes up 1 semitone (Alt+Up)"));
    auto* dn_btn = new QPushButton(QStringLiteral("-1"), bar_parent);
    configureCompactButton(dn_btn);
    dn_btn->setToolTip(QStringLiteral("Transpose selected notes down 1 semitone (Alt+Down)"));
    auto* oct_up_btn = new QPushButton(QStringLiteral("+12"), bar_parent);
    configureCompactButton(oct_up_btn);
    oct_up_btn->setToolTip(QStringLiteral("Transpose selected notes up 1 octave (+12 semitones)"));
    auto* oct_dn_btn = new QPushButton(QStringLiteral("-12"), bar_parent);
    configureCompactButton(oct_dn_btn);
    oct_dn_btn->setToolTip(QStringLiteral("Transpose selected notes down 1 octave (-12 semitones)"));

    bar->addWidget(add_col_btn);
    bar->addWidget(off_btn);
    bar->addWidget(interp_btn);
    bar->addWidget(up_btn);
    bar->addWidget(dn_btn);
    bar->addWidget(oct_up_btn);
    bar->addWidget(oct_dn_btn);
    bar->addStretch(1);

    font_dec_btn_ = new QPushButton(QStringLiteral("A-"), bar_parent);
    font_dec_btn_->setObjectName(QStringLiteral("trackerFontDecBtn"));
    configureCompactButton(font_dec_btn_);
    font_dec_btn_->setToolTip(QStringLiteral("Decrease Tracker font size (Ctrl+- / Ctrl+Wheel Down)"));
    bar->addWidget(font_dec_btn_);

    font_inc_btn_ = new QPushButton(QStringLiteral("A+"), bar_parent);
    font_inc_btn_->setObjectName(QStringLiteral("trackerFontIncBtn"));
    configureCompactButton(font_inc_btn_);
    font_inc_btn_->setToolTip(QStringLiteral("Increase Tracker font size (Ctrl+= / Ctrl+Wheel Up)"));
    bar->addWidget(font_inc_btn_);
    root->addWidget(toolbar_scroll);

    auto* hint = new QLabel(
        QStringLiteral("Keys: Z-M / Q-I (2 oct) | ` or = : OFF | Del: Clear | Shift+Arrows: Select | Ctrl+Up/Dn: Delay | Alt+Up/Dn: Semi | F1-F7: Oct"),
        this);
    hint->setMinimumWidth(0);
    hint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    hint->setStyleSheet(QStringLiteral("color: #666; font-size: 10px; padding: 0 4px;"));
    root->addWidget(hint);

    scroll_area_ = new QScrollArea(this);
    scroll_area_->setFocusPolicy(Qt::NoFocus);
    canvas_ = new TrackerGridCanvas(this, scroll_area_);
    scroll_area_->setWidget(canvas_);
    scroll_area_->setWidgetResizable(false);
    setFocusProxy(canvas_);
    scroll_area_->viewport()->installEventFilter(this);
    canvas_->installEventFilter(this);
    root->addWidget(scroll_area_, 1);

    connect(font_dec_btn_, &QPushButton::clicked, this, [this] { setFontSizePx(font_px_ - 1, true); });
    connect(font_inc_btn_, &QPushButton::clicked, this, [this] { setFontSizePx(font_px_ + 1, true); });
    connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
            this, [this] { if (canvas_) canvas_->update(); });
    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        loadFontSize(settings);
    }
    applyFontSize();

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
    if (lock_mode_) {
        commitLockedTransform();
    }
    block_id_ = block_id;
    cursor_row_ = 0;
    cursor_col_ = 0;
    sel_anchor_row_ = 0;
    sel_anchor_col_ = 0;
    has_range_sel_ = false;
    locked_note_ids_.clear();
    playhead_row_ = -1;
    refreshFromBlock();
}

QString TrackerEditorWidget::titleText() const {
    return title_label_ ? title_label_->text() : QString();
}

void TrackerEditorWidget::refreshFromBlock() {
    if (const auto* blk = currentBlock()) {
        if (lock_mode_) {
            locked_note_ids_.erase(
                std::remove_if(locked_note_ids_.begin(), locked_note_ids_.end(),
                               [blk](uint64_t id) { return blk->findNote(id) == nullptr; }),
                locked_note_ids_.end());
            if (locked_note_ids_.empty()) {
                lock_mode_ = false;
                lock_dirty_ = false;
                has_range_sel_ = false;
            }
        }
        grid_ = TrackerProjection::fromBlock(*blk, min_columns_);
        const int disp_id = song_.displayIdForBlock(blk->id);
        title_label_->setText(disp_id > 0 ? QStringLiteral("#%1").arg(disp_id)
                                          : QString::fromStdString(blk->id));
        title_label_->setToolTip(
            QStringLiteral("%1 — %2").arg(QString::fromStdString(blk->id),
                                          QString::fromStdString(blk->name)));
        cursor_row_ = std::clamp(cursor_row_, 0, std::max(0, grid_.num_rows - 1));
        cursor_col_ = std::clamp(cursor_col_, 0, std::max(0, grid_.num_columns - 1));
        sel_anchor_row_ = std::clamp(sel_anchor_row_, 0, std::max(0, grid_.num_rows - 1));
        sel_anchor_col_ = std::clamp(sel_anchor_col_, 0, std::max(0, grid_.num_columns - 1));
    } else {
        grid_ = TrackerGrid{};
        cursor_row_ = 0;
        cursor_col_ = 0;
        sel_anchor_row_ = 0;
        sel_anchor_col_ = 0;
        has_range_sel_ = false;
        lock_mode_ = false;
        lock_dirty_ = false;
        locked_note_ids_.clear();
        playhead_row_ = -1;
        title_label_->setText(QStringLiteral("#--"));
        title_label_->setToolTip(QString());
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
    const int next_r = std::clamp(row, 0, grid_.num_rows - 1);
    const int next_c = std::clamp(col, 0, grid_.num_columns - 1);
    if (extend_selection) {
        if (!has_range_sel_) {
            sel_anchor_row_ = cursor_row_;
            sel_anchor_col_ = cursor_col_;
        }
        cursor_row_ = next_r;
        cursor_col_ = next_c;
        has_range_sel_ = true;
    } else {
        cursor_row_ = next_r;
        cursor_col_ = next_c;
        sel_anchor_row_ = cursor_row_;
        sel_anchor_col_ = cursor_col_;
        has_range_sel_ = false;
    }
    ensureCursorVisible();
    canvas_->update();
}

void TrackerEditorWidget::clearRangeSelection() {
    if (!has_range_sel_ && sel_anchor_row_ == cursor_row_ && sel_anchor_col_ == cursor_col_) {
        return;
    }
    has_range_sel_ = false;
    sel_anchor_row_ = cursor_row_;
    sel_anchor_col_ = cursor_col_;
    if (canvas_) {
        canvas_->update();
    }
}

void TrackerEditorWidget::setRangeSelection(int anchor_row, int anchor_col,
                                            int cursor_row, int cursor_col) {
    if (grid_.num_rows <= 0 || grid_.num_columns <= 0) {
        return;
    }
    sel_anchor_row_ = std::clamp(anchor_row, 0, grid_.num_rows - 1);
    sel_anchor_col_ = std::clamp(anchor_col, 0, grid_.num_columns - 1);
    cursor_row_ = std::clamp(cursor_row, 0, grid_.num_rows - 1);
    cursor_col_ = std::clamp(cursor_col, 0, grid_.num_columns - 1);
    has_range_sel_ = true;
    ensureCursorVisible();
    if (canvas_) {
        canvas_->update();
    }
}

bool TrackerEditorWidget::hasRangeSelection() const noexcept {
    return has_range_sel_ || sel_anchor_row_ != cursor_row_ || sel_anchor_col_ != cursor_col_;
}

int TrackerEditorWidget::selectionStartCol() const noexcept {
    return std::min(sel_anchor_col_, cursor_col_);
}

int TrackerEditorWidget::selectionEndCol() const noexcept {
    return std::max(sel_anchor_col_, cursor_col_);
}

std::vector<uint64_t> TrackerEditorWidget::collectNoteIdsInSelection() const {
    std::vector<uint64_t> ids;
    if (grid_.num_rows <= 0 || grid_.num_columns <= 0) {
        return ids;
    }
    const int lo_r = std::max(0, selectionStartRow());
    const int hi_r = std::min({selectionEndRow(), grid_.num_rows - 1, static_cast<int>(grid_.rows.size()) - 1});
    const int lo_c = std::max(0, selectionStartCol());
    const int hi_c = std::min(selectionEndCol(), grid_.num_columns - 1);
    for (int r = lo_r; r <= hi_r; ++r) {
        const auto& row_cols = grid_.rows[static_cast<size_t>(r)].columns;
        for (int c = lo_c; c <= hi_c && c < static_cast<int>(row_cols.size()); ++c) {
            const auto& cell = row_cols[static_cast<size_t>(c)];
            if (cell.kind == TrackerCellKind::NoteOn && cell.note_id != 0) {
                if (std::find(ids.begin(), ids.end(), cell.note_id) == ids.end()) {
                    ids.push_back(cell.note_id);
                }
            }
        }
    }
    return ids;
}

bool TrackerEditorWidget::isNoteLocked(uint64_t note_id) const noexcept {
    return std::find(locked_note_ids_.begin(), locked_note_ids_.end(), note_id) !=
           locked_note_ids_.end();
}

void TrackerEditorWidget::commitLockedTransform() {
    if (!lock_mode_) {
        return;
    }
    const bool dirty = lock_dirty_;
    const bool multi = locked_note_ids_.size() > 1;
    lock_mode_ = false;
    lock_dirty_ = false;
    locked_note_ids_.clear();
    has_range_sel_ = false;
    sel_anchor_row_ = cursor_row_;
    sel_anchor_col_ = cursor_col_;
    if (auto* blk = currentBlock(); blk && dirty) {
        const MidiBlock after = *blk;
        commitEdit(std::move(lock_before_), after,
                   multi ? QStringLiteral("Tracker Edit Notes") : QStringLiteral("Tracker Edit Note"));
    }
    refreshFromBlock();
}

void TrackerEditorWidget::cancelLockedTransform() {
    if (!lock_mode_) {
        return;
    }
    const bool dirty = lock_dirty_;
    lock_mode_ = false;
    lock_dirty_ = false;
    locked_note_ids_.clear();
    has_range_sel_ = false;
    sel_anchor_row_ = cursor_row_;
    sel_anchor_col_ = cursor_col_;
    if (auto* blk = currentBlock(); blk && dirty) {
        *blk = std::move(lock_before_);
    }
    refreshFromBlock();
}

void TrackerEditorWidget::clearSelectionRange() {
    auto* blk = currentBlock();
    if (!blk) {
        return;
    }
    const auto ids = collectNoteIdsInSelection();
    has_range_sel_ = false;
    sel_anchor_row_ = cursor_row_;
    sel_anchor_col_ = cursor_col_;
    if (ids.empty()) {
        if (canvas_) canvas_->update();
        return;
    }
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    for (uint64_t id : ids) {
        after.removeNote(id);
    }
    commitEdit(std::move(before), after,
               ids.size() > 1 ? QStringLiteral("Tracker Clear Range") : QStringLiteral("Tracker Clear Cell"));
}

void TrackerEditorWidget::setCursorFromTick(Tick block_local_tick) {
    if (grid_.num_rows <= 0 || grid_.num_columns <= 0 || grid_.ticks_per_row <= 0) {
        return;
    }
    const int row = std::clamp(
        static_cast<int>(std::max<Tick>(0, block_local_tick) / grid_.ticks_per_row),
        0, grid_.num_rows - 1);
    setCursor(row, cursor_col_, false);
}

void TrackerEditorWidget::applyFontSize() {
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setPixelSize(font_px_);
    mono_font_ = mono;
    const QFontMetrics fm(mono);
    row_height_ = std::max(18, font_px_ + 7);
    header_height_ = std::max(22, font_px_ + 11);
    row_num_width_ = std::max(44, fm.horizontalAdvance(QStringLiteral("0000")) + 12);
    const int cell_w = fm.horizontalAdvance(QStringLiteral("C#4  7F d00")) + 20;
    const int hdr_w = fm.horizontalAdvance(QStringLiteral("COL00 N V D")) + 16;
    col_width_ = std::max({112, cell_w, hdr_w});
    if (font_dec_btn_) {
        font_dec_btn_->setEnabled(font_px_ > kMinFontPx);
    }
    if (font_inc_btn_) {
        font_inc_btn_->setEnabled(font_px_ < kMaxFontPx);
    }
    updateCanvasGeometry();
}

void TrackerEditorWidget::setFontSettingsKey(const QString& key) {
    if (key.isEmpty()) {
        return;
    }
    font_settings_key_ = key;
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    loadFontSize(settings);
}

void TrackerEditorWidget::setFontSizePx(int px, bool persist) {
    font_px_ = std::clamp(px, kMinFontPx, kMaxFontPx);
    applyFontSize();
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveFontSize(settings);
    }
}

void TrackerEditorWidget::resetFontSize(bool persist) {
    setFontSizePx(kDefaultFontPx, persist);
}

void TrackerEditorWidget::saveFontSize(QSettings& settings) const {
    settings.setValue(font_settings_key_, font_px_);
}

void TrackerEditorWidget::loadFontSize(QSettings& settings) {
    const int saved = settings.value(font_settings_key_, kDefaultFontPx).toInt();
    font_px_ = std::clamp(saved, kMinFontPx, kMaxFontPx);
    applyFontSize();
}

bool TrackerEditorWidget::eventFilter(QObject* watched, QEvent* event) {
    if (event && event->type() == QEvent::Wheel &&
        ((scroll_area_ && watched == scroll_area_->viewport()) || watched == canvas_)) {
        auto* we = static_cast<QWheelEvent*>(event);
        if ((we->modifiers() & Qt::ControlModifier) != 0) {
            const int dy = we->angleDelta().y();
            if (dy != 0) {
                setFontSizePx(font_px_ + (dy > 0 ? 1 : -1), true);
            }
            we->accept();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TrackerEditorWidget::ensureCursorVisible() {
    const int x = row_num_width_ + cursor_col_ * col_width_;
    const int y = header_height_ + cursor_row_ * row_height_;
    scroll_area_->ensureVisible(x + col_width_ / 2, y + row_height_ / 2, col_width_ / 2, row_height_ * 2);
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
    const bool keypad = (mods & Qt::KeypadModifier) != 0;

    const bool is_enter = (qt_key == Qt::Key_Return || qt_key == Qt::Key_Enter);
    const bool is_del = (qt_key == Qt::Key_Delete || qt_key == Qt::Key_Backspace ||
                         (keypad && qt_key == Qt::Key_Period));
    const bool is_up = (qt_key == Qt::Key_Up) || (keypad && qt_key == Qt::Key_8);
    const bool is_dn = (qt_key == Qt::Key_Down) || (keypad && qt_key == Qt::Key_2);
    const bool is_lt = (qt_key == Qt::Key_Left) || (keypad && qt_key == Qt::Key_4);
    const bool is_rt = (qt_key == Qt::Key_Right) || (keypad && qt_key == Qt::Key_6);
    const bool is_oct_up = (qt_key == Qt::Key_PageUp) || (keypad && qt_key == Qt::Key_9);
    const bool is_oct_dn = (qt_key == Qt::Key_PageDown) || (keypad && qt_key == Qt::Key_3);
    const bool is_plus = (qt_key == Qt::Key_Plus);
    const bool is_minus = (qt_key == Qt::Key_Minus);

    // -----------------------------------------------------------------------
    // Locked Transform Mode (entered with Enter on selection or single note)
    // -----------------------------------------------------------------------
    if (lock_mode_) {
        locked_note_ids_.erase(
            std::remove_if(locked_note_ids_.begin(), locked_note_ids_.end(),
                           [blk](uint64_t id) { return blk->findNote(id) == nullptr; }),
            locked_note_ids_.end());
        if (locked_note_ids_.empty()) {
            lock_mode_ = false;
            lock_dirty_ = false;
            has_range_sel_ = false;
            refreshFromBlock();
            return true;
        }
        if (is_enter) {
            commitLockedTransform();
            return true;
        }
        if (qt_key == Qt::Key_Escape) {
            cancelLockedTransform();
            return true;
        }
        if (is_del) {
            const bool multi = locked_note_ids_.size() > 1;
            const auto to_remove = locked_note_ids_;
            for (uint64_t id : to_remove) {
                blk->removeNote(id);
            }
            MidiBlock before = std::move(lock_before_);
            const MidiBlock after = *blk;
            lock_mode_ = false;
            lock_dirty_ = false;
            locked_note_ids_.clear();
            has_range_sel_ = false;
            sel_anchor_row_ = cursor_row_;
            sel_anchor_col_ = cursor_col_;
            commitEdit(std::move(before), after,
                       multi ? QStringLiteral("Tracker Delete Selected Notes")
                             : QStringLiteral("Tracker Delete Note"));
            refreshFromBlock();
            return true;
        }
        if (is_up || is_dn) {
            const Tick tpr = std::max<Tick>(1, grid_.ticks_per_row);
            const Tick len = (blk->length_ticks > 0) ? blk->length_ticks : (static_cast<Tick>(grid_.num_rows) * tpr);
            Tick min_s = std::numeric_limits<Tick>::max();
            Tick max_s = 0;
            for (uint64_t id : locked_note_ids_) {
                if (const auto* n = blk->findNote(id)) {
                    min_s = std::min(min_s, n->start_tick);
                    max_s = std::max(max_s, n->start_tick);
                }
            }
            const Tick max_start = (len > 0) ? std::max<Tick>(0, len - 1) : (max_s + tpr);
            const Tick req = is_dn ? tpr : -tpr;
            const Tick delta = (req > 0) ? std::min<Tick>(req, std::max<Tick>(0, max_start - max_s))
                                         : std::max<Tick>(req, -min_s);
            if (delta != 0) {
                for (uint64_t id : locked_note_ids_) {
                    if (auto* n = blk->findNote(id)) {
                        n->start_tick = std::max<Tick>(0, n->start_tick + delta);
                        if (len > 0 && n->start_tick + n->duration_tick > len) {
                            n->duration_tick = std::max<Tick>(1, len - n->start_tick);
                        }
                    }
                }
                const int dr = (delta > 0) ? 1 : -1;
                cursor_row_ = std::clamp(cursor_row_ + dr, 0, std::max(0, grid_.num_rows - 1));
                sel_anchor_row_ = std::clamp(sel_anchor_row_ + dr, 0, std::max(0, grid_.num_rows - 1));
                grid_ = TrackerProjection::fromBlock(*blk, min_columns_);
                lock_dirty_ = true;
                ensureCursorVisible();
                if (canvas_) canvas_->update();
            }
            return true;
        }
        if (is_lt || is_rt || is_oct_up || is_oct_dn) {
            const int req = is_lt ? -1 : (is_rt ? 1 : (is_oct_up ? 12 : -12));
            int min_p = 127;
            int max_p = 0;
            for (uint64_t id : locked_note_ids_) {
                if (const auto* n = blk->findNote(id)) {
                    min_p = std::min(min_p, static_cast<int>(n->pitch));
                    max_p = std::max(max_p, static_cast<int>(n->pitch));
                }
            }
            const int delta = (req > 0) ? std::min(req, 127 - max_p) : std::max(req, -min_p);
            if (delta != 0) {
                for (uint64_t id : locked_note_ids_) {
                    if (auto* n = blk->findNote(id)) {
                        n->pitch = static_cast<uint8_t>(std::clamp(static_cast<int>(n->pitch) + delta, 0, 127));
                    }
                }
                grid_ = TrackerProjection::fromBlock(*blk, min_columns_);
                lock_dirty_ = true;
                if (const auto* lead = blk->findNote(locked_note_ids_.front())) {
                    emit previewNoteRequested(blk->default_channel, lead->pitch, lead->velocity);
                }
                if (canvas_) canvas_->update();
            }
            return true;
        }
        if (is_plus || is_minus || qt_key == Qt::Key_Equal) {
            const int dir = is_minus ? -1 : 1;
            const int step_v = shift ? 1 : 8;
            bool changed = false;
            for (uint64_t id : locked_note_ids_) {
                if (auto* n = blk->findNote(id)) {
                    const int nv = std::clamp(static_cast<int>(n->velocity) + dir * step_v, 1, 127);
                    if (nv != n->velocity) {
                        n->velocity = static_cast<uint8_t>(nv);
                        changed = true;
                    }
                }
            }
            if (changed) {
                grid_ = TrackerProjection::fromBlock(*blk, min_columns_);
                lock_dirty_ = true;
                if (canvas_) canvas_->update();
            }
            return true;
        }
        return false;
    }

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

    // Navigation (arrows + Keypad 8/2/4/6/9/3 + Shift 2D range select)
    if (is_up) {
        setCursor(cursor_row_ - 1, cursor_col_, shift);
        return true;
    }
    if (is_dn) {
        setCursor(cursor_row_ + 1, cursor_col_, shift);
        return true;
    }
    if (is_lt) {
        setCursor(cursor_row_, cursor_col_ - 1, shift);
        return true;
    }
    if (is_rt) {
        setCursor(cursor_row_, cursor_col_ + 1, shift);
        return true;
    }
    if (is_oct_up) {
        setCursor(cursor_row_ - std::max(1, grid_.lpb * 2), cursor_col_, shift);
        return true;
    }
    if (is_oct_dn) {
        setCursor(cursor_row_ + std::max(1, grid_.lpb * 2), cursor_col_, shift);
        return true;
    }
    const bool is_home = (qt_key == Qt::Key_Home) || (keypad && qt_key == Qt::Key_7);
    const bool is_end = (qt_key == Qt::Key_End) || (keypad && qt_key == Qt::Key_1);
    if (is_home) {
        setCursor(0, cursor_col_, shift);
        return true;
    }
    if (is_end) {
        setCursor(grid_.num_rows - 1, cursor_col_, shift);
        return true;
    }
    if (qt_key == Qt::Key_Escape) {
        if (hasRangeSelection()) {
            clearRangeSelection();
            return true;
        }
        return false;
    }
    if (is_del) {
        if (hasRangeSelection()) {
            clearSelectionRange();
        } else {
            clearCursorCell();
        }
        return true;
    }
    if (is_enter) {
        auto ids = collectNoteIdsInSelection();
        if (!ids.empty()) {
            lock_before_ = *blk;
            lock_dirty_ = false;
            locked_note_ids_ = std::move(ids);
            lock_mode_ = true;
            if (const auto* lead = blk->findNote(locked_note_ids_.front())) {
                emit previewNoteRequested(blk->default_channel, lead->pitch, lead->velocity);
            }
            if (canvas_) canvas_->update();
        }
        return true;
    }
    if (qt_key == Qt::Key_QuoteLeft || qt_key == Qt::Key_Equal) {
        insertNoteOffAtCursor();
        return true;
    }

    // Ignore note shortcuts when Ctrl/Alt/Keypad are held (preserve shortcuts & Keypad nav)
    if (ctrl || alt || keypad) {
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
        cursor_row_ >= static_cast<int>(grid_.rows.size()) || cursor_col_ < 0 ||
        cursor_col_ >= grid_.num_columns ||
        cursor_col_ >= static_cast<int>(grid_.rows[static_cast<size_t>(cursor_row_)].columns.size())) {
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
    if (!blk || semitones == 0) {
        return;
    }
    const auto ids = collectNoteIdsInSelection();
    if (ids.empty()) {
        return;
    }
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    bool changed = false;
    for (uint64_t id : ids) {
        if (auto* n = after.findNote(id)) {
            n->pitch = static_cast<uint8_t>(std::clamp(static_cast<int>(n->pitch) + semitones, 0, 127));
            changed = true;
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
    const int lo_c = std::max(0, selectionStartCol());
    const int hi_c = std::min(selectionEndCol(), grid_.num_columns - 1);
    for (int c = lo_c; c <= hi_c; ++c) {
        TrackerProjection::interpolateVelocity(after, selectionStartRow(), selectionEndRow(),
                                               c, start_vel, end_vel);
    }
    commitEdit(std::move(before), after, QStringLiteral("Tracker Interpolate Velocity"));
}

void TrackerEditorWidget::focusCanvas() {
    if (canvas_) {
        canvas_->setFocus(Qt::TabFocusReason);
    }
}

QWidget* TrackerEditorWidget::canvasWidget() const noexcept {
    return canvas_;
}

}  // namespace midiseq::gui
