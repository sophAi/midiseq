#include "MidiPortsDialog.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace midiseq::gui {

MidiPortsDialog::MidiPortsDialog(AlsaMidiBackend& backend, QWidget* parent)
    : QDialog(parent), backend_(backend) {
    setWindowTitle(QStringLiteral("ALSA Sequencer MIDI Ports"));
    resize(540, 480);

    auto* root = new QVBoxLayout(this);

    client_info_label_ = new QLabel(this);
    if (backend_.isOpen()) {
        client_info_label_->setText(
            QStringLiteral("midiseq ALSA Client %1  |  Out: %1:%2  |  In: %1:%3")
                .arg(backend_.clientId())
                .arg(backend_.outputPortId())
                .arg(backend_.inputPortId()));
    } else {
        client_info_label_->setText(QStringLiteral("ALSA Sequencer is not open."));
    }
    client_info_label_->setStyleSheet(QStringLiteral("font-weight: bold; padding: 2px 0;"));
    root->addWidget(client_info_label_);

    // MIDI Out header + Connect SYXG100 + Refresh MIDI Out
    auto* out_hdr = new QHBoxLayout();
    out_hdr->addWidget(new QLabel(QStringLiteral("MIDI Output Destinations (Writable Ports):"), this));
    out_hdr->addStretch(1);
    auto* syxg_btn = new QPushButton(QStringLiteral("Connect SYXG100"), this);
    syxg_btn->setToolTip(QStringLiteral("Connect MIDI Out to SYXG100-Hybrid / MIDI In"));
    auto* refresh_out_btn = new QPushButton(QStringLiteral("Refresh MIDI Out"), this);
    refresh_out_btn->setToolTip(QStringLiteral("Rescan available ALSA MIDI Output ports"));
    out_hdr->addWidget(syxg_btn);
    out_hdr->addWidget(refresh_out_btn);
    root->addLayout(out_hdr);

    out_list_ = new QListWidget(this);
    root->addWidget(out_list_, 1);

    // MIDI In header + Refresh MIDI In
    auto* in_hdr = new QHBoxLayout();
    in_hdr->addWidget(new QLabel(QStringLiteral("MIDI Input Sources (Readable Ports):"), this));
    in_hdr->addStretch(1);
    auto* refresh_in_btn = new QPushButton(QStringLiteral("Refresh MIDI In"), this);
    refresh_in_btn->setToolTip(QStringLiteral("Rescan available ALSA MIDI Input ports"));
    in_hdr->addWidget(refresh_in_btn);
    root->addLayout(in_hdr);

    in_list_ = new QListWidget(this);
    root->addWidget(in_list_, 1);

    status_label_ = new QLabel(QStringLiteral(" "), this);
    status_label_->setStyleSheet(QStringLiteral("color: #555; font-size: 11px;"));
    root->addWidget(status_label_);

    auto* btn_row = new QHBoxLayout();
    auto* refresh_all_btn = new QPushButton(QStringLiteral("Refresh All"), this);
    refresh_all_btn->setToolTip(QStringLiteral("Rescan both ALSA MIDI In and Out ports"));
    auto* apply_btn = new QPushButton(QStringLiteral("Apply"), this);
    apply_btn->setToolTip(QStringLiteral("Apply selected MIDI port connections without closing"));
    auto* ok_btn = new QPushButton(QStringLiteral("OK"), this);
    ok_btn->setToolTip(QStringLiteral("Apply selected MIDI port connections and close"));
    auto* cancel_btn = new QPushButton(QStringLiteral("Cancel"), this);
    cancel_btn->setToolTip(QStringLiteral("Close without changing MIDI port connections"));
    ok_btn->setDefault(true);

    btn_row->addWidget(refresh_all_btn);
    btn_row->addStretch(1);
    btn_row->addWidget(apply_btn);
    btn_row->addWidget(ok_btn);
    btn_row->addWidget(cancel_btn);
    root->addLayout(btn_row);

    connect(syxg_btn, &QPushButton::clicked, this, &MidiPortsDialog::onConnectDefaultSyxg);
    connect(refresh_out_btn, &QPushButton::clicked, this, &MidiPortsDialog::onRefreshOutputs);
    connect(refresh_in_btn, &QPushButton::clicked, this, &MidiPortsDialog::onRefreshInputs);
    connect(refresh_all_btn, &QPushButton::clicked, this, &MidiPortsDialog::onRefreshAll);
    connect(apply_btn, &QPushButton::clicked, this, [this] {
        applySelections();
        onRefreshAll();
    });
    connect(ok_btn, &QPushButton::clicked, this, &MidiPortsDialog::onApplyAndAccept);
    connect(cancel_btn, &QPushButton::clicked, this, &QDialog::reject);

    onRefreshAll();
}

void MidiPortsDialog::populateOutputList() {
    out_list_->clear();
    if (!backend_.isOpen()) {
        return;
    }
    for (const auto& p : backend_.listOutputDestinations()) {
        const QString text = QStringLiteral("%1   %2 / %3")
                                 .arg(QString::fromStdString(p.address()), -6)
                                 .arg(QString::fromStdString(p.client_name))
                                 .arg(QString::fromStdString(p.port_name));
        auto* item = new QListWidgetItem(text, out_list_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setData(Qt::UserRole, p.client_id);
        item->setData(Qt::UserRole + 1, p.port_id);
        item->setCheckState(backend_.isOutputConnected(p.client_id, p.port_id)
                                ? Qt::Checked
                                : Qt::Unchecked);
    }
}

void MidiPortsDialog::populateInputList() {
    in_list_->clear();
    if (!backend_.isOpen()) {
        return;
    }
    for (const auto& p : backend_.listInputSources()) {
        const QString text = QStringLiteral("%1   %2 / %3")
                                 .arg(QString::fromStdString(p.address()), -6)
                                 .arg(QString::fromStdString(p.client_name))
                                 .arg(QString::fromStdString(p.port_name));
        auto* item = new QListWidgetItem(text, in_list_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setData(Qt::UserRole, p.client_id);
        item->setData(Qt::UserRole + 1, p.port_id);
        item->setCheckState(backend_.isInputConnected(p.client_id, p.port_id)
                                ? Qt::Checked
                                : Qt::Unchecked);
    }
}

void MidiPortsDialog::onRefreshAll() {
    backend_.refreshConnectionsFromAlsa();
    populateOutputList();
    populateInputList();
    status_label_->setText(
        QStringLiteral("Refreshed ALSA devices (%1 out, %2 in available).")
            .arg(out_list_->count())
            .arg(in_list_->count()));
}

void MidiPortsDialog::onRefreshOutputs() {
    backend_.refreshConnectionsFromAlsa();
    populateOutputList();
    status_label_->setText(
        QStringLiteral("Refreshed MIDI Out devices (%1 available).").arg(out_list_->count()));
}

void MidiPortsDialog::onRefreshInputs() {
    backend_.refreshConnectionsFromAlsa();
    populateInputList();
    status_label_->setText(
        QStringLiteral("Refreshed MIDI In devices (%1 available).").arg(in_list_->count()));
}

void MidiPortsDialog::onConnectDefaultSyxg() {
    if (!backend_.isOpen()) {
        status_label_->setText(QStringLiteral("ALSA Sequencer is not open."));
        return;
    }
    AlsaPortInfo matched;
    std::string err;
    if (backend_.connectDefaultOutput(kDefaultSyxgClientName, kDefaultSyxgPortName, &matched, &err)) {
        modified_ = true;
        backend_.refreshConnectionsFromAlsa();
        populateOutputList();
        status_label_->setText(
            QStringLiteral("Connected MIDI Out -> %1 / %2 (%3).")
                .arg(QString::fromStdString(matched.client_name))
                .arg(QString::fromStdString(matched.port_name))
                .arg(QString::fromStdString(matched.address())));
    } else {
        populateOutputList();
        status_label_->setText(
            QStringLiteral("SYXG100-Hybrid / MIDI In not found. Start syxg100-standalone and click Refresh MIDI Out."));
    }
}

bool MidiPortsDialog::applySelections() {
    if (!backend_.isOpen()) {
        return false;
    }

    QStringList errors;

    for (int i = 0; i < out_list_->count(); ++i) {
        auto* item = out_list_->item(i);
        const int c = item->data(Qt::UserRole).toInt();
        const int p = item->data(Qt::UserRole + 1).toInt();
        const bool want = (item->checkState() == Qt::Checked);
        const bool have = backend_.isOutputConnected(c, p);
        std::string err;
        if (want && !have) {
            if (!backend_.connectOutputTo(c, p, &err)) {
                errors.append(QString::fromStdString(err));
            }
        } else if (!want && have) {
            if (!backend_.disconnectOutputFrom(c, p, &err)) {
                errors.append(QString::fromStdString(err));
            }
        }
    }

    for (int i = 0; i < in_list_->count(); ++i) {
        auto* item = in_list_->item(i);
        const int c = item->data(Qt::UserRole).toInt();
        const int p = item->data(Qt::UserRole + 1).toInt();
        const bool want = (item->checkState() == Qt::Checked);
        const bool have = backend_.isInputConnected(c, p);
        std::string err;
        if (want && !have) {
            if (!backend_.connectInputFrom(c, p, &err)) {
                errors.append(QString::fromStdString(err));
            }
        } else if (!want && have) {
            if (!backend_.disconnectInputFrom(c, p, &err)) {
                errors.append(QString::fromStdString(err));
            }
        }
    }

    modified_ = true;
    if (!errors.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("ALSA Connection Error"), errors.join(QLatin1Char('\n')));
        return false;
    }
    return true;
}

void MidiPortsDialog::onApplyAndAccept() {
    applySelections();
    accept();
}

}  // namespace midiseq::gui
