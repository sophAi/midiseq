#pragma once

#include "midiseq/Song.hpp"

#include <QDialog>
#include <QString>

#include <cstddef>
#include <cstdint>
#include <functional>

class QLabel;
class QPushButton;
class QTableWidget;
class QUndoStack;

namespace midiseq::gui {

// Non-modal floating Block-level Dummy CC Modulation Matrix overview (Scheme M1).
// Displays all CC -> (FX Slot, Parameter) bindings across the Block's ProcessorChain,
// grouped/sorted by CC number, with one-click Edit, Piano Roll Lane jump, and Unbind.
class BlockCcMatrixDialog : public QDialog {
    Q_OBJECT

public:
    using BlockEditedCallback = std::function<void(const QString&)>;

    explicit BlockCcMatrixDialog(Song& song,
                                 QUndoStack* undo_stack,
                                 BlockEditedCallback on_block_edited,
                                 QWidget* parent = nullptr);

    void setBlockId(const QString& block_id);
    QString blockId() const noexcept { return block_id_; }
    void refreshFromSong();

    QTableWidget* tableWidget() const noexcept { return table_; }
    QPushButton* clearAllButton() const noexcept { return clear_all_btn_; }

signals:
    void editBindingRequested(size_t stage_index, const QString& param_id);
    void selectCcLaneRequested(uint8_t cc_number);

private:
    void unbindEntry(size_t stage_index, const QString& param_id);
    void clearAllBindings();

    Song& song_;
    QUndoStack* undo_stack_ = nullptr;
    BlockEditedCallback on_block_edited_;
    QString block_id_;

    QLabel* header_label_ = nullptr;
    QLabel* empty_label_ = nullptr;
    QTableWidget* table_ = nullptr;
    QPushButton* clear_all_btn_ = nullptr;
};

}  // namespace midiseq::gui
