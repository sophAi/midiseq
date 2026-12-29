#include "EventListWidget.hpp"

#include "ScrollableToolbar.hpp"
#include "UiThemeManager.hpp"
#include "UndoCommands.hpp"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>

namespace midiseq::gui {

namespace {

enum EventColumn : int {
    ColTime = 0,
    ColKind = 1,
    ColData1 = 2,
    ColData2 = 3,
    ColDur = 4,
    ColFxParam = 5,
    ColCount
};

// Scheme E1 bidirectional inline editor for Dummy-CC mapped FX parameters.
class FxParamItemDelegate final : public QStyledItemDelegate {
public:
    explicit FxParamItemDelegate(EventListWidget* owner, QObject* parent = nullptr)
        : QStyledItemDelegate(parent), owner_(owner) {}

    QWidget* createEditor(QWidget* parent,
                          const QStyleOptionViewItem&,
                          const QModelIndex& index) const override {
        if (!owner_) return nullptr;
        const auto entry_opt = owner_->primaryFxBindingForRow(index.row());
        if (!entry_opt.has_value()) return nullptr;
        const auto& spec = entry_opt->spec;
        const auto& b = entry_opt->binding;

        if (spec.kind == ParamControlKind::Combo) {
            auto* cb = new QComboBox(parent);
            for (size_t i = 0; i < spec.combo_items.size(); ++i) {
                cb->addItem(QStringLiteral("%1: %2")
                                .arg(i)
                                .arg(QString::fromStdString(spec.combo_items[i])),
                            static_cast<int>(i));
            }
            connect(cb, QOverload<int>::of(&QComboBox::activated),
                    this, [this, cb](int) {
                        auto* self = const_cast<FxParamItemDelegate*>(this);
                        emit self->commitData(cb);
                        emit self->closeEditor(cb);
                    });
            return cb;
        }
        if (spec.kind == ParamControlKind::CheckBox) {
            auto* cb = new QComboBox(parent);
            cb->addItem(QStringLiteral("OFF"), 0);
            cb->addItem(QStringLiteral("ON"), 1);
            connect(cb, QOverload<int>::of(&QComboBox::activated),
                    this, [this, cb](int) {
                        auto* self = const_cast<FxParamItemDelegate*>(this);
                        emit self->commitData(cb);
                        emit self->closeEditor(cb);
                    });
            return cb;
        }
        double lo = spec.min_val;
        double hi = spec.max_val;
        if (b.mode == CcMapMode::Linear) {
            lo = std::clamp(std::min(b.out_min, b.out_max), spec.min_val, spec.max_val);
            hi = std::clamp(std::max(b.out_min, b.out_max), spec.min_val, spec.max_val);
        }
        if (spec.is_integer) {
            auto* sp = new QSpinBox(parent);
            sp->setRange(static_cast<int>(std::llround(lo)), static_cast<int>(std::llround(hi)));
            return sp;
        }
        auto* dsp = new QDoubleSpinBox(parent);
        dsp->setDecimals(2);
        dsp->setRange(lo, hi);
        return dsp;
    }

    void setEditorData(QWidget* editor, const QModelIndex& index) const override {
        if (!owner_ || !editor) return;
        const auto entry_opt = owner_->primaryFxBindingForRow(index.row());
        const int cc_val = owner_->ccValueForRow(index.row());
        if (!entry_opt.has_value() || cc_val < 0) return;
        const double eval = evaluateCcBindingValue(
            entry_opt->spec, entry_opt->binding, static_cast<uint8_t>(std::clamp(cc_val, 0, 127)));
        if (auto* cb = qobject_cast<QComboBox*>(editor)) {
            const int target = static_cast<int>(std::llround(eval));
            const int idx = cb->findData(target);
            cb->setCurrentIndex(idx >= 0 ? idx : 0);
        } else if (auto* sp = qobject_cast<QSpinBox*>(editor)) {
            sp->setValue(static_cast<int>(std::llround(eval)));
        } else if (auto* dsp = qobject_cast<QDoubleSpinBox*>(editor)) {
            dsp->setValue(eval);
        }
    }

    void setModelData(QWidget* editor, QAbstractItemModel*, const QModelIndex& index) const override {
        if (!owner_ || !editor) return;
        double target_val = 0.0;
        if (auto* cb = qobject_cast<QComboBox*>(editor)) {
            target_val = cb->currentData().toDouble();
        } else if (auto* sp = qobject_cast<QSpinBox*>(editor)) {
            target_val = static_cast<double>(sp->value());
        } else if (auto* dsp = qobject_cast<QDoubleSpinBox*>(editor)) {
            target_val = dsp->value();
        } else {
            return;
        }
        const int row = index.row();
        QPointer<EventListWidget> guard(owner_);
        QMetaObject::invokeMethod(
            owner_,
            [guard, row, target_val] {
                if (guard) {
                    guard->setFxParamValueProgrammatic(row, target_val);
                }
            },
            Qt::QueuedConnection);
    }

private:
    EventListWidget* owner_ = nullptr;
};

class QuickInsertMenu : public QMenu {
public:
    QAction* act_note = nullptr;
    QAction* act_cc = nullptr;
    QAction* act_pb = nullptr;
    QAction* act_bpc = nullptr;

    explicit QuickInsertMenu(QWidget* parent = nullptr) : QMenu(parent) {}

protected:
    void keyPressEvent(QKeyEvent* ev) override {
        const auto mods = ev->modifiers() &
                          (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
        if (mods == Qt::NoModifier) {
            QAction* chosen = nullptr;
            switch (ev->key()) {
                case Qt::Key_N: chosen = act_note; break;
                case Qt::Key_C: chosen = act_cc; break;
                case Qt::Key_P: chosen = act_pb; break;
                case Qt::Key_B: chosen = act_bpc; break;
                default: break;
            }
            if (chosen) {
                setActiveAction(chosen);
                chosen->trigger();
                close();
                ev->accept();
                return;
            }
        }
        QMenu::keyPressEvent(ev);
    }
};

QString formatNoteName(uint8_t pitch) {
    static constexpr const char* kNames[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    const int oct = (static_cast<int>(pitch) / 12) - 1;
    return QStringLiteral("%1%2 (%3)")
        .arg(QLatin1String(kNames[pitch % 12]))
        .arg(oct)
        .arg(pitch);
}

QString formatCcName(uint8_t cc) {
    const char* name = nullptr;
    switch (cc) {
        case 0:   name = "BankM"; break;
        case 1:   name = "Mod"; break;
        case 2:   name = "Breath"; break;
        case 5:   name = "PortaT"; break;
        case 7:   name = "Vol"; break;
        case 10:  name = "Pan"; break;
        case 11:  name = "Expr"; break;
        case 32:  name = "BankL"; break;
        case 64:  name = "Sustain"; break;
        case 65:  name = "Porta"; break;
        case 71:  name = "Res"; break;
        case 72:  name = "Rel"; break;
        case 73:  name = "Atk"; break;
        case 74:  name = "Cutoff"; break;
        case 91:  name = "Reverb"; break;
        case 93:  name = "Chorus"; break;
        case 94:  name = "Var"; break;
        default:  break;
    }
    if (name) {
        return QStringLiteral("CC%1 %2").arg(cc).arg(QLatin1String(name));
    }
    return QStringLiteral("CC%1").arg(cc);
}

QString formatBankPair(int16_t msb, int16_t lsb) {
    const QString ms = (msb >= 0) ? QString::number(msb) : QStringLiteral("-");
    const QString ls = (lsb >= 0) ? QString::number(lsb) : QStringLiteral("-");
    return QStringLiteral("%1:%2").arg(ms, ls);
}

bool parseCcNumber(const QString& text, uint8_t& out_cc) {
    QString s = text.trimmed();
    if (s.startsWith(QStringLiteral("cc"), Qt::CaseInsensitive)) {
        s = s.mid(2).trimmed();
    }
    int num_len = 0;
    while (num_len < s.size() && s[num_len].isDigit()) {
        ++num_len;
    }
    if (num_len == 0) {
        return false;
    }
    bool ok = false;
    const int val = s.left(num_len).toInt(&ok);
    if (!ok) {
        return false;
    }
    out_cc = static_cast<uint8_t>(std::clamp(val, 0, 127));
    return true;
}

bool parseBankPart(const QString& raw, int16_t& out_val) {
    const QString s = raw.trimmed();
    if (s.isEmpty() || s == QStringLiteral("-") || s == QStringLiteral("—") ||
        s.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0) {
        out_val = -1;
        return true;
    }
    bool ok = false;
    const int v = s.toInt(&ok);
    if (!ok) {
        return false;
    }
    out_val = static_cast<int16_t>(std::clamp(v, -1, 127));
    return true;
}

}  // namespace

EventListWidget::EventListWidget(Song& song,
                                 QUndoStack* undo_stack,
                                 BlockEditedCallback on_block_edited,
                                 QWidget* parent)
    : QWidget(parent),
      song_(song),
      undo_stack_(undo_stack),
      on_block_edited_(std::move(on_block_edited)) {
    buildUi();
    refreshFromBlock();
}

void EventListWidget::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(2);

    auto* toolbar_scroll = new ScrollableToolbar(this);
    QWidget* bar_parent = toolbar_scroll->contentWidget();
    auto* bar = toolbar_scroll->contentLayout();
    title_label_ = new QLabel(QStringLiteral("#--"), bar_parent);
    title_label_->setObjectName(QStringLiteral("eventListTitleLabel"));
    title_label_->setStyleSheet(QStringLiteral("font-family: monospace; font-weight: bold; padding-right: 6px;"));
    bar->addWidget(title_label_);

    bar->addWidget(new QLabel(QStringLiteral("Filter:"), bar_parent));
    filter_combo_ = new QComboBox(bar_parent);
    filter_combo_->setObjectName(QStringLiteral("eventFilterCombo"));
    filter_combo_->setToolTip(QStringLiteral("Filter displayed MIDI event types"));
    filter_combo_->addItem(QStringLiteral("All"), FilterAll);
    filter_combo_->addItem(QStringLiteral("Notes"), FilterNotes);
    filter_combo_->addItem(QStringLiteral("CC"), FilterCC);
    filter_combo_->addItem(QStringLiteral("Pitch Bend"), FilterPitchBend);
    filter_combo_->addItem(QStringLiteral("Bank+PC"), FilterBankProgram);
    bar->addWidget(filter_combo_);

    show_alg_check_ = new QCheckBox(QStringLiteral("Show Alg"), bar_parent);
    show_alg_check_->setObjectName(QStringLiteral("eventShowAlgCheck"));
    show_alg_check_->setToolTip(QStringLiteral("Preview rendered algorithmic notes (read-only)"));
    bar->addWidget(show_alg_check_);

    bar->addSpacing(6);
    insert_btn_ = new QPushButton(QStringLiteral("+ Ins"), bar_parent);
    insert_btn_->setObjectName(QStringLiteral("eventInsertBtn"));
    insert_btn_->setToolTip(QStringLiteral("Insert event popup (Ins / Keypad 0 — N/C/P/B)"));
    bar->addWidget(insert_btn_);

    delete_btn_ = new QPushButton(QStringLiteral("Del"), bar_parent);
    delete_btn_->setObjectName(QStringLiteral("eventDeleteBtn"));
    delete_btn_->setToolTip(QStringLiteral("Delete selected event (Del / Keypad .)"));
    bar->addWidget(delete_btn_);

    thin_btn_ = new QPushButton(QStringLiteral("Thin CC/PB"), bar_parent);
    thin_btn_->setObjectName(QStringLiteral("eventThinBtn"));
    thin_btn_->setToolTip(QStringLiteral("Remove redundant consecutive CC and Pitch Bend events"));
    bar->addWidget(thin_btn_);
    bar->addStretch(1);

    font_dec_btn_ = new QPushButton(QStringLiteral("A-"), bar_parent);
    font_dec_btn_->setObjectName(QStringLiteral("eventListFontDecBtn"));
    font_dec_btn_->setFixedWidth(28);
    font_dec_btn_->setToolTip(QStringLiteral("Decrease Event List font size (Ctrl+Wheel Down)"));
    bar->addWidget(font_dec_btn_);

    font_inc_btn_ = new QPushButton(QStringLiteral("A+"), bar_parent);
    font_inc_btn_->setObjectName(QStringLiteral("eventListFontIncBtn"));
    font_inc_btn_->setFixedWidth(28);
    font_inc_btn_->setToolTip(QStringLiteral("Increase Event List font size (Ctrl+Wheel Up)"));
    bar->addWidget(font_inc_btn_);
    root->addWidget(toolbar_scroll);

    table_ = new QTableWidget(0, ColCount, this);
    table_->setObjectName(QStringLiteral("eventListTable"));
    table_->setHorizontalHeaderLabels({
        QStringLiteral("Time"),
        QStringLiteral("Kind"),
        QStringLiteral("Data 1"),
        QStringLiteral("Data 2"),
        QStringLiteral("Dur"),
        QStringLiteral("FX Param"),
    });
    if (auto* time_hdr = table_->horizontalHeaderItem(ColTime)) {
        time_hdr->setToolTip(QStringLiteral(
            "Time (xx -> xx:01:000 | xx:yy -> xx:yy:000 | xx:yy:zzz)"));
    }
    if (auto* fx_hdr = table_->horizontalHeaderItem(ColFxParam)) {
        fx_hdr->setToolTip(QStringLiteral(
            "Mapped FX parameter readout for Dummy CC (double-click or Enter to edit directly)"));
    }
    table_->verticalHeader()->setVisible(false);
    table_->verticalHeader()->setDefaultSectionSize(22);
    table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setItemDelegateForColumn(ColFxParam, new FxParamItemDelegate(this, table_));
    table_->setSelectionBehavior(QAbstractItemView::SelectItems);
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    table_->setTabKeyNavigation(false);
    table_->setAlternatingRowColors(false);
    table_->setStyleSheet(QStringLiteral(
        "QTableWidget { font-family: monospace; font-size: 12px; }"
        "QTableWidget::item:selected { background-color: #2f4f6f; color: #ffffff; border: 1px solid #4fc3f7; }"));
    table_->setColumnWidth(ColTime, 102);
    table_->setColumnWidth(ColKind, 60);
    table_->setColumnWidth(ColData1, 114);
    table_->setColumnWidth(ColData2, 78);
    table_->setColumnWidth(ColDur, 78);
    table_->setColumnWidth(ColFxParam, 190);
    table_->installEventFilter(this);
    table_->viewport()->installEventFilter(this);
    root->addWidget(table_, 1);

    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        loadFontSize(settings);
    }
    applyFontSize();

    connect(filter_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { refreshFromBlock(); });
    connect(show_alg_check_, &QCheckBox::toggled,
            this, [this] { refreshFromBlock(); });
    connect(insert_btn_, &QPushButton::clicked, this, [this] { showInsertPopup(); });
    connect(delete_btn_, &QPushButton::clicked, this, [this] { deleteSelectedEvent(); });
    connect(thin_btn_, &QPushButton::clicked, this, [this] { thinControllers(); });
    connect(font_dec_btn_, &QPushButton::clicked, this, [this] { setFontSizePx(font_px_ - 1, true); });
    connect(font_inc_btn_, &QPushButton::clicked, this, [this] { setFontSizePx(font_px_ + 1, true); });
    connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
            this, [this] { applyFontSize(); });
    connect(table_, &QTableWidget::itemChanged, this, &EventListWidget::onItemChanged);
}

void EventListWidget::applyFontSize() {
    if (!table_) {
        return;
    }
    table_->setStyleSheet(
        QStringLiteral(
            "QTableWidget { font-family: monospace; font-size: %1px; }"
            "QTableWidget::item:selected { background-color: %2; color: #ffffff; border: 1px solid %3; }")
            .arg(font_px_)
            .arg(UiThemeManager::instance().selectionBgColor().name(),
                 UiThemeManager::instance().focusAccentColor().name()));
    table_->verticalHeader()->setDefaultSectionSize(font_px_ + 10);
    const double scale = static_cast<double>(font_px_) / 12.0;
    table_->setColumnWidth(ColTime, static_cast<int>(std::lround(102.0 * scale)));
    table_->setColumnWidth(ColKind, static_cast<int>(std::lround(60.0 * scale)));
    table_->setColumnWidth(ColData1, static_cast<int>(std::lround(114.0 * scale)));
    table_->setColumnWidth(ColData2, static_cast<int>(std::lround(78.0 * scale)));
    table_->setColumnWidth(ColDur, static_cast<int>(std::lround(78.0 * scale)));
    table_->setColumnWidth(ColFxParam, static_cast<int>(std::lround(190.0 * scale)));
    if (font_dec_btn_) {
        font_dec_btn_->setEnabled(font_px_ > kMinFontPx);
    }
    if (font_inc_btn_) {
        font_inc_btn_->setEnabled(font_px_ < kMaxFontPx);
    }
}

void EventListWidget::setFontSizePx(int px, bool persist) {
    const int clamped = std::clamp(px, kMinFontPx, kMaxFontPx);
    const bool changed = (clamped != font_px_);
    font_px_ = clamped;
    applyFontSize();
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveFontSize(settings);
    }
    if (changed) {
        emit fontSizeChanged(font_px_);
    }
}

void EventListWidget::saveFontSize(QSettings& settings) const {
    settings.setValue(QStringLiteral("ui/event_list_font_px"), font_px_);
}

void EventListWidget::loadFontSize(QSettings& settings) {
    const int saved = settings.value(QStringLiteral("ui/event_list_font_px"), kDefaultFontPx).toInt();
    font_px_ = std::clamp(saved, kMinFontPx, kMaxFontPx);
    applyFontSize();
}

MidiBlock* EventListWidget::currentBlock() noexcept {
    return block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
}

const MidiBlock* EventListWidget::currentBlock() const noexcept {
    return block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
}

void EventListWidget::setBlock(const QString& block_id) {
    if (lock_mode_) {
        commitLockedTransform();
    }
    block_id_ = block_id;
    playhead_row_ = -1;
    last_playhead_tick_ = -1;
    refreshFromBlock();
}

QString EventListWidget::titleText() const {
    return title_label_ ? title_label_->text() : QString();
}

int EventListWidget::rowCount() const {
    return static_cast<int>(rows_.size());
}

void EventListWidget::focusTable() {
    if (table_) {
        table_->setFocus(Qt::TabFocusReason);
    }
}

void EventListWidget::setFilterKind(FilterKind kind) {
    if (!filter_combo_) return;
    const int idx = filter_combo_->findData(static_cast<int>(kind));
    if (idx >= 0) {
        filter_combo_->setCurrentIndex(idx);
    }
}

EventListWidget::FilterKind EventListWidget::filterKind() const noexcept {
    return filter_combo_ ? static_cast<FilterKind>(filter_combo_->currentData().toInt())
                         : FilterAll;
}

void EventListWidget::setShowAlgorithmic(bool show) {
    if (show_alg_check_) {
        show_alg_check_->setChecked(show);
    }
}

bool EventListWidget::showAlgorithmic() const noexcept {
    return show_alg_check_ && show_alg_check_->isChecked();
}

void EventListWidget::commitEdit(MidiBlock before, const MidiBlock& after, const QString& description) {
    pushBlockEdit(undo_stack_, song_, block_id_, std::move(before), after, description, on_block_edited_);
}

void EventListWidget::refreshFromBlock() {
    if (!table_) return;

    const int prev_row = table_->currentRow();
    const int prev_col = std::clamp(table_->currentColumn(), 0, ColCount - 1);

    QSignalBlocker sb(table_);
    updating_ = true;
    rows_.clear();
    table_->clearContents();

    const auto* blk = currentBlock();
    if (!blk) {
        table_->setRowCount(0);
        playhead_row_ = -1;
        if (title_label_) {
            title_label_->setText(QStringLiteral("#--"));
            title_label_->setToolTip(QString());
        }
        updating_ = false;
        return;
    }

    const int disp_id = song_.displayIdForBlock(blk->id);
    if (title_label_) {
        title_label_->setText(disp_id > 0 ? QStringLiteral("#%1").arg(disp_id)
                                          : QString::fromStdString(blk->id));
        title_label_->setToolTip(
            QStringLiteral("%1 — %2").arg(QString::fromStdString(blk->id),
                                          QString::fromStdString(blk->name)));
    }

    const FilterKind fk = filterKind();
    const bool inc_bpc = (fk == FilterAll || fk == FilterBankProgram);
    const bool inc_notes = (fk == FilterAll || fk == FilterNotes);
    const bool inc_cc = (fk == FilterAll || fk == FilterCC);
    const bool inc_pb = (fk == FilterAll || fk == FilterPitchBend);

    if (inc_bpc) {
        const auto& bpcs = blk->bankProgramEvents();
        for (size_t i = 0; i < bpcs.size(); ++i) {
            rows_.push_back({bpcs[i].tick, RowKind::BankProgram, static_cast<int>(bpcs[i].program), 0, i});
        }
    }
    if (inc_cc) {
        const auto& ccs = blk->ccEvents();
        for (size_t i = 0; i < ccs.size(); ++i) {
            rows_.push_back({ccs[i].tick, RowKind::CC, static_cast<int>(ccs[i].cc_number), 0, i});
        }
    }
    if (inc_pb) {
        const auto& pbs = blk->pitchBendEvents();
        for (size_t i = 0; i < pbs.size(); ++i) {
            rows_.push_back({pbs[i].tick, RowKind::PitchBend, 0, 0, i});
        }
    }

    std::vector<NoteEvent> alg_notes_cache;
    if (inc_notes) {
        for (const auto& n : blk->notes()) {
            rows_.push_back({n.start_tick, RowKind::Note, static_cast<int>(n.pitch), n.id, 0});
        }
        if (showAlgorithmic() && !blk->processors().empty()) {
            ProcessorContext ctx;
            ctx.root_key = song_.root_key;
            ctx.scale = song_.scale;
            ctx.bpm = song_.bpm;
            alg_notes_cache = blk->renderEffectiveNotes(ctx);
            for (size_t i = 0; i < alg_notes_cache.size(); ++i) {
                rows_.push_back({alg_notes_cache[i].start_tick, RowKind::AlgNote,
                                 static_cast<int>(alg_notes_cache[i].pitch), 0, i});
            }
        }
    }

    std::sort(rows_.begin(), rows_.end(), [](const EventRow& a, const EventRow& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        if (a.kind != b.kind) return static_cast<int>(a.kind) < static_cast<int>(b.kind);
        if (a.data1 != b.data1) return a.data1 < b.data1;
        if (a.note_id != b.note_id) return a.note_id < b.note_id;
        return a.vec_index < b.vec_index;
    });

    table_->setRowCount(static_cast<int>(rows_.size()));
    for (int r = 0; r < static_cast<int>(rows_.size()); ++r) {
        const auto& er = rows_[static_cast<size_t>(r)];
        const bool is_alg = (er.kind == RowKind::AlgNote);
        const bool is_locked = lock_mode_ && isRowLocked(er);
        const QColor bg = is_locked
                              ? QColor(255, 248, 225)
                              : ((r % 2 == 0) ? QColor(34, 38, 46) : QColor(29, 33, 40));

        const QString time_str = QString::fromStdString(formatBarBeatTick(er.tick));
        QString kind_str;
        QColor kind_fg(220, 226, 236);
        QString d1_str = QStringLiteral("—");
        QString d2_str = QStringLiteral("—");
        QString dur_str = QStringLiteral("—");
        QString fx_str = QStringLiteral("—");
        QString fx_cc_tip;
        bool has_fx_cc_readout = false;
        bool d1_edit = false;
        bool d2_edit = false;
        bool dur_edit = false;
        bool fx_edit = false;

        if (er.kind == RowKind::BankProgram) {
            if (er.vec_index < blk->bankProgramEvents().size()) {
                const auto& bpc = blk->bankProgramEvents()[er.vec_index];
                kind_str = QStringLiteral("BPC");
                kind_fg = QColor(128, 203, 196);
                d1_str = formatBankPair(bpc.bank_msb, bpc.bank_lsb);
                d2_str = QString::number(bpc.program);
                d1_edit = d2_edit = true;
            }
        } else if (er.kind == RowKind::Note) {
            if (const auto* n = blk->findNote(er.note_id)) {
                kind_str = QStringLiteral("Note");
                kind_fg = QColor(129, 212, 250);
                d1_str = formatNoteName(n->pitch);
                d2_str = QString::number(n->velocity);
                dur_str = QString::number(n->duration_tick);
                d1_edit = d2_edit = dur_edit = true;
            }
        } else if (er.kind == RowKind::CC) {
            if (er.vec_index < blk->ccEvents().size()) {
                const auto& cc = blk->ccEvents()[er.vec_index];
                kind_str = QStringLiteral("CC");
                kind_fg = QColor(255, 213, 79);
                d1_str = formatCcName(cc.cc_number);
                d2_str = QString::number(cc.value);
                const std::string fx_eff = blk->processors().describeCcValueEffect(cc.cc_number, cc.value);
                if (!fx_eff.empty()) {
                    fx_str = QString::fromStdString(fx_eff);
                    fx_cc_tip = QStringLiteral("CC%1 = %2 -> %3\nDouble-click or press Enter to edit FX parameter value")
                                    .arg(cc.cc_number)
                                    .arg(cc.value)
                                    .arg(fx_str);
                    has_fx_cc_readout = true;
                    fx_edit = true;
                }
                d1_edit = d2_edit = true;
            }
        } else if (er.kind == RowKind::PitchBend) {
            if (er.vec_index < blk->pitchBendEvents().size()) {
                const auto& pb = blk->pitchBendEvents()[er.vec_index];
                kind_str = QStringLiteral("PB");
                kind_fg = QColor(206, 147, 216);
                d2_str = QString::number(pb.value);
                d2_edit = true;
            }
        } else if (er.kind == RowKind::AlgNote) {
            if (er.vec_index < alg_notes_cache.size()) {
                const auto& n = alg_notes_cache[er.vec_index];
                kind_str = QStringLiteral("Note*");
                kind_fg = QColor(150, 164, 180);
                d1_str = formatNoteName(n.pitch);
                d2_str = QString::number(n.velocity);
                dur_str = QString::number(n.duration_tick);
            }
        }

        auto makeItem = [&](const QString& text, bool editable, Qt::Alignment align, const QColor& fg) {
            auto* it = new QTableWidgetItem(text);
            it->setTextAlignment(align | Qt::AlignVCenter);
            it->setBackground(bg);
            it->setForeground(is_locked ? QColor(22, 26, 34)
                                        : (is_alg ? QColor(145, 158, 174) : fg));
            if (!editable || is_alg) {
                it->setFlags(it->flags() & ~Qt::ItemIsEditable);
            }
            if (is_alg) {
                QFont f = it->font();
                f.setItalic(true);
                it->setFont(f);
            } else if (is_locked) {
                QFont f = it->font();
                f.setBold(true);
                it->setFont(f);
            }
            return it;
        };

        auto* d2_item = makeItem(d2_str, d2_edit, Qt::AlignRight, QColor(232, 236, 244));
        auto* dur_item = makeItem(dur_str, dur_edit, Qt::AlignRight, QColor(200, 212, 224));
        auto* fx_item = makeItem(fx_str, fx_edit,
                                 has_fx_cc_readout ? Qt::AlignLeft : Qt::AlignCenter,
                                 has_fx_cc_readout ? QColor(129, 212, 250) : QColor(110, 120, 134));
        if (!fx_cc_tip.isEmpty()) {
            d2_item->setToolTip(fx_cc_tip);
            fx_item->setToolTip(fx_cc_tip);
        }
        table_->setItem(r, ColTime, makeItem(time_str, !is_alg, Qt::AlignCenter, QColor(224, 230, 240)));
        table_->setItem(r, ColKind, makeItem(kind_str, false, Qt::AlignCenter, kind_fg));
        table_->setItem(r, ColData1, makeItem(d1_str, d1_edit, Qt::AlignLeft, QColor(232, 236, 244)));
        table_->setItem(r, ColData2, d2_item);
        table_->setItem(r, ColDur, dur_item);
        table_->setItem(r, ColFxParam, fx_item);
    }

    if (!rows_.empty()) {
        const int target_row = std::clamp(prev_row >= 0 ? prev_row : 0, 0, static_cast<int>(rows_.size()) - 1);
        table_->setCurrentCell(target_row, prev_col);
    }

    const int old_ph = playhead_row_;
    playhead_row_ = -1;
    if (last_playhead_tick_ >= 0 && !rows_.empty()) {
        for (int r = 0; r < static_cast<int>(rows_.size()); ++r) {
            if (rows_[static_cast<size_t>(r)].tick <= last_playhead_tick_) {
                playhead_row_ = r;
            } else {
                break;
            }
        }
        updatePlayheadHighlight(old_ph, playhead_row_);
    }

    updating_ = false;
}

void EventListWidget::updatePlayheadHighlight(int prev_row, int new_row) {
    if (!table_) return;
    QSignalBlocker sb(table_);
    const bool prev_u = updating_;
    updating_ = true;
    auto paintRow = [this](int r, bool active) {
        if (r < 0 || r >= table_->rowCount()) return;
        if (lock_mode_ && r < static_cast<int>(rows_.size()) &&
            isRowLocked(rows_[static_cast<size_t>(r)])) {
            return;
        }
        const QColor bg = active ? QColor(68, 46, 52)
                                 : ((r % 2 == 0) ? QColor(34, 38, 46) : QColor(29, 33, 40));
        for (int c = 0; c < ColCount; ++c) {
            if (auto* it = table_->item(r, c)) {
                it->setBackground(bg);
            }
        }
    };
    if (prev_row >= 0 && prev_row != new_row) {
        paintRow(prev_row, false);
    }
    if (new_row >= 0) {
        paintRow(new_row, true);
    }
    updating_ = prev_u;
}

void EventListWidget::setPlayheadTick(Tick block_local_tick) {
    last_playhead_tick_ = block_local_tick;
    int next_row = -1;
    if (block_local_tick >= 0 && !rows_.empty()) {
        for (int r = 0; r < static_cast<int>(rows_.size()); ++r) {
            if (rows_[static_cast<size_t>(r)].tick <= block_local_tick) {
                next_row = r;
            } else {
                break;
            }
        }
    }
    if (next_row != playhead_row_) {
        const int old = playhead_row_;
        playhead_row_ = next_row;
        updatePlayheadHighlight(old, playhead_row_);
    }
}

void EventListWidget::setCursorFromTick(Tick block_local_tick) {
    if (!table_ || rows_.empty()) return;
    const Tick target = std::max<Tick>(0, block_local_tick);
    int target_row = static_cast<int>(rows_.size()) - 1;
    for (int r = 0; r < static_cast<int>(rows_.size()); ++r) {
        if (rows_[static_cast<size_t>(r)].tick >= target) {
            target_row = r;
            break;
        }
    }
    const int col = std::clamp(table_->currentColumn(), 0, ColCount - 1);
    table_->setCurrentCell(target_row, col);
    if (auto* it = table_->item(target_row, col)) {
        table_->scrollToItem(it);
    }
}

bool EventListWidget::parseTimeText(const QString& text, Tick& out_tick, int beats_per_bar) {
    if (beats_per_bar <= 0) return false;
    QString s = text.trimmed();
    if (s.isEmpty()) return false;
    const QStringList parts = s.split(QLatin1Char(':'), Qt::KeepEmptyParts);
    if (parts.size() < 1 || parts.size() > 3) return false;

    auto parseNonNeg = [](const QString& part, bool allow_empty, int64_t& val) -> bool {
        const QString p = part.trimmed();
        if (p.isEmpty()) {
            if (!allow_empty) return false;
            val = 0;
            return true;
        }
        for (const QChar ch : p) {
            if (!ch.isDigit()) return false;
        }
        bool ok = false;
        const qlonglong parsed = p.toLongLong(&ok);
        if (!ok || parsed < 0) return false;
        val = static_cast<int64_t>(parsed);
        return true;
    };

    int64_t bar = 1;
    int64_t beat = 0;
    int64_t sub_tick = 0;
    if (!parseNonNeg(parts[0], false, bar)) return false;
    if (parts.size() >= 2 && !parseNonNeg(parts[1], true, beat)) return false;
    if (parts.size() >= 3 && !parseNonNeg(parts[2], true, sub_tick)) return false;

    const int64_t bar_idx = std::max<int64_t>(1, bar) - 1;
    const int64_t beat_idx = (parts.size() >= 2 && beat > 1)
                                 ? std::clamp<int64_t>(beat - 1, 0, beats_per_bar - 1)
                                 : 0;
    const int64_t tick_in_beat = (parts.size() >= 3)
                                     ? std::clamp<int64_t>(sub_tick, 0, kPPQ - 1)
                                     : 0;
    out_tick = (bar_idx * beats_per_bar + beat_idx) * kPPQ + tick_in_beat;
    return true;
}

bool EventListWidget::parsePitchText(const QString& text, uint8_t& out_pitch) {
    const QString s = text.trimmed();
    if (s.isEmpty()) return false;

    bool ok = false;
    const int numeric = s.toInt(&ok);
    if (ok) {
        out_pitch = static_cast<uint8_t>(std::clamp(numeric, 0, 127));
        return true;
    }

    int base = -1;
    switch (s[0].toUpper().toLatin1()) {
        case 'C': base = 0; break;
        case 'D': base = 2; break;
        case 'E': base = 4; break;
        case 'F': base = 5; break;
        case 'G': base = 7; break;
        case 'A': base = 9; break;
        case 'B': base = 11; break;
        default: return false;
    }
    int idx = 1;
    if (idx < s.size()) {
        if (s[idx] == QLatin1Char('#')) {
            ++base;
            ++idx;
        } else if (s[idx] == QLatin1Char('b')) {
            --base;
            ++idx;
        }
    }
    int oct_end = idx;
    if (oct_end < s.size() && s[oct_end] == QLatin1Char('-')) {
        ++oct_end;
    }
    while (oct_end < s.size() && s[oct_end].isDigit()) {
        ++oct_end;
    }
    if (oct_end == idx) {
        return false;
    }
    const int oct = s.mid(idx, oct_end - idx).toInt(&ok);
    if (!ok) return false;
    const int midi = (oct + 1) * 12 + base;
    out_pitch = static_cast<uint8_t>(std::clamp(midi, 0, 127));
    return true;
}

bool EventListWidget::parseBankText(const QString& text, int16_t& out_msb, int16_t& out_lsb) {
    const QString s = text.trimmed();
    if (s.isEmpty()) {
        return false;
    }
    if (s == QStringLiteral("-") || s == QStringLiteral("—") ||
        s.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0) {
        out_msb = -1;
        out_lsb = -1;
        return true;
    }
    const QStringList parts = s.split(QLatin1Char(':'), Qt::KeepEmptyParts);
    if (parts.size() == 1) {
        int16_t msb = -1;
        if (!parseBankPart(parts[0], msb)) return false;
        out_msb = msb;
        out_lsb = -1;
        return true;
    }
    if (parts.size() == 2) {
        int16_t msb = -1;
        int16_t lsb = -1;
        if (!parseBankPart(parts[0], msb) || !parseBankPart(parts[1], lsb)) {
            return false;
        }
        out_msb = msb;
        out_lsb = lsb;
        return true;
    }
    return false;
}

Tick EventListWidget::defaultInsertTick() const noexcept {
    const auto* blk = currentBlock();
    const Tick max_tick = (blk && blk->length_ticks > 0) ? (blk->length_ticks - 1) : 0;
    if (table_) {
        const int r = table_->currentRow();
        if (r >= 0 && r < static_cast<int>(rows_.size())) {
            return std::clamp<Tick>(rows_[static_cast<size_t>(r)].tick, 0, std::max<Tick>(0, max_tick));
        }
    }
    if (last_playhead_tick_ >= 0) {
        return std::clamp<Tick>(last_playhead_tick_, 0, std::max<Tick>(0, max_tick));
    }
    return 0;
}

QMenu* EventListWidget::createInsertMenu(QWidget* parent, bool start_inline_edit) {
    auto* menu = new QuickInsertMenu(parent);
    menu->setObjectName(QStringLiteral("eventQuickInsertMenu"));
    menu->act_note = menu->addAction(QStringLiteral("N  —  Note"));
    menu->act_cc = menu->addAction(QStringLiteral("C  —  Control Change (CC)"));
    menu->act_pb = menu->addAction(QStringLiteral("P  —  Pitch Bend"));
    menu->act_bpc = menu->addAction(QStringLiteral("B  —  Bank + Program Change (0..127)"));

    connect(menu->act_note, &QAction::triggered, this, [this, start_inline_edit] {
        insertEventOfKind(InsertNote, start_inline_edit);
    });
    connect(menu->act_cc, &QAction::triggered, this, [this, start_inline_edit] {
        insertEventOfKind(InsertCC, start_inline_edit);
    });
    connect(menu->act_pb, &QAction::triggered, this, [this, start_inline_edit] {
        insertEventOfKind(InsertPitchBend, start_inline_edit);
    });
    connect(menu->act_bpc, &QAction::triggered, this, [this, start_inline_edit] {
        insertEventOfKind(InsertBankProgram, start_inline_edit);
    });
    return menu;
}

void EventListWidget::showInsertPopup() {
    if (!currentBlock()) {
        return;
    }
    QPointer<QMenu> menu(createInsertMenu(this, true));
    QPoint pos;
    if (table_ && table_->currentRow() >= 0) {
        const QRect cell_r = table_->visualRect(table_->model()->index(table_->currentRow(), ColKind));
        pos = table_->viewport()->mapToGlobal(cell_r.bottomLeft());
    } else if (insert_btn_) {
        pos = insert_btn_->mapToGlobal(QPoint(0, insert_btn_->height()));
    } else {
        pos = mapToGlobal(QPoint(16, 28));
    }
    menu->exec(pos);
    if (menu) {
        menu->deleteLater();
    }
}

bool EventListWidget::insertEventOfKind(InsertKind kind, bool start_inline_edit) {
    auto* blk = currentBlock();
    if (!blk) return false;

    const Tick tick = defaultInsertTick();
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    QString desc;
    RowKind target_kind = RowKind::Note;
    int target_col = ColData1;

    if (kind == InsertNote) {
        const uint8_t pitch = (blk->default_channel == 9) ? 36 : 60;
        after.addNote(tick, kPPQ / 2, pitch, 100);
        desc = QStringLiteral("Insert Note (Event List)");
        target_kind = RowKind::Note;
        target_col = ColData1;
        emit previewNoteRequested(blk->default_channel, pitch, 100);
    } else if (kind == InsertCC) {
        after.setCCEvent(tick, 1, 64);
        desc = QStringLiteral("Insert CC (Event List)");
        target_kind = RowKind::CC;
        target_col = ColData1;
    } else if (kind == InsertPitchBend) {
        after.setPitchBendEvent(tick, 0);
        desc = QStringLiteral("Insert Pitch Bend (Event List)");
        target_kind = RowKind::PitchBend;
        target_col = ColData2;
    } else {
        after.setBankProgramEvent(tick, 0, 0, 0);
        desc = QStringLiteral("Insert Bank+PC (Event List)");
        target_kind = RowKind::BankProgram;
        target_col = ColData1;
    }

    commitEdit(std::move(before), after, desc);
    refreshFromBlock();

    if (table_) {
        for (int r = static_cast<int>(rows_.size()) - 1; r >= 0; --r) {
            if (rows_[static_cast<size_t>(r)].tick == tick &&
                rows_[static_cast<size_t>(r)].kind == target_kind) {
                table_->setCurrentCell(r, target_col);
                if (auto* it = table_->item(r, target_col)) {
                    table_->scrollToItem(it);
                    if (start_inline_edit && (it->flags() & Qt::ItemIsEditable)) {
                        table_->setFocus(Qt::OtherFocusReason);
                        table_->editItem(it);
                    }
                }
                break;
            }
        }
    }
    return true;
}

int EventListWidget::lockedEventCount() const noexcept {
    return static_cast<int>(locked_note_ids_.size() + locked_cc_indices_.size() +
                            locked_pb_indices_.size() + locked_bpc_indices_.size());
}

bool EventListWidget::isRowLocked(const EventRow& er) const noexcept {
    if (er.kind == RowKind::Note) {
        return std::find(locked_note_ids_.begin(), locked_note_ids_.end(), er.note_id) !=
               locked_note_ids_.end();
    }
    if (er.kind == RowKind::CC) {
        return std::find(locked_cc_indices_.begin(), locked_cc_indices_.end(), er.vec_index) !=
               locked_cc_indices_.end();
    }
    if (er.kind == RowKind::PitchBend) {
        return std::find(locked_pb_indices_.begin(), locked_pb_indices_.end(), er.vec_index) !=
               locked_pb_indices_.end();
    }
    if (er.kind == RowKind::BankProgram) {
        return std::find(locked_bpc_indices_.begin(), locked_bpc_indices_.end(), er.vec_index) !=
               locked_bpc_indices_.end();
    }
    return false;
}

std::vector<int> EventListWidget::selectedRows() const {
    std::vector<int> out;
    if (!table_) {
        return out;
    }
    for (const auto& range : table_->selectedRanges()) {
        for (int r = range.topRow(); r <= range.bottomRow(); ++r) {
            if (r >= 0 && r < static_cast<int>(rows_.size())) {
                out.push_back(r);
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    if (out.empty()) {
        const int cur = table_->currentRow();
        if (cur >= 0 && cur < static_cast<int>(rows_.size())) {
            out.push_back(cur);
        }
    }
    return out;
}

void EventListWidget::selectRowRange(int start_row, int end_row) {
    if (!table_ || rows_.empty()) {
        return;
    }
    const int max_r = static_cast<int>(rows_.size()) - 1;
    const int lo = std::clamp(std::min(start_row, end_row), 0, max_r);
    const int hi = std::clamp(std::max(start_row, end_row), 0, max_r);
    table_->clearSelection();
    table_->setRangeSelected(QTableWidgetSelectionRange(lo, 0, hi, ColCount - 1), true);
    table_->setCurrentCell(hi, std::clamp(table_->currentColumn(), 0, ColCount - 1),
                           QItemSelectionModel::NoUpdate);
}

bool EventListWidget::enterLockedTransformMode() {
    auto* blk = currentBlock();
    if (!blk || !table_) {
        return false;
    }
    locked_note_ids_.clear();
    locked_cc_indices_.clear();
    locked_pb_indices_.clear();
    locked_bpc_indices_.clear();
    for (int r : selectedRows()) {
        if (r < 0 || r >= static_cast<int>(rows_.size())) continue;
        const auto& er = rows_[static_cast<size_t>(r)];
        if (er.kind == RowKind::Note && er.note_id != 0) {
            if (std::find(locked_note_ids_.begin(), locked_note_ids_.end(), er.note_id) == locked_note_ids_.end()) {
                locked_note_ids_.push_back(er.note_id);
            }
        } else if (er.kind == RowKind::CC && er.vec_index < blk->ccEvents().size()) {
            locked_cc_indices_.push_back(er.vec_index);
        } else if (er.kind == RowKind::PitchBend && er.vec_index < blk->pitchBendEvents().size()) {
            locked_pb_indices_.push_back(er.vec_index);
        } else if (er.kind == RowKind::BankProgram && er.vec_index < blk->bankProgramEvents().size()) {
            locked_bpc_indices_.push_back(er.vec_index);
        }
    }
    if (lockedEventCount() == 0) {
        return false;
    }
    lock_before_ = *blk;
    lock_dirty_ = false;
    lock_mode_ = true;
    refreshFromBlock();
    return true;
}

void EventListWidget::commitLockedTransform() {
    if (!lock_mode_) {
        return;
    }
    const bool dirty = lock_dirty_;
    lock_mode_ = false;
    lock_dirty_ = false;
    locked_note_ids_.clear();
    locked_cc_indices_.clear();
    locked_pb_indices_.clear();
    locked_bpc_indices_.clear();
    if (auto* blk = currentBlock(); blk && dirty) {
        std::stable_sort(blk->ccEventsMutable().begin(), blk->ccEventsMutable().end(),
                         [](const auto& a, const auto& b) {
                             return a.tick < b.tick;
                         });
        std::stable_sort(blk->pitchBendEventsMutable().begin(), blk->pitchBendEventsMutable().end(),
                         [](const auto& a, const auto& b) {
                             return a.tick < b.tick;
                         });
        std::stable_sort(blk->bankProgramEventsMutable().begin(), blk->bankProgramEventsMutable().end(),
                         [](const auto& a, const auto& b) {
                             return a.tick < b.tick;
                         });
        const MidiBlock after = *blk;
        commitEdit(std::move(lock_before_), after, QStringLiteral("Edit Selected Events (Event List)"));
    }
    refreshFromBlock();
}

void EventListWidget::cancelLockedTransform() {
    if (!lock_mode_) {
        return;
    }
    const bool dirty = lock_dirty_;
    lock_mode_ = false;
    lock_dirty_ = false;
    locked_note_ids_.clear();
    locked_cc_indices_.clear();
    locked_pb_indices_.clear();
    locked_bpc_indices_.clear();
    if (auto* blk = currentBlock(); blk && dirty) {
        *blk = std::move(lock_before_);
    }
    refreshFromBlock();
}

bool EventListWidget::deleteSelectedEvents() {
    auto* blk = currentBlock();
    if (!blk || !table_) return false;
    const auto sel = selectedRows();
    if (sel.empty()) return false;

    std::vector<uint64_t> note_ids;
    std::vector<size_t> cc_idx;
    std::vector<size_t> pb_idx;
    std::vector<size_t> bpc_idx;
    for (int r : sel) {
        if (r < 0 || r >= static_cast<int>(rows_.size())) continue;
        const auto& er = rows_[static_cast<size_t>(r)];
        if (er.kind == RowKind::Note && er.note_id != 0) {
            note_ids.push_back(er.note_id);
        } else if (er.kind == RowKind::CC) {
            cc_idx.push_back(er.vec_index);
        } else if (er.kind == RowKind::PitchBend) {
            pb_idx.push_back(er.vec_index);
        } else if (er.kind == RowKind::BankProgram) {
            bpc_idx.push_back(er.vec_index);
        }
    }
    const size_t total = note_ids.size() + cc_idx.size() + pb_idx.size() + bpc_idx.size();
    if (total == 0) return false;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    for (uint64_t id : note_ids) {
        after.removeNote(id);
    }
    std::sort(cc_idx.rbegin(), cc_idx.rend());
    for (size_t i : cc_idx) {
        if (i < after.ccEventsMutable().size()) {
            after.ccEventsMutable().erase(after.ccEventsMutable().begin() + static_cast<ptrdiff_t>(i));
        }
    }
    std::sort(pb_idx.rbegin(), pb_idx.rend());
    for (size_t i : pb_idx) {
        if (i < after.pitchBendEventsMutable().size()) {
            after.pitchBendEventsMutable().erase(after.pitchBendEventsMutable().begin() + static_cast<ptrdiff_t>(i));
        }
    }
    std::sort(bpc_idx.rbegin(), bpc_idx.rend());
    for (size_t i : bpc_idx) {
        if (i < after.bankProgramEventsMutable().size()) {
            after.bankProgramEventsMutable().erase(after.bankProgramEventsMutable().begin() + static_cast<ptrdiff_t>(i));
        }
    }

    QString desc;
    if (total > 1) {
        desc = QStringLiteral("Delete Selected Events (Event List)");
    } else if (!bpc_idx.empty()) {
        desc = QStringLiteral("Delete Bank+PC (Event List)");
    } else if (!note_ids.empty()) {
        desc = QStringLiteral("Delete Note (Event List)");
    } else if (!cc_idx.empty()) {
        desc = QStringLiteral("Delete CC (Event List)");
    } else {
        desc = QStringLiteral("Delete Pitch Bend (Event List)");
    }
    commitEdit(std::move(before), after, desc);
    refreshFromBlock();
    return true;
}

bool EventListWidget::deleteSelectedEvent() {
    return deleteSelectedEvents();
}

bool EventListWidget::handleKeyInput(int qt_key, Qt::KeyboardModifiers mods) {
    auto* blk = currentBlock();
    const bool keypad = (mods & Qt::KeypadModifier) != 0;
    const bool shift = (mods & Qt::ShiftModifier) != 0;
    const bool is_del = (qt_key == Qt::Key_Delete) || (qt_key == Qt::Key_Backspace) ||
                        (keypad && qt_key == Qt::Key_Period);
    const bool is_ins = (qt_key == Qt::Key_Insert) || (keypad && qt_key == Qt::Key_0);
    const bool is_enter = (qt_key == Qt::Key_Return || qt_key == Qt::Key_Enter);
    const bool is_up = (qt_key == Qt::Key_Up) || (keypad && qt_key == Qt::Key_8);
    const bool is_dn = (qt_key == Qt::Key_Down) || (keypad && qt_key == Qt::Key_2);
    const bool is_lt = (qt_key == Qt::Key_Left) || (keypad && qt_key == Qt::Key_4);
    const bool is_rt = (qt_key == Qt::Key_Right) || (keypad && qt_key == Qt::Key_6);
    const bool is_oct_up = (qt_key == Qt::Key_PageUp) || (keypad && qt_key == Qt::Key_9);
    const bool is_oct_dn = (qt_key == Qt::Key_PageDown) || (keypad && qt_key == Qt::Key_3);
    const bool is_plus = (qt_key == Qt::Key_Plus) || (qt_key == Qt::Key_Equal);
    const bool is_minus = (qt_key == Qt::Key_Minus);

    if (lock_mode_) {
        if (!blk) {
            cancelLockedTransform();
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
            for (uint64_t id : locked_note_ids_) {
                blk->removeNote(id);
            }
            auto cc_idx = locked_cc_indices_;
            std::sort(cc_idx.rbegin(), cc_idx.rend());
            for (size_t i : cc_idx) {
                if (i < blk->ccEventsMutable().size()) {
                    blk->ccEventsMutable().erase(blk->ccEventsMutable().begin() + static_cast<ptrdiff_t>(i));
                }
            }
            auto pb_idx = locked_pb_indices_;
            std::sort(pb_idx.rbegin(), pb_idx.rend());
            for (size_t i : pb_idx) {
                if (i < blk->pitchBendEventsMutable().size()) {
                    blk->pitchBendEventsMutable().erase(blk->pitchBendEventsMutable().begin() + static_cast<ptrdiff_t>(i));
                }
            }
            auto bpc_idx = locked_bpc_indices_;
            std::sort(bpc_idx.rbegin(), bpc_idx.rend());
            for (size_t i : bpc_idx) {
                if (i < blk->bankProgramEventsMutable().size()) {
                    blk->bankProgramEventsMutable().erase(blk->bankProgramEventsMutable().begin() + static_cast<ptrdiff_t>(i));
                }
            }
            MidiBlock before = std::move(lock_before_);
            const MidiBlock after = *blk;
            lock_mode_ = false;
            lock_dirty_ = false;
            locked_note_ids_.clear();
            locked_cc_indices_.clear();
            locked_pb_indices_.clear();
            locked_bpc_indices_.clear();
            commitEdit(std::move(before), after, QStringLiteral("Delete Selected Events (Event List)"));
            refreshFromBlock();
            return true;
        }
        if (is_up || is_dn) {
            const Tick step = shift ? 10 : (kPPQ / 4);
            const Tick req = is_dn ? step : -step;
            Tick min_t = std::numeric_limits<Tick>::max();
            Tick max_t = 0;
            for (uint64_t id : locked_note_ids_) {
                if (const auto* n = blk->findNote(id)) {
                    min_t = std::min(min_t, n->start_tick);
                    max_t = std::max(max_t, n->start_tick);
                }
            }
            for (size_t i : locked_cc_indices_) {
                if (i < blk->ccEvents().size()) {
                    min_t = std::min(min_t, blk->ccEvents()[i].tick);
                    max_t = std::max(max_t, blk->ccEvents()[i].tick);
                }
            }
            for (size_t i : locked_pb_indices_) {
                if (i < blk->pitchBendEvents().size()) {
                    min_t = std::min(min_t, blk->pitchBendEvents()[i].tick);
                    max_t = std::max(max_t, blk->pitchBendEvents()[i].tick);
                }
            }
            for (size_t i : locked_bpc_indices_) {
                if (i < blk->bankProgramEvents().size()) {
                    min_t = std::min(min_t, blk->bankProgramEvents()[i].tick);
                    max_t = std::max(max_t, blk->bankProgramEvents()[i].tick);
                }
            }
            if (min_t == std::numeric_limits<Tick>::max()) {
                return true;
            }
            const Tick len = (blk->length_ticks > 0) ? blk->length_ticks : (max_t + step + 1);
            const Tick max_allowed = std::max<Tick>(0, len - 1);
            const Tick delta = (req > 0)
                                   ? std::min<Tick>(req, std::max<Tick>(0, max_allowed - max_t))
                                   : std::max<Tick>(req, -min_t);
            if (delta != 0) {
                for (uint64_t id : locked_note_ids_) {
                    if (auto* n = blk->findNote(id)) {
                        n->start_tick = std::max<Tick>(0, n->start_tick + delta);
                        if (blk->length_ticks > 0 && n->start_tick + n->duration_tick > blk->length_ticks) {
                            n->duration_tick = std::max<Tick>(1, blk->length_ticks - n->start_tick);
                        }
                    }
                }
                for (size_t i : locked_cc_indices_) {
                    if (i < blk->ccEventsMutable().size()) {
                        blk->ccEventsMutable()[i].tick = std::max<Tick>(0, blk->ccEventsMutable()[i].tick + delta);
                    }
                }
                for (size_t i : locked_pb_indices_) {
                    if (i < blk->pitchBendEventsMutable().size()) {
                        blk->pitchBendEventsMutable()[i].tick = std::max<Tick>(0, blk->pitchBendEventsMutable()[i].tick + delta);
                    }
                }
                for (size_t i : locked_bpc_indices_) {
                    if (i < blk->bankProgramEventsMutable().size()) {
                        blk->bankProgramEventsMutable()[i].tick = std::max<Tick>(0, blk->bankProgramEventsMutable()[i].tick + delta);
                    }
                }
                lock_dirty_ = true;
                refreshFromBlock();
            }
            return true;
        }
        if (is_oct_up || is_oct_dn || ((is_lt || is_rt) && !locked_note_ids_.empty())) {
            if (!locked_note_ids_.empty()) {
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
                    lock_dirty_ = true;
                    if (const auto* lead = blk->findNote(locked_note_ids_.front())) {
                        emit previewNoteRequested(blk->default_channel, lead->pitch, lead->velocity);
                    }
                    refreshFromBlock();
                }
            }
            return true;
        }
        if (is_plus || is_minus || is_lt || is_rt) {
            const int dir = (is_plus || is_rt) ? 1 : -1;
            const int v_step = shift ? 1 : 8;
            const int pb_step = shift ? 64 : 512;
            bool changed = false;
            if (is_plus || is_minus) {
                for (uint64_t id : locked_note_ids_) {
                    if (auto* n = blk->findNote(id)) {
                        const int nv = std::clamp(static_cast<int>(n->velocity) + dir * v_step, 1, 127);
                        if (nv != n->velocity) {
                            n->velocity = static_cast<uint8_t>(nv);
                            changed = true;
                        }
                    }
                }
            }
            for (size_t i : locked_cc_indices_) {
                if (i < blk->ccEventsMutable().size()) {
                    auto& cc = blk->ccEventsMutable()[i];
                    const int nv = std::clamp(static_cast<int>(cc.value) + dir * v_step, 0, 127);
                    if (nv != cc.value) {
                        cc.value = static_cast<uint8_t>(nv);
                        changed = true;
                    }
                }
            }
            for (size_t i : locked_pb_indices_) {
                if (i < blk->pitchBendEventsMutable().size()) {
                    auto& pb = blk->pitchBendEventsMutable()[i];
                    const int nv = std::clamp(static_cast<int>(pb.value) + dir * pb_step, -8192, 8191);
                    if (nv != pb.value) {
                        pb.value = static_cast<int16_t>(nv);
                        changed = true;
                    }
                }
            }
            if (changed) {
                lock_dirty_ = true;
                refreshFromBlock();
            }
            return true;
        }
        return false;
    }

    if (is_ins) {
        showInsertPopup();
        return true;
    }
    if (is_del) {
        deleteSelectedEvents();
        return true;
    }
    if (qt_key == Qt::Key_Escape) {
        if (selectedRows().size() > 1 && table_) {
            const int cur = std::clamp(table_->currentRow(), 0, std::max(0, static_cast<int>(rows_.size()) - 1));
            const int col = std::clamp(table_->currentColumn(), 0, ColCount - 1);
            table_->clearSelection();
            table_->setCurrentCell(cur, col);
            return true;
        }
        return false;
    }
    const bool is_home = (qt_key == Qt::Key_Home) || (keypad && qt_key == Qt::Key_7);
    const bool is_end = (qt_key == Qt::Key_End) || (keypad && qt_key == Qt::Key_1);
    if ((is_home || is_end) && table_ && !rows_.empty()) {
        const int target_row = is_home ? 0 : (static_cast<int>(rows_.size()) - 1);
        const int col = std::clamp(table_->currentColumn(), 0, ColCount - 1);
        if (shift) {
            selectRowRange(std::max(0, table_->currentRow()), target_row);
        } else {
            table_->clearSelection();
            table_->setCurrentCell(target_row, col);
        }
        if (auto* it = table_->item(target_row, col)) {
            table_->scrollToItem(it);
        }
        return true;
    }
    if (is_enter) {
        if (selectedRows().size() > 1 || shift) {
            enterLockedTransformMode();
            return true;
        }
        if (table_) {
            if (auto* it = table_->currentItem(); it && (it->flags() & Qt::ItemIsEditable)) {
                table_->editItem(it);
                return true;
            }
        }
        return false;
    }
    return false;
}

bool EventListWidget::thinControllers() {
    auto* blk = currentBlock();
    if (!blk) return false;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    const size_t cc_before = after.ccEvents().size();
    const size_t pb_before = after.pitchBendEvents().size();

    std::vector<uint8_t> cc_nums;
    for (const auto& cc : after.ccEvents()) {
        if (std::find(cc_nums.begin(), cc_nums.end(), cc.cc_number) == cc_nums.end()) {
            cc_nums.push_back(cc.cc_number);
        }
    }
    for (uint8_t num : cc_nums) {
        after.thinCC(num);
    }
    after.thinPitchBend();

    if (after.ccEvents().size() == cc_before && after.pitchBendEvents().size() == pb_before) {
        return false;
    }
    commitEdit(std::move(before), after, QStringLiteral("Thin CC/PB (Event List)"));
    refreshFromBlock();
    return true;
}

std::optional<MatrixBindingEntry> EventListWidget::primaryFxBindingForRow(int row) const {
    const auto* blk = currentBlock();
    if (!blk || row < 0 || row >= static_cast<int>(rows_.size())) {
        return std::nullopt;
    }
    const auto& er = rows_[static_cast<size_t>(row)];
    if (er.kind != RowKind::CC || er.vec_index >= blk->ccEvents().size()) {
        return std::nullopt;
    }
    const uint8_t cc_num = blk->ccEvents()[er.vec_index].cc_number;
    const auto matrix = blk->processors().collectCcMatrix(true);
    for (const auto& e : matrix) {
        if (e.binding.cc_number == cc_num) {
            return e;
        }
    }
    return std::nullopt;
}

int EventListWidget::ccValueForRow(int row) const noexcept {
    const auto* blk = currentBlock();
    if (!blk || row < 0 || row >= static_cast<int>(rows_.size())) {
        return -1;
    }
    const auto& er = rows_[static_cast<size_t>(row)];
    if (er.kind != RowKind::CC || er.vec_index >= blk->ccEvents().size()) {
        return -1;
    }
    return static_cast<int>(blk->ccEvents()[er.vec_index].value);
}

bool EventListWidget::setFxParamValueProgrammatic(int row, double target_param_value) {
    auto* blk = currentBlock();
    if (!blk || row < 0 || row >= static_cast<int>(rows_.size())) {
        return false;
    }
    const auto& er = rows_[static_cast<size_t>(row)];
    if (er.kind != RowKind::CC || er.vec_index >= blk->ccEvents().size()) {
        return false;
    }
    const auto entry_opt = primaryFxBindingForRow(row);
    if (!entry_opt.has_value()) {
        return false;
    }
    const uint8_t new_cc_val =
        inverseCcBindingValue(entry_opt->spec, entry_opt->binding, target_param_value);
    if (blk->ccEvents()[er.vec_index].value == new_cc_val) {
        refreshFromBlock();
        return true;
    }

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    after.ccEventsMutable()[er.vec_index].value = new_cc_val;
    commitEdit(std::move(before), after,
               QStringLiteral("Edit FX Param CC%1").arg(after.ccEvents()[er.vec_index].cc_number));
    refreshFromBlock();
    return true;
}

void EventListWidget::onItemChanged(QTableWidgetItem* item) {
    if (updating_ || !item) return;
    const int c = item->column();
    if (c == ColFxParam) return;
    auto* blk = currentBlock();
    if (!blk) return;

    const int r = item->row();
    if (r < 0 || r >= static_cast<int>(rows_.size())) return;
    const auto& er = rows_[static_cast<size_t>(r)];
    if (er.kind == RowKind::AlgNote) return;

    const QString text = item->text().trimmed();
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    bool changed = false;

    if (er.kind == RowKind::BankProgram) {
        if (er.vec_index >= after.bankProgramEvents().size()) return;
        auto& bpc = after.bankProgramEventsMutable()[er.vec_index];
        if (c == ColTime) {
            Tick t = 0;
            if (parseTimeText(text, t)) {
                const Tick max_t = (after.length_ticks > 0) ? (after.length_ticks - 1) : t;
                bpc.tick = std::clamp<Tick>(t, 0, std::max<Tick>(0, max_t));
                std::stable_sort(after.bankProgramEventsMutable().begin(),
                                 after.bankProgramEventsMutable().end(),
                                 [](const BankProgramEvent& a, const BankProgramEvent& b) {
                                     return a.tick < b.tick;
                                 });
                changed = true;
            }
        } else if (c == ColData1) {
            int16_t msb = bpc.bank_msb;
            int16_t lsb = bpc.bank_lsb;
            if (parseBankText(text, msb, lsb)) {
                bpc.bank_msb = msb;
                bpc.bank_lsb = lsb;
                changed = true;
            }
        } else if (c == ColData2) {
            bool ok = false;
            const int pgm = text.toInt(&ok);
            if (ok) {
                bpc.program = static_cast<uint8_t>(std::clamp(pgm, 0, 127));
                changed = true;
            }
        }
    } else if (er.kind == RowKind::Note) {
        auto* n = after.findNote(er.note_id);
        if (!n) return;
        if (c == ColTime) {
            Tick t = 0;
            if (parseTimeText(text, t)) {
                const Tick max_t = (after.length_ticks > 0) ? (after.length_ticks - 1) : t;
                n->start_tick = std::clamp<Tick>(t, 0, std::max<Tick>(0, max_t));
                after.sortNotes();
                changed = true;
            }
        } else if (c == ColData1) {
            uint8_t p = n->pitch;
            if (parsePitchText(text, p)) {
                n->pitch = p;
                changed = true;
                emit previewNoteRequested(after.default_channel, p, n->velocity);
            }
        } else if (c == ColData2) {
            bool ok = false;
            const int v = text.toInt(&ok);
            if (ok) {
                n->velocity = static_cast<uint8_t>(std::clamp(v, 1, 127));
                changed = true;
            }
        } else if (c == ColDur) {
            bool ok = false;
            const qlonglong d = text.toLongLong(&ok);
            if (ok) {
                n->duration_tick = std::max<Tick>(1, static_cast<Tick>(d));
                changed = true;
            }
        }
    } else if (er.kind == RowKind::CC) {
        if (er.vec_index >= after.ccEvents().size()) return;
        auto& cc = after.ccEventsMutable()[er.vec_index];
        if (c == ColTime) {
            Tick t = 0;
            if (parseTimeText(text, t)) {
                const Tick max_t = (after.length_ticks > 0) ? (after.length_ticks - 1) : t;
                cc.tick = std::clamp<Tick>(t, 0, std::max<Tick>(0, max_t));
                std::stable_sort(after.ccEventsMutable().begin(), after.ccEventsMutable().end(),
                                 [](const CCEvent& a, const CCEvent& b) {
                                     if (a.tick != b.tick) return a.tick < b.tick;
                                     return a.cc_number < b.cc_number;
                                 });
                changed = true;
            }
        } else if (c == ColData1) {
            uint8_t num = cc.cc_number;
            if (parseCcNumber(text, num)) {
                cc.cc_number = num;
                changed = true;
            }
        } else if (c == ColData2) {
            bool ok = false;
            const int v = text.toInt(&ok);
            if (ok) {
                cc.value = static_cast<uint8_t>(std::clamp(v, 0, 127));
                changed = true;
            }
        }
    } else if (er.kind == RowKind::PitchBend) {
        if (er.vec_index >= after.pitchBendEvents().size()) return;
        auto& pb = after.pitchBendEventsMutable()[er.vec_index];
        if (c == ColTime) {
            Tick t = 0;
            if (parseTimeText(text, t)) {
                const Tick max_t = (after.length_ticks > 0) ? (after.length_ticks - 1) : t;
                pb.tick = std::clamp<Tick>(t, 0, std::max<Tick>(0, max_t));
                std::stable_sort(after.pitchBendEventsMutable().begin(), after.pitchBendEventsMutable().end(),
                                 [](const PitchBendEvent& a, const PitchBendEvent& b) {
                                     return a.tick < b.tick;
                                 });
                changed = true;
            }
        } else if (c == ColData2) {
            bool ok = false;
            const int v = text.toInt(&ok);
            if (ok) {
                pb.value = static_cast<int16_t>(std::clamp(v, -8192, 8191));
                changed = true;
            }
        }
    }

    if (changed) {
        commitEdit(std::move(before), after, QStringLiteral("Edit Event (Event List)"));
    }
    refreshFromBlock();
}

bool EventListWidget::eventFilter(QObject* watched, QEvent* event) {
    if ((watched == table_ || (table_ && watched == table_->viewport())) &&
        event->type() == QEvent::Wheel) {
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
    if (watched == table_ && event->type() == QEvent::FocusOut) {
        if (lock_mode_) {
            QWidget* fw = QApplication::focusWidget();
            if (!fw || !table_->isAncestorOf(fw)) {
                commitLockedTransform();
            }
        }
    }
    if (watched == table_ && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        QWidget* fw = QApplication::focusWidget();
        const bool editing = (fw && table_->viewport()->isAncestorOf(fw));
        if (!editing) {
            auto* ke = static_cast<QKeyEvent*>(event);
            const int k = ke->key();
            const bool keypad = (ke->modifiers() & Qt::KeypadModifier) != 0;
            const bool is_del = (k == Qt::Key_Delete) || (k == Qt::Key_Backspace) ||
                                (keypad && k == Qt::Key_Period);
            const bool is_ins = (k == Qt::Key_Insert) || (keypad && k == Qt::Key_0);
            const bool is_enter = (k == Qt::Key_Return || k == Qt::Key_Enter);
            const bool ctrl = (ke->modifiers() & Qt::ControlModifier) != 0;
            const bool alt = (ke->modifiers() & Qt::AltModifier) != 0;
            const bool is_nav_edge =
                !ctrl && !alt &&
                (k == Qt::Key_Home || k == Qt::Key_End ||
                 (keypad && (k == Qt::Key_7 || k == Qt::Key_1)));
            const bool is_lock_key =
                lock_mode_ &&
                (k == Qt::Key_Escape || k == Qt::Key_Up || k == Qt::Key_Down ||
                 k == Qt::Key_Left || k == Qt::Key_Right ||
                 k == Qt::Key_PageUp || k == Qt::Key_PageDown ||
                 k == Qt::Key_Plus || k == Qt::Key_Equal || k == Qt::Key_Minus ||
                 (keypad && (k == Qt::Key_2 || k == Qt::Key_3 || k == Qt::Key_4 ||
                             k == Qt::Key_6 || k == Qt::Key_8 || k == Qt::Key_9)));

            if (event->type() == QEvent::ShortcutOverride) {
                if (is_del || is_ins || is_enter || is_nav_edge || is_lock_key) {
                    ke->accept();
                    return true;
                }
                return false;
            }

            if (handleKeyInput(k, ke->modifiers())) {
                ke->accept();
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

}  // namespace midiseq::gui
