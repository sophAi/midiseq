#include "BlockCcMatrixDialog.hpp"

#include "UndoCommands.hpp"

#include <QAbstractItemView>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace midiseq::gui {

BlockCcMatrixDialog::BlockCcMatrixDialog(Song& song,
                                         QUndoStack* undo_stack,
                                         BlockEditedCallback on_block_edited,
                                         QWidget* parent)
    : QDialog(parent),
      song_(song),
      undo_stack_(undo_stack),
      on_block_edited_(std::move(on_block_edited)) {
    setObjectName(QStringLiteral("blockCcMatrixDialog"));
    setWindowTitle(QStringLiteral("Block Dummy CC Modulation Matrix"));
    setModal(false);
    resize(780, 360);

    auto* root = new QVBoxLayout(this);
    root->setSpacing(8);

    auto* hdr_row = new QHBoxLayout();
    header_label_ = new QLabel(QStringLiteral("Block CC Modulation Matrix"), this);
    header_label_->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 13px;"));
    clear_all_btn_ = new QPushButton(QStringLiteral("Clear All"), this);
    clear_all_btn_->setObjectName(QStringLiteral("blockCcMatrixClearAllBtn"));
    clear_all_btn_->setToolTip(QStringLiteral("Remove all Dummy CC bindings from this Block (Undoable)"));
    auto* close_btn = new QPushButton(QStringLiteral("Close"), this);
    close_btn->setToolTip(QStringLiteral("Close the Block CC Modulation Matrix window"));
    hdr_row->addWidget(header_label_, 1);
    hdr_row->addWidget(clear_all_btn_);
    hdr_row->addWidget(close_btn);
    root->addLayout(hdr_row);

    empty_label_ = new QLabel(
        QStringLiteral("No Dummy CC bindings assigned yet.\n"
                       "Open an FX Editor and click any parameter name (or [CC] button next to a checkbox) to assign CC50–CC60."),
        this);
    empty_label_->setWordWrap(true);
    empty_label_->setStyleSheet(QStringLiteral("color: #546e7a; padding: 8px;"));
    root->addWidget(empty_label_);

    table_ = new QTableWidget(0, 6, this);
    table_->setObjectName(QStringLiteral("blockCcMatrixTable"));
    table_->setHorizontalHeaderLabels({
        QStringLiteral("CC #"),
        QStringLiteral("FX Slot"),
        QStringLiteral("Parameter"),
        QStringLiteral("Type"),
        QStringLiteral("Mapping / Value Guide"),
        QStringLiteral("Actions"),
    });
    table_->verticalHeader()->setVisible(false);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setAlternatingRowColors(true);
    table_->setToolTip(QStringLiteral("Flattened Dummy CC matrix for the active Block (sorted by CC number)"));
    auto* hdr = table_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(4, QHeaderView::Stretch);
    hdr->setSectionResizeMode(5, QHeaderView::Fixed);
    table_->setColumnWidth(5, 146);
    root->addWidget(table_, 1);

    connect(clear_all_btn_, &QPushButton::clicked, this, &BlockCcMatrixDialog::clearAllBindings);
    connect(close_btn, &QPushButton::clicked, this, &QDialog::hide);
}

void BlockCcMatrixDialog::setBlockId(const QString& block_id) {
    block_id_ = block_id;
    refreshFromSong();
}

void BlockCcMatrixDialog::refreshFromSong() {
    table_->setRowCount(0);
    const MidiBlock* blk = block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
    if (!blk) {
        header_label_->setText(QStringLiteral("Block CC Modulation Matrix — (no block selected)"));
        empty_label_->setVisible(true);
        table_->setVisible(false);
        clear_all_btn_->setEnabled(false);
        return;
    }

    const auto rows = blk->processors().collectCcMatrix(false);
    const QString bname = QString::fromStdString(blk->name.empty() ? blk->id : blk->name);
    header_label_->setText(
        QStringLiteral("Block CC Modulation Matrix — %1 (%2 %3)")
            .arg(bname)
            .arg(rows.size())
            .arg(rows.size() == 1 ? QStringLiteral("binding") : QStringLiteral("bindings")));
    setWindowTitle(QStringLiteral("CC Matrix — %1").arg(bname));

    const bool has_rows = !rows.empty();
    empty_label_->setVisible(!has_rows);
    table_->setVisible(has_rows);
    clear_all_btn_->setEnabled(has_rows);
    if (!has_rows) {
        return;
    }

    table_->setRowCount(static_cast<int>(rows.size()));
    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        const auto& e = rows[static_cast<size_t>(r)];
        const uint8_t cc_num = e.binding.cc_number;
        const size_t stage_idx = e.stage_index;
        const QString param_id = QString::fromStdString(e.binding.param_id);

        auto* cc_item = new QTableWidgetItem(QStringLiteral("CC%1").arg(cc_num));
        QFont bold_font = cc_item->font();
        bold_font.setBold(true);
        cc_item->setFont(bold_font);
        cc_item->setForeground(e.binding.enabled ? QColor(1, 87, 155) : QColor(120, 130, 140));
        table_->setItem(r, 0, cc_item);

        table_->setItem(r, 1, new QTableWidgetItem(
            QStringLiteral("#%1 %2").arg(stage_idx + 1).arg(QString::fromStdString(e.stage_name))));
        table_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(e.spec.label)));

        QString kind_str = QStringLiteral("Numeric");
        if (e.spec.kind == ParamControlKind::Combo) kind_str = QStringLiteral("Combo");
        else if (e.spec.kind == ParamControlKind::CheckBox) kind_str = QStringLiteral("CheckBox");
        table_->setItem(r, 3, new QTableWidgetItem(kind_str));

        QString rule = QString::fromStdString(formatCcBindingRule(e.spec, e.binding));
        if (!e.binding.enabled) {
            rule += QStringLiteral(" [Bypassed]");
        }
        table_->setItem(r, 4, new QTableWidgetItem(rule));

        auto* actions_w = new QWidget(table_);
        auto* actions_lay = new QHBoxLayout(actions_w);
        actions_lay->setContentsMargins(3, 1, 3, 1);
        actions_lay->setSpacing(3);

        auto* edit_btn = new QPushButton(QStringLiteral("Edit"), actions_w);
        edit_btn->setToolTip(QStringLiteral("Edit Dummy CC mapping for %1").arg(QString::fromStdString(e.spec.label)));
        edit_btn->setStyleSheet(QStringLiteral("padding: 1px 6px; font-size: 11px;"));
        auto* lane_btn = new QPushButton(QStringLiteral("Lane"), actions_w);
        lane_btn->setObjectName(QStringLiteral("matrixLaneBtn_%1_%2").arg(cc_num).arg(r));
        lane_btn->setToolTip(QStringLiteral("Switch Piano Roll controller lane to CC%1").arg(cc_num));
        lane_btn->setStyleSheet(QStringLiteral("padding: 1px 6px; font-size: 11px;"));
        auto* del_btn = new QPushButton(QStringLiteral("×"), actions_w);
        del_btn->setToolTip(QStringLiteral("Remove CC%1 binding from %2").arg(cc_num).arg(QString::fromStdString(e.spec.label)));
        del_btn->setStyleSheet(QStringLiteral("padding: 1px 5px; font-size: 11px;"));

        connect(edit_btn, &QPushButton::clicked, this, [this, stage_idx, param_id] {
            emit editBindingRequested(stage_idx, param_id);
        });
        connect(lane_btn, &QPushButton::clicked, this, [this, cc_num] {
            emit selectCcLaneRequested(cc_num);
        });
        connect(del_btn, &QPushButton::clicked, this, [this, stage_idx, param_id] {
            unbindEntry(stage_idx, param_id);
        });

        actions_lay->addWidget(edit_btn);
        actions_lay->addWidget(lane_btn);
        actions_lay->addWidget(del_btn);
        table_->setCellWidget(r, 5, actions_w);
        table_->setRowHeight(r, 28);
    }
}

void BlockCcMatrixDialog::unbindEntry(size_t stage_index, const QString& param_id) {
    MidiBlock* blk = block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
    if (!blk || !blk->processors().stage(stage_index)) {
        return;
    }
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    if (!after.processors().stage(stage_index)->removeCcBinding(param_id.toStdString())) {
        return;
    }
    const QString bid = block_id_;
    pushBlockEdit(undo_stack_, song_, bid, std::move(before), std::move(after),
                  QStringLiteral("Unbind Dummy CC"),
                  [this](const QString& edited_id) {
                      refreshFromSong();
                      if (on_block_edited_) on_block_edited_(edited_id);
                  });
}

void BlockCcMatrixDialog::clearAllBindings() {
    MidiBlock* blk = block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
    if (!blk || blk->processors().totalCcBindingCount(false) == 0) {
        return;
    }
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    for (size_t i = 0; i < after.processors().size(); ++i) {
        if (auto* stg = after.processors().stage(i)) {
            stg->clearCcBindings();
        }
    }
    const QString bid = block_id_;
    pushBlockEdit(undo_stack_, song_, bid, std::move(before), std::move(after),
                  QStringLiteral("Clear All Dummy CC Bindings"),
                  [this](const QString& edited_id) {
                      refreshFromSong();
                      if (on_block_edited_) on_block_edited_(edited_id);
                  });
}

}  // namespace midiseq::gui
