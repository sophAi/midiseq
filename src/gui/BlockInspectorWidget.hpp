#pragma once

#include "midiseq/Song.hpp"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QSpinBox;

namespace midiseq::gui {

// Dockable inspector for editing the selected MidiBlock's metadata and
// non-destructive ProcessorChain (ScaleQuantizer -> ChordGenerator -> Arpeggiator).
class BlockInspectorWidget : public QWidget {
    Q_OBJECT

public:
    explicit BlockInspectorWidget(Song& song, QWidget* parent = nullptr);

    void inspectBlock(const QString& block_id);
    QString currentBlockId() const noexcept { return current_block_id_; }

signals:
    void blockModified(const QString& block_id);
    void bakeRequested(const QString& block_id);

private slots:
    void onHeaderEdited();
    void onParamsEdited();

private:
    void buildUi();
    void updateCountsAndPreview(const MidiBlock& block);
    void setControlsEnabled(bool enabled);

    Song& song_;
    QString current_block_id_;
    bool reloading_ = false;

    QLabel* empty_label_ = nullptr;
    QScrollArea* scroll_area_ = nullptr;

    // Header
    QLabel* id_label_ = nullptr;
    QLineEdit* name_edit_ = nullptr;
    QSpinBox* bars_spin_ = nullptr;
    QComboBox* lpb_combo_ = nullptr;
    QLabel* counts_label_ = nullptr;
    QPushButton* bake_btn_ = nullptr;

    // Scale Quantizer
    QGroupBox* scale_group_ = nullptr;
    QCheckBox* sq_follow_song_ = nullptr;
    QComboBox* sq_root_combo_ = nullptr;
    QComboBox* sq_scale_combo_ = nullptr;

    // Chord Generator
    QGroupBox* chord_group_ = nullptr;
    QComboBox* cg_quality_combo_ = nullptr;
    QCheckBox* cg_follow_song_ = nullptr;
    QSpinBox* cg_inversion_spin_ = nullptr;
    QCheckBox* cg_drop2_check_ = nullptr;
    QSpinBox* cg_octave_spin_ = nullptr;
    QSpinBox* cg_strum_spin_ = nullptr;
    QCheckBox* cg_strum_down_check_ = nullptr;

    // Arpeggiator
    QGroupBox* arp_group_ = nullptr;
    QComboBox* arp_mode_combo_ = nullptr;
    QComboBox* arp_rate_combo_ = nullptr;
    QSpinBox* arp_octaves_spin_ = nullptr;
    QSpinBox* arp_gate_spin_ = nullptr;
    QCheckBox* arp_latch_check_ = nullptr;
    QLineEdit* arp_mask_edit_ = nullptr;

    // Tracker preview
    QPlainTextEdit* tracker_preview_ = nullptr;
};

}  // namespace midiseq::gui
