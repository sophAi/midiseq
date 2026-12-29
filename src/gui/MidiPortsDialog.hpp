#pragma once

#include "midiseq/AlsaMidiBackend.hpp"

#include <QDialog>

class QLabel;
class QListWidget;

namespace midiseq::gui {

class MidiPortsDialog : public QDialog {
    Q_OBJECT

public:
    explicit MidiPortsDialog(AlsaMidiBackend& backend, QWidget* parent = nullptr);
    bool wasModified() const noexcept { return modified_; }

private slots:
    void onRefreshAll();
    void onRefreshOutputs();
    void onRefreshInputs();
    void onConnectDefaultSyxg();
    void onApplyAndAccept();

private:
    bool applySelections();
    void populateOutputList();
    void populateInputList();

    AlsaMidiBackend& backend_;
    QLabel* client_info_label_ = nullptr;
    QLabel* status_label_ = nullptr;
    QListWidget* out_list_ = nullptr;
    QListWidget* in_list_ = nullptr;
    bool modified_ = false;
};

}  // namespace midiseq::gui
