#include "TrackMatrixWidget.hpp"

#include "midiseq/MidiProcessor.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScrollBar>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <vector>

namespace midiseq::gui {

namespace {

enum TrackColumn {
    ColIndex = 0,
    ColAct,
    ColName,
    ColMute,
    ColSolo,
    ColArm,
    ColChannel,
    ColTranspose,
    ColCount
};

constexpr int kRowHeight = 24;

}  // namespace

TrackMatrixWidget::TrackMatrixWidget(Song& song, QWidget* parent)
    : QWidget(parent), song_(song) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(4);

    // Compact action strip above Track/Matrix splitter
    auto* bar = new QHBoxLayout();
    auto* add_step_btn = new QPushButton(QStringLiteral("+ Step"), this);
    auto* rem_step_btn = new QPushButton(QStringLiteral("- Step"), this);
    auto* new_blk_btn = new QPushButton(QStringLiteral("+ New Block"), this);
    auto* clone_btn = new QPushButton(QStringLiteral("Clone Unique"), this);
    auto* bake_btn = new QPushButton(QStringLiteral("Bake Block"), this);
    auto* clear_btn = new QPushButton(QStringLiteral("Clear Cell"), this);
    auto* pr_btn = new QPushButton(QStringLiteral("Piano Roll"), this);
    auto* trk_btn = new QPushButton(QStringLiteral("Tracker"), this);

    bar->addWidget(add_step_btn);
    bar->addWidget(rem_step_btn);
    bar->addSpacing(8);
    bar->addWidget(new_blk_btn);
    bar->addWidget(clone_btn);
    bar->addWidget(bake_btn);
    bar->addWidget(clear_btn);
    bar->addSpacing(10);
    bar->addWidget(pr_btn);
    bar->addWidget(trk_btn);
    bar->addStretch(1);
    root->addLayout(bar);

    connect(add_step_btn, &QPushButton::clicked, this, &TrackMatrixWidget::addStep);
    connect(rem_step_btn, &QPushButton::clicked, this, &TrackMatrixWidget::removeSelectedStep);
    connect(new_blk_btn, &QPushButton::clicked, this, [this] { createNewBlockForSelectedCell(); });
    connect(clone_btn, &QPushButton::clicked, this, [this] { cloneSelectedCellUnique(); });
    connect(bake_btn, &QPushButton::clicked, this, [this] { bakeSelectedCell(); });
    connect(clear_btn, &QPushButton::clicked, this, &TrackMatrixWidget::clearSelectedCell);
    connect(pr_btn, &QPushButton::clicked, this, [this] {
        emit openPianoRollRequested(selected_step_, selected_channel_, selectedBlockId());
    });
    connect(trk_btn, &QPushButton::clicked, this, [this] {
        emit openTrackerRequested(selected_step_, selected_channel_, selectedBlockId());
    });

    splitter_ = new QSplitter(Qt::Horizontal, this);
    root->addWidget(splitter_, 1);

    // Left: Cakewalk Pro Audio 9 Track Pane
    track_table_ = new QTableWidget(kNumChannels, ColCount, splitter_);
    track_table_->setHorizontalHeaderLabels({
        QStringLiteral("#"),
        QStringLiteral("Act"),
        QStringLiteral("Name"),
        QStringLiteral("M"),
        QStringLiteral("S"),
        QStringLiteral("R"),
        QStringLiteral("Ch"),
        QStringLiteral("Key+"),
    });
    track_table_->verticalHeader()->setVisible(false);
    track_table_->verticalHeader()->setDefaultSectionSize(kRowHeight);
    track_table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    track_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    track_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    track_table_->setAlternatingRowColors(true);
    track_table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    track_table_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);

    track_table_->setColumnWidth(ColIndex, 28);
    track_table_->setColumnWidth(ColAct, 28);
    track_table_->setColumnWidth(ColName, 145);
    track_table_->setColumnWidth(ColMute, 28);
    track_table_->setColumnWidth(ColSolo, 28);
    track_table_->setColumnWidth(ColArm, 28);
    track_table_->setColumnWidth(ColChannel, 32);
    track_table_->setColumnWidth(ColTranspose, 42);

    // Right: Horizontal Tracker Song Pattern Matrix
    matrix_table_ = new QTableWidget(kNumChannels, 0, splitter_);
    matrix_table_->verticalHeader()->setVisible(false);
    matrix_table_->verticalHeader()->setDefaultSectionSize(kRowHeight);
    matrix_table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    matrix_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    matrix_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    matrix_table_->setContextMenuPolicy(Qt::CustomContextMenu);
    matrix_table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    matrix_table_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    matrix_table_->horizontalHeader()->setDefaultSectionSize(116);
    matrix_table_->horizontalHeader()->setMinimumSectionSize(84);

    // Match header heights visually and synchronize vertical scrollbars
    track_table_->horizontalHeader()->setFixedHeight(28);
    matrix_table_->horizontalHeader()->setFixedHeight(28);
    connect(track_table_->verticalScrollBar(), &QScrollBar::valueChanged,
            matrix_table_->verticalScrollBar(), &QScrollBar::setValue);
    connect(matrix_table_->verticalScrollBar(), &QScrollBar::valueChanged,
            track_table_->verticalScrollBar(), &QScrollBar::setValue);

    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setSizes({370, 560});

    connect(track_table_, &QTableWidget::itemChanged,
            this, &TrackMatrixWidget::onTrackItemChanged);
    connect(matrix_table_, &QTableWidget::currentCellChanged,
            this, &TrackMatrixWidget::onMatrixCurrentCellChanged);
    connect(matrix_table_, &QTableWidget::cellDoubleClicked,
            this, &TrackMatrixWidget::onMatrixCellDoubleClicked);
    connect(matrix_table_, &QWidget::customContextMenuRequested,
            this, &TrackMatrixWidget::onMatrixContextMenu);

    refreshAll();
}

void TrackMatrixWidget::refreshAll() {
    updating_ = true;
    populateTrackTable();
    populateMatrixTable();
    updating_ = false;

    if (!song_.steps.empty()) {
        const int clamped_step = std::clamp(selected_step_, 0, static_cast<int>(song_.steps.size()) - 1);
        const int clamped_ch = std::clamp(selected_channel_, 0, kNumChannels - 1);
        selected_step_ = clamped_step;
        selected_channel_ = clamped_ch;
        updating_ = true;
        matrix_table_->setCurrentCell(clamped_ch, clamped_step);
        track_table_->selectRow(clamped_ch);
        updating_ = false;
        emit cellSelected(selected_step_, selected_channel_, selectedBlockId());
    } else {
        emit cellSelected(-1, selected_channel_, QString());
    }
}

void TrackMatrixWidget::populateTrackTable() {
    track_table_->setRowCount(kNumChannels);
    for (int ch = 0; ch < kNumChannels; ++ch) {
        const auto& tr = song_.tracks[static_cast<size_t>(ch)];
        track_table_->setRowHeight(ch, kRowHeight);

        auto* idx_item = new QTableWidgetItem(QString::number(ch + 1));
        idx_item->setFlags(idx_item->flags() & ~Qt::ItemIsEditable);
        idx_item->setTextAlignment(Qt::AlignCenter);
        track_table_->setItem(ch, ColIndex, idx_item);

        auto* act_item = new QTableWidgetItem(QStringLiteral(""));
        act_item->setFlags(act_item->flags() & ~Qt::ItemIsEditable);
        act_item->setTextAlignment(Qt::AlignCenter);
        act_item->setBackground(QColor(46, 50, 56));
        track_table_->setItem(ch, ColAct, act_item);

        track_table_->setItem(ch, ColName, new QTableWidgetItem(QString::fromStdString(tr.name)));

        auto makeToggle = [&](int col, const QString& label, bool initial, const QString& active_color) {
            auto* btn = new QPushButton(label, track_table_);
            btn->setCheckable(true);
            btn->setChecked(initial);
            btn->setFixedSize(24, 20);
            btn->setStyleSheet(QStringLiteral(
                "QPushButton { font-weight: bold; font-size: 10px; padding: 0; }"
                "QPushButton:checked { background-color: %1; color: white; }")
                                   .arg(active_color));
            connect(btn, &QPushButton::toggled, this, [this, ch, col](bool checked) {
                if (updating_) {
                    return;
                }
                auto& t = song_.tracks[static_cast<size_t>(ch)];
                if (col == ColMute) {
                    t.mute = checked;
                    emit trackMuteToggled(ch, checked);
                } else if (col == ColSolo) {
                    t.solo = checked;
                    emit trackSoloToggled(ch, checked);
                } else if (col == ColArm) {
                    t.arm = checked;
                    emit trackArmToggled(ch, checked);
                }
            });
            track_table_->setCellWidget(ch, col, btn);
        };
        makeToggle(ColMute, QStringLiteral("M"), tr.mute, QStringLiteral("#c0392b"));
        makeToggle(ColSolo, QStringLiteral("S"), tr.solo, QStringLiteral("#d4ac0d"));
        makeToggle(ColArm, QStringLiteral("R"), tr.arm, QStringLiteral("#e74c3c"));

        auto* ch_item = new QTableWidgetItem(QString::number(tr.channel + 1));
        ch_item->setFlags(ch_item->flags() & ~Qt::ItemIsEditable);
        ch_item->setTextAlignment(Qt::AlignCenter);
        track_table_->setItem(ch, ColChannel, ch_item);

        auto* tr_item = new QTableWidgetItem(QString::number(tr.transpose));
        tr_item->setTextAlignment(Qt::AlignCenter);
        track_table_->setItem(ch, ColTranspose, tr_item);
    }
}

void TrackMatrixWidget::populateMatrixTable() {
    const int num_steps = static_cast<int>(song_.steps.size());
    matrix_table_->setColumnCount(num_steps);
    matrix_table_->setRowCount(kNumChannels);

    QStringList headers;
    headers.reserve(num_steps);
    for (int col = 0; col < num_steps; ++col) {
        const auto& step = song_.steps[static_cast<size_t>(col)];
        const int bars = std::max(1, static_cast<int>(step.length_ticks / (4 * kPPQ)));
        headers.append(QStringLiteral("%1: %2 (%3b)")
                           .arg(col, 2, 10, QLatin1Char('0'))
                           .arg(QString::fromStdString(step.label))
                           .arg(bars));
    }
    matrix_table_->setHorizontalHeaderLabels(headers);

    for (int row = 0; row < kNumChannels; ++row) {
        matrix_table_->setRowHeight(row, kRowHeight);
        for (int col = 0; col < num_steps; ++col) {
            auto* item = new QTableWidgetItem();
            item->setTextAlignment(Qt::AlignCenter);
            matrix_table_->setItem(row, col, item);
            applyMatrixCellStyle(row, col, col == last_playing_step_);
        }
    }
}

void TrackMatrixWidget::applyMatrixCellStyle(int row, int col, bool is_playing_step) {
    auto* item = matrix_table_->item(row, col);
    if (!item || col < 0 || col >= static_cast<int>(song_.steps.size()) || row < 0 || row >= kNumChannels) {
        return;
    }

    const std::string bid = song_.steps[static_cast<size_t>(col)].block_ids[static_cast<size_t>(row)];
    if (bid.empty()) {
        item->setText(QStringLiteral("---"));
        item->setForeground(QColor(135, 140, 148));
        item->setBackground(is_playing_step ? QColor(220, 244, 224) : QColor(246, 247, 249));
        item->setToolTip(QStringLiteral("Empty cell — double-click or right-click to assign a MidiBlock."));
        return;
    }

    const MidiBlock* blk = song_.findBlock(bid);
    if (!blk) {
        item->setText(QString::fromStdString(bid) + QStringLiteral(" (?)"));
        item->setForeground(QColor(180, 40, 40));
        item->setBackground(QColor(255, 224, 224));
        return;
    }

    const bool is_alg = !blk->processors().empty();
    const QString label = QString::fromStdString(bid) + (is_alg ? QStringLiteral(" [Alg]") : QString());
    item->setText(label);
    item->setForeground(QColor(20, 26, 36));
    if (is_playing_step) {
        item->setBackground(is_alg ? QColor(168, 226, 198) : QColor(202, 238, 198));
    } else {
        item->setBackground(is_alg ? QColor(202, 224, 248) : QColor(238, 228, 206));
    }

    const int bars = std::max(1, static_cast<int>(blk->length_ticks / (4 * kPPQ)));
    item->setToolTip(QStringLiteral("Block %1 — %2\nLength: %3 bar(s) | LPB: %4 | Notes: %5 | Processors: %6")
                         .arg(QString::fromStdString(blk->id))
                         .arg(QString::fromStdString(blk->name))
                         .arg(bars)
                         .arg(blk->lpb())
                         .arg(blk->notes().size())
                         .arg(blk->processors().size()));
}

void TrackMatrixWidget::updateLiveTelemetry(uint16_t active_channel_mask, int playing_step_idx) {
    if (active_channel_mask != last_active_mask_) {
        for (int ch = 0; ch < kNumChannels; ++ch) {
            const bool active = (active_channel_mask & (1u << ch)) != 0;
            const bool was_active = (last_active_mask_ & (1u << ch)) != 0;
            if (active != was_active) {
                if (auto* item = track_table_->item(ch, ColAct)) {
                    item->setBackground(active ? QColor(46, 204, 113) : QColor(46, 50, 56));
                }
            }
        }
        last_active_mask_ = active_channel_mask;
    }

    if (playing_step_idx != last_playing_step_) {
        const int old_step = last_playing_step_;
        last_playing_step_ = playing_step_idx;
        const int num_steps = matrix_table_->columnCount();
        if (old_step >= 0 && old_step < num_steps) {
            for (int row = 0; row < kNumChannels; ++row) {
                applyMatrixCellStyle(row, old_step, false);
            }
        }
        if (playing_step_idx >= 0 && playing_step_idx < num_steps) {
            for (int row = 0; row < kNumChannels; ++row) {
                applyMatrixCellStyle(row, playing_step_idx, true);
            }
        }
    }
}

QString TrackMatrixWidget::selectedBlockId() const {
    if (selected_step_ < 0 || selected_step_ >= static_cast<int>(song_.steps.size()) ||
        selected_channel_ < 0 || selected_channel_ >= kNumChannels) {
        return {};
    }
    return QString::fromStdString(song_.getCell(static_cast<size_t>(selected_step_),
                                                static_cast<uint8_t>(selected_channel_)));
}

int TrackMatrixWidget::trackRowCount() const {
    return track_table_->rowCount();
}

int TrackMatrixWidget::matrixColumnCount() const {
    return matrix_table_->columnCount();
}

void TrackMatrixWidget::selectCell(int step_idx, int channel) {
    if (step_idx < 0 || step_idx >= static_cast<int>(song_.steps.size()) ||
        channel < 0 || channel >= kNumChannels) {
        return;
    }
    selected_step_ = step_idx;
    selected_channel_ = channel;
    updating_ = true;
    matrix_table_->setCurrentCell(channel, step_idx);
    track_table_->selectRow(channel);
    updating_ = false;
    emit cellSelected(selected_step_, selected_channel_, selectedBlockId());
}

void TrackMatrixWidget::onTrackItemChanged(QTableWidgetItem* item) {
    if (updating_ || !item) {
        return;
    }
    const int ch = item->row();
    const int col = item->column();
    if (ch < 0 || ch >= kNumChannels) {
        return;
    }

    auto& tr = song_.tracks[static_cast<size_t>(ch)];
    bool ok = false;
    updating_ = true;
    switch (col) {
        case ColName:
            tr.name = item->text().toStdString();
            break;
        case ColTranspose: {
            const int val = std::clamp(item->text().toInt(&ok), -24, 24);
            if (ok) tr.transpose = static_cast<int8_t>(val);
            item->setText(QString::number(tr.transpose));
            break;
        }
        default:
            break;
    }
    updating_ = false;

    emit songStructureChanged();
}

void TrackMatrixWidget::onMatrixCurrentCellChanged(int row, int col, int, int) {
    if (updating_ || row < 0 || col < 0) {
        return;
    }
    selected_channel_ = row;
    selected_step_ = col;
    updating_ = true;
    track_table_->selectRow(row);
    updating_ = false;
    emit cellSelected(selected_step_, selected_channel_, selectedBlockId());
}

void TrackMatrixWidget::onMatrixCellDoubleClicked(int row, int col) {
    selected_channel_ = row;
    selected_step_ = col;
    showAssignDialogForCell(row, col);
}

void TrackMatrixWidget::onMatrixContextMenu(const QPoint& pos) {
    const QModelIndex idx = matrix_table_->indexAt(pos);
    if (!idx.isValid()) {
        return;
    }
    const int row = idx.row();
    const int col = idx.column();
    selectCell(col, row);

    QMenu menu(this);
    auto* assign_menu = menu.addMenu(QStringLiteral("Assign Block"));
    std::vector<std::string> ids;
    ids.reserve(song_.blocks.size());
    for (const auto& [id, _] : song_.blocks) {
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    for (const auto& id : ids) {
        const auto* blk = song_.findBlock(id);
        const QString title = QStringLiteral("%1 — %2")
                                  .arg(QString::fromStdString(id))
                                  .arg(blk ? QString::fromStdString(blk->name) : QString());
        QAction* a = assign_menu->addAction(title);
        connect(a, &QAction::triggered, this, [this, row, col, id] {
            song_.setCell(static_cast<size_t>(col), static_cast<uint8_t>(row), id);
            applyMatrixCellStyle(row, col, col == last_playing_step_);
            emit cellSelected(col, row, QString::fromStdString(id));
            emit songStructureChanged();
        });
    }

    QAction* open_pr_act = menu.addAction(QStringLiteral("Open in Piano Roll"));
    QAction* open_trk_act = menu.addAction(QStringLiteral("Open in Tracker Editor"));
    menu.addSeparator();
    QAction* new_act = menu.addAction(QStringLiteral("Create New Block Here"));
    QAction* clone_act = menu.addAction(QStringLiteral("Clone Unique"));
    QAction* bake_act = menu.addAction(QStringLiteral("Bake Processors to Notes"));
    QAction* clear_act = menu.addAction(QStringLiteral("Clear Cell"));
    menu.addSeparator();
    QAction* edit_step_act = menu.addAction(QStringLiteral("Edit Step..."));

    const QString cur_id = selectedBlockId();
    const MidiBlock* cur_blk = cur_id.isEmpty() ? nullptr : song_.findBlock(cur_id.toStdString());
    open_pr_act->setEnabled(cur_blk != nullptr);
    open_trk_act->setEnabled(cur_blk != nullptr);
    clone_act->setEnabled(cur_blk != nullptr);
    bake_act->setEnabled(cur_blk != nullptr && !cur_blk->processors().empty());
    clear_act->setEnabled(!cur_id.isEmpty());

    connect(open_pr_act, &QAction::triggered, this, [this, col, row, cur_id] {
        emit openPianoRollRequested(col, row, cur_id);
    });
    connect(open_trk_act, &QAction::triggered, this, [this, col, row, cur_id] {
        emit openTrackerRequested(col, row, cur_id);
    });
    connect(new_act, &QAction::triggered, this, [this] { createNewBlockForSelectedCell(); });
    connect(clone_act, &QAction::triggered, this, [this] { cloneSelectedCellUnique(); });
    connect(bake_act, &QAction::triggered, this, [this] { bakeSelectedCell(); });
    connect(clear_act, &QAction::triggered, this, [this] { clearSelectedCell(); });
    connect(edit_step_act, &QAction::triggered, this, [this, col] { editStepMetadata(col); });

    menu.exec(matrix_table_->viewport()->mapToGlobal(pos));
}

void TrackMatrixWidget::showAssignDialogForCell(int row, int col) {
    if (col < 0 || col >= static_cast<int>(song_.steps.size()) || row < 0 || row >= kNumChannels) {
        return;
    }

    QStringList choices;
    choices.append(QStringLiteral("(Clear)"));
    std::vector<std::string> ids;
    for (const auto& [id, _] : song_.blocks) {
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    for (const auto& id : ids) {
        choices.append(QString::fromStdString(id));
    }

    const QString current = QString::fromStdString(
        song_.getCell(static_cast<size_t>(col), static_cast<uint8_t>(row)));
    int cur_idx = choices.indexOf(current);
    if (cur_idx < 0) cur_idx = 0;

    bool ok = false;
    const QString picked = QInputDialog::getItem(
        this,
        QStringLiteral("Assign Block — Step %1, Track %2").arg(col).arg(row + 1),
        QStringLiteral("MidiBlock ID:"),
        choices, cur_idx, false, &ok);
    if (!ok) {
        return;
    }

    const std::string new_id = (picked == QStringLiteral("(Clear)")) ? std::string{} : picked.toStdString();
    song_.setCell(static_cast<size_t>(col), static_cast<uint8_t>(row), new_id);
    applyMatrixCellStyle(row, col, col == last_playing_step_);
    emit cellSelected(col, row, QString::fromStdString(new_id));
    emit songStructureChanged();
}

void TrackMatrixWidget::editStepMetadata(int col) {
    if (col < 0 || col >= static_cast<int>(song_.steps.size())) {
        return;
    }
    auto& step = song_.steps[static_cast<size_t>(col)];

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Edit Step %1").arg(col));
    auto* form = new QFormLayout(&dlg);
    auto* label_edit = new QLineEdit(QString::fromStdString(step.label), &dlg);
    auto* bars_spin = new QSpinBox(&dlg);
    bars_spin->setRange(1, 32);
    bars_spin->setValue(std::max(1, static_cast<int>(step.length_ticks / (4 * kPPQ))));
    form->addRow(QStringLiteral("Label:"), label_edit);
    form->addRow(QStringLiteral("Length (Bars):"), bars_spin);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() == QDialog::Accepted) {
        step.label = label_edit->text().toStdString();
        step.length_ticks = static_cast<Tick>(bars_spin->value()) * 4 * kPPQ;
        refreshAll();
        emit songStructureChanged();
    }
}

std::string TrackMatrixWidget::generateUniqueBlockId(const std::string& prefix) const {
    for (int i = 1; i < 1000; ++i) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%s%02d", prefix.c_str(), i);
        std::string cand(buf);
        if (song_.findBlock(cand) == nullptr) {
            return cand;
        }
    }
    return prefix + "_X";
}

void TrackMatrixWidget::addStep() {
    const size_t new_idx = song_.addStep(4 * 4 * kPPQ, "Part " + std::to_string(song_.steps.size() + 1));
    selected_step_ = static_cast<int>(new_idx);
    refreshAll();
    emit songStructureChanged();
}

void TrackMatrixWidget::removeSelectedStep() {
    if (song_.steps.size() <= 1 || selected_step_ < 0 ||
        selected_step_ >= static_cast<int>(song_.steps.size())) {
        return;
    }
    song_.steps.erase(song_.steps.begin() + selected_step_);
    selected_step_ = std::clamp(selected_step_, 0, static_cast<int>(song_.steps.size()) - 1);
    refreshAll();
    emit songStructureChanged();
}

QString TrackMatrixWidget::createNewBlockForSelectedCell() {
    if (selected_step_ < 0 || selected_step_ >= static_cast<int>(song_.steps.size()) ||
        selected_channel_ < 0 || selected_channel_ >= kNumChannels) {
        return {};
    }
    const std::string id = generateUniqueBlockId("B");
    auto& blk = song_.createBlock(id, "New Block " + id,
                                  static_cast<uint8_t>(selected_channel_),
                                  4 * kPPQ, 4);
    // Seed a single root note C4 so algorithmic processors work immediately out of the box.
    blk.addNote(0, 4 * kPPQ - 40, (selected_channel_ == 9) ? 36 : 60, 96);

    song_.setCell(static_cast<size_t>(selected_step_), static_cast<uint8_t>(selected_channel_), id);
    applyMatrixCellStyle(selected_channel_, selected_step_, selected_step_ == last_playing_step_);
    const QString qid = QString::fromStdString(id);
    emit cellSelected(selected_step_, selected_channel_, qid);
    emit songStructureChanged();
    return qid;
}

QString TrackMatrixWidget::cloneSelectedCellUnique() {
    const QString src_q = selectedBlockId();
    if (src_q.isEmpty()) {
        return {};
    }
    const std::string src_id = src_q.toStdString();
    const std::string new_id = generateUniqueBlockId(src_id + "_");
    if (!song_.cloneBlockUnique(src_id, new_id)) {
        return {};
    }
    song_.setCell(static_cast<size_t>(selected_step_), static_cast<uint8_t>(selected_channel_), new_id);
    applyMatrixCellStyle(selected_channel_, selected_step_, selected_step_ == last_playing_step_);
    const QString qid = QString::fromStdString(new_id);
    emit cellSelected(selected_step_, selected_channel_, qid);
    emit songStructureChanged();
    return qid;
}

bool TrackMatrixWidget::bakeSelectedCell() {
    const QString id_q = selectedBlockId();
    if (id_q.isEmpty()) {
        return false;
    }
    MidiBlock* blk = song_.findBlock(id_q.toStdString());
    if (!blk || blk->processors().empty()) {
        return false;
    }
    const ProcessorContext ctx{song_.bpm, 0, song_.root_key, song_.scale};
    blk->bakeProcessorsInPlace(ctx);

    // Refresh all matrix cells displaying this block ID
    for (int col = 0; col < static_cast<int>(song_.steps.size()); ++col) {
        for (int row = 0; row < kNumChannels; ++row) {
            if (song_.steps[static_cast<size_t>(col)].block_ids[static_cast<size_t>(row)] == blk->id) {
                applyMatrixCellStyle(row, col, col == last_playing_step_);
            }
        }
    }
    emit cellSelected(selected_step_, selected_channel_, id_q);
    emit songStructureChanged();
    return true;
}

void TrackMatrixWidget::clearSelectedCell() {
    if (selected_step_ < 0 || selected_step_ >= static_cast<int>(song_.steps.size()) ||
        selected_channel_ < 0 || selected_channel_ >= kNumChannels) {
        return;
    }
    song_.setCell(static_cast<size_t>(selected_step_), static_cast<uint8_t>(selected_channel_), {});
    applyMatrixCellStyle(selected_channel_, selected_step_, selected_step_ == last_playing_step_);
    emit cellSelected(selected_step_, selected_channel_, QString());
    emit songStructureChanged();
}

}  // namespace midiseq::gui
