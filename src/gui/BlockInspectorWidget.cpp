#include "BlockInspectorWidget.hpp"

#include "midiseq/MidiBlock.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/TrackerProjection.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <memory>

namespace midiseq::gui {

namespace {

void populateKeyCombo(QComboBox* combo) {
    combo->addItems({
        QStringLiteral("C"),  QStringLiteral("C#"), QStringLiteral("D"),  QStringLiteral("D#"),
        QStringLiteral("E"),  QStringLiteral("F"),  QStringLiteral("F#"), QStringLiteral("G"),
        QStringLiteral("G#"), QStringLiteral("A"),  QStringLiteral("A#"), QStringLiteral("B"),
    });
}

void populateScaleCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("Chromatic"), static_cast<int>(ScaleType::Chromatic));
    combo->addItem(QStringLiteral("Major"), static_cast<int>(ScaleType::Major));
    combo->addItem(QStringLiteral("Natural Minor"), static_cast<int>(ScaleType::NaturalMinor));
    combo->addItem(QStringLiteral("Harmonic Minor"), static_cast<int>(ScaleType::HarmonicMinor));
    combo->addItem(QStringLiteral("Dorian"), static_cast<int>(ScaleType::Dorian));
    combo->addItem(QStringLiteral("Mixolydian"), static_cast<int>(ScaleType::Mixolydian));
    combo->addItem(QStringLiteral("Pentatonic Major"), static_cast<int>(ScaleType::PentatonicMajor));
    combo->addItem(QStringLiteral("Pentatonic Minor"), static_cast<int>(ScaleType::PentatonicMinor));
    combo->addItem(QStringLiteral("Blues"), static_cast<int>(ScaleType::Blues));
}

void populateChordQualityCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("Major"), static_cast<int>(ChordQuality::Major));
    combo->addItem(QStringLiteral("Minor"), static_cast<int>(ChordQuality::Minor));
    combo->addItem(QStringLiteral("Maj7"), static_cast<int>(ChordQuality::Maj7));
    combo->addItem(QStringLiteral("Min7"), static_cast<int>(ChordQuality::Min7));
    combo->addItem(QStringLiteral("Dom7"), static_cast<int>(ChordQuality::Dom7));
    combo->addItem(QStringLiteral("Sus2"), static_cast<int>(ChordQuality::Sus2));
    combo->addItem(QStringLiteral("Sus4"), static_cast<int>(ChordQuality::Sus4));
    combo->addItem(QStringLiteral("Dim"), static_cast<int>(ChordQuality::Dim));
    combo->addItem(QStringLiteral("Aug"), static_cast<int>(ChordQuality::Aug));
    combo->addItem(QStringLiteral("Power5"), static_cast<int>(ChordQuality::Power5));
    combo->addItem(QStringLiteral("Diatonic Triad"), static_cast<int>(ChordQuality::DiatonicTriad));
    combo->addItem(QStringLiteral("Diatonic 7th"), static_cast<int>(ChordQuality::Diatonic7th));
}

void populateArpModeCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("Up"), static_cast<int>(ArpMode::Up));
    combo->addItem(QStringLiteral("Down"), static_cast<int>(ArpMode::Down));
    combo->addItem(QStringLiteral("Up-Down"), static_cast<int>(ArpMode::UpDown));
    combo->addItem(QStringLiteral("Down-Up"), static_cast<int>(ArpMode::DownUp));
    combo->addItem(QStringLiteral("Order Played"), static_cast<int>(ArpMode::OrderPlayed));
    combo->addItem(QStringLiteral("Random"), static_cast<int>(ArpMode::Random));
    combo->addItem(QStringLiteral("Chord Pulse"), static_cast<int>(ArpMode::ChordPulse));
}

void populateArpRateCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("1/4 (960t)"), kPPQ);
    combo->addItem(QStringLiteral("1/8 (480t)"), kPPQ / 2);
    combo->addItem(QStringLiteral("1/8T (320t)"), kPPQ / 3);
    combo->addItem(QStringLiteral("1/16 (240t)"), kPPQ / 4);
    combo->addItem(QStringLiteral("1/16T (160t)"), kPPQ / 6);
    combo->addItem(QStringLiteral("1/32 (120t)"), kPPQ / 8);
}

int findComboDataIndex(QComboBox* combo, int value, int fallback = 0) {
    const int idx = combo->findData(value);
    return (idx >= 0) ? idx : fallback;
}

}  // namespace

BlockInspectorWidget::BlockInspectorWidget(Song& song, QWidget* parent)
    : QWidget(parent), song_(song) {
    buildUi();
    inspectBlock(QString());
}

void BlockInspectorWidget::buildUi() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(4, 4, 4, 4);

    empty_label_ = new QLabel(QStringLiteral("Select a Matrix cell with a MidiBlock\nto inspect its algorithm chain."), this);
    empty_label_->setAlignment(Qt::AlignCenter);
    empty_label_->setStyleSheet(QStringLiteral("color: #777; padding: 16px;"));
    outer->addWidget(empty_label_);

    scroll_area_ = new QScrollArea(this);
    scroll_area_->setWidgetResizable(true);
    scroll_area_->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll_area_, 1);

    auto* content = new QWidget(scroll_area_);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->setSpacing(6);

    // 1. Block Header Group
    auto* header_group = new QGroupBox(QStringLiteral("MidiBlock"), content);
    auto* header_form = new QFormLayout(header_group);
    id_label_ = new QLabel(QStringLiteral("-"), header_group);
    id_label_->setStyleSheet(QStringLiteral("font-weight: bold;"));
    name_edit_ = new QLineEdit(header_group);
    bars_spin_ = new QSpinBox(header_group);
    bars_spin_->setRange(1, 16);
    lpb_combo_ = new QComboBox(header_group);
    for (int lpb : {1, 2, 4, 8, 16}) {
        lpb_combo_->addItem(QString::number(lpb), lpb);
    }
    counts_label_ = new QLabel(QStringLiteral("Source: 0 | Rendered: 0"), header_group);
    counts_label_->setStyleSheet(QStringLiteral("font-family: monospace; font-size: 11px;"));
    bake_btn_ = new QPushButton(QStringLiteral("Bake Processors -> Static Notes"), header_group);

    header_form->addRow(QStringLiteral("ID:"), id_label_);
    header_form->addRow(QStringLiteral("Name:"), name_edit_);
    header_form->addRow(QStringLiteral("Bars:"), bars_spin_);
    header_form->addRow(QStringLiteral("LPB:"), lpb_combo_);
    header_form->addRow(counts_label_);
    header_form->addRow(bake_btn_);
    layout->addWidget(header_group);

    // 2. Scale Quantizer Group
    scale_group_ = new QGroupBox(QStringLiteral("Scale Quantizer"), content);
    scale_group_->setCheckable(true);
    scale_group_->setChecked(false);
    auto* sq_form = new QFormLayout(scale_group_);
    sq_follow_song_ = new QCheckBox(QStringLiteral("Follow Song Scale"), scale_group_);
    sq_follow_song_->setChecked(true);
    sq_root_combo_ = new QComboBox(scale_group_);
    populateKeyCombo(sq_root_combo_);
    sq_scale_combo_ = new QComboBox(scale_group_);
    populateScaleCombo(sq_scale_combo_);
    sq_scale_combo_->setCurrentIndex(findComboDataIndex(sq_scale_combo_, static_cast<int>(ScaleType::Major)));
    sq_form->addRow(sq_follow_song_);
    sq_form->addRow(QStringLiteral("Root:"), sq_root_combo_);
    sq_form->addRow(QStringLiteral("Scale:"), sq_scale_combo_);
    layout->addWidget(scale_group_);

    // 3. Chord Generator Group
    chord_group_ = new QGroupBox(QStringLiteral("Chord Generator"), content);
    chord_group_->setCheckable(true);
    chord_group_->setChecked(false);
    auto* cg_form = new QFormLayout(chord_group_);
    cg_quality_combo_ = new QComboBox(chord_group_);
    populateChordQualityCombo(cg_quality_combo_);
    cg_follow_song_ = new QCheckBox(QStringLiteral("Follow Song Scale"), chord_group_);
    cg_follow_song_->setChecked(true);
    cg_inversion_spin_ = new QSpinBox(chord_group_);
    cg_inversion_spin_->setRange(-2, 3);
    cg_drop2_check_ = new QCheckBox(QStringLiteral("Drop-2 Voicing"), chord_group_);
    cg_octave_spin_ = new QSpinBox(chord_group_);
    cg_octave_spin_->setRange(-2, 2);
    cg_strum_spin_ = new QSpinBox(chord_group_);
    cg_strum_spin_->setRange(0, 240);
    cg_strum_spin_->setSingleStep(5);
    cg_strum_down_check_ = new QCheckBox(QStringLiteral("Strum Down"), chord_group_);
    cg_form->addRow(QStringLiteral("Quality:"), cg_quality_combo_);
    cg_form->addRow(cg_follow_song_);
    cg_form->addRow(QStringLiteral("Inversion:"), cg_inversion_spin_);
    cg_form->addRow(cg_drop2_check_);
    cg_form->addRow(QStringLiteral("Octave Shift:"), cg_octave_spin_);
    cg_form->addRow(QStringLiteral("Strum (ticks):"), cg_strum_spin_);
    cg_form->addRow(cg_strum_down_check_);
    layout->addWidget(chord_group_);

    // 4. Arpeggiator Group
    arp_group_ = new QGroupBox(QStringLiteral("Arpeggiator"), content);
    arp_group_->setCheckable(true);
    arp_group_->setChecked(false);
    auto* arp_form = new QFormLayout(arp_group_);
    arp_mode_combo_ = new QComboBox(arp_group_);
    populateArpModeCombo(arp_mode_combo_);
    arp_rate_combo_ = new QComboBox(arp_group_);
    populateArpRateCombo(arp_rate_combo_);
    arp_rate_combo_->setCurrentIndex(findComboDataIndex(arp_rate_combo_, kPPQ / 4));
    arp_octaves_spin_ = new QSpinBox(arp_group_);
    arp_octaves_spin_->setRange(1, 4);
    arp_gate_spin_ = new QSpinBox(arp_group_);
    arp_gate_spin_->setRange(10, 100);
    arp_gate_spin_->setSuffix(QStringLiteral("%"));
    arp_gate_spin_->setValue(75);
    arp_latch_check_ = new QCheckBox(QStringLiteral("Latch"), arp_group_);
    arp_mask_edit_ = new QLineEdit(QStringLiteral("FFFF"), arp_group_);
    arp_mask_edit_->setMaxLength(4);
    arp_form->addRow(QStringLiteral("Mode:"), arp_mode_combo_);
    arp_form->addRow(QStringLiteral("Rate:"), arp_rate_combo_);
    arp_form->addRow(QStringLiteral("Octaves:"), arp_octaves_spin_);
    arp_form->addRow(QStringLiteral("Gate:"), arp_gate_spin_);
    arp_form->addRow(arp_latch_check_);
    arp_form->addRow(QStringLiteral("Step Mask (Hex):"), arp_mask_edit_);
    layout->addWidget(arp_group_);

    // 5. Tracker ASCII Preview
    auto* preview_group = new QGroupBox(QStringLiteral("Tracker Preview (Source Block)"), content);
    auto* preview_layout = new QVBoxLayout(preview_group);
    tracker_preview_ = new QPlainTextEdit(preview_group);
    tracker_preview_->setReadOnly(true);
    tracker_preview_->setLineWrapMode(QPlainTextEdit::NoWrap);
    tracker_preview_->setMinimumHeight(140);
    tracker_preview_->setStyleSheet(QStringLiteral("font-family: monospace; font-size: 10px;"));
    preview_layout->addWidget(tracker_preview_);
    layout->addWidget(preview_group, 1);

    scroll_area_->setWidget(content);

    // Wire Header signals
    connect(name_edit_, &QLineEdit::editingFinished, this, &BlockInspectorWidget::onHeaderEdited);
    connect(bars_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &BlockInspectorWidget::onHeaderEdited);
    connect(lpb_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &BlockInspectorWidget::onHeaderEdited);
    connect(bake_btn_, &QPushButton::clicked, this, [this] {
        if (!current_block_id_.isEmpty()) {
            emit bakeRequested(current_block_id_);
        }
    });

    // Wire Processor signals
    auto wireToggle = [this](QGroupBox* gb) {
        connect(gb, &QGroupBox::toggled, this, &BlockInspectorWidget::onParamsEdited);
    };
    wireToggle(scale_group_);
    wireToggle(chord_group_);
    wireToggle(arp_group_);

    connect(sq_follow_song_, &QCheckBox::toggled, this, &BlockInspectorWidget::onParamsEdited);
    connect(sq_root_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &BlockInspectorWidget::onParamsEdited);
    connect(sq_scale_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &BlockInspectorWidget::onParamsEdited);

    connect(cg_quality_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &BlockInspectorWidget::onParamsEdited);
    connect(cg_follow_song_, &QCheckBox::toggled, this, &BlockInspectorWidget::onParamsEdited);
    connect(cg_inversion_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &BlockInspectorWidget::onParamsEdited);
    connect(cg_drop2_check_, &QCheckBox::toggled, this, &BlockInspectorWidget::onParamsEdited);
    connect(cg_octave_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &BlockInspectorWidget::onParamsEdited);
    connect(cg_strum_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &BlockInspectorWidget::onParamsEdited);
    connect(cg_strum_down_check_, &QCheckBox::toggled, this, &BlockInspectorWidget::onParamsEdited);

    connect(arp_mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &BlockInspectorWidget::onParamsEdited);
    connect(arp_rate_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &BlockInspectorWidget::onParamsEdited);
    connect(arp_octaves_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &BlockInspectorWidget::onParamsEdited);
    connect(arp_gate_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &BlockInspectorWidget::onParamsEdited);
    connect(arp_latch_check_, &QCheckBox::toggled, this, &BlockInspectorWidget::onParamsEdited);
    connect(arp_mask_edit_, &QLineEdit::editingFinished, this, &BlockInspectorWidget::onParamsEdited);
}

void BlockInspectorWidget::setControlsEnabled(bool enabled) {
    empty_label_->setVisible(!enabled);
    scroll_area_->setVisible(enabled);
}

void BlockInspectorWidget::inspectBlock(const QString& block_id) {
    reloading_ = true;
    current_block_id_ = block_id;

    MidiBlock* block = block_id.isEmpty() ? nullptr : song_.findBlock(block_id.toStdString());
    if (!block) {
        setControlsEnabled(false);
        reloading_ = false;
        return;
    }

    setControlsEnabled(true);

    id_label_->setText(QString::fromStdString(block->id));
    name_edit_->setText(QString::fromStdString(block->name));
    bars_spin_->setValue(std::clamp(static_cast<int>(block->length_ticks / (4 * kPPQ)), 1, 16));
    lpb_combo_->setCurrentIndex(findComboDataIndex(lpb_combo_, block->lpb(), 2));

    // Reset processor groups before reading existing chain
    scale_group_->setChecked(false);
    chord_group_->setChecked(false);
    arp_group_->setChecked(false);

    const auto& chain = block->processors();
    for (size_t i = 0; i < chain.size(); ++i) {
        const IMidiProcessor* proc = chain.stage(i);
        if (const auto* sq = dynamic_cast<const ScaleQuantizerProcessor*>(proc)) {
            scale_group_->setChecked(sq->isEnabled());
            sq_follow_song_->setChecked(sq->params().follow_song_scale);
            sq_root_combo_->setCurrentIndex(sq->params().root_key % 12);
            sq_scale_combo_->setCurrentIndex(
                findComboDataIndex(sq_scale_combo_, static_cast<int>(sq->params().scale), 1));
        } else if (const auto* cg = dynamic_cast<const ChordGeneratorProcessor*>(proc)) {
            chord_group_->setChecked(cg->isEnabled());
            cg_quality_combo_->setCurrentIndex(
                findComboDataIndex(cg_quality_combo_, static_cast<int>(cg->params().quality), 0));
            cg_follow_song_->setChecked(cg->params().follow_song_scale);
            cg_inversion_spin_->setValue(cg->params().inversion);
            cg_drop2_check_->setChecked(cg->params().drop2);
            cg_octave_spin_->setValue(cg->params().octave_shift);
            cg_strum_spin_->setValue(static_cast<int>(cg->params().strum_ticks));
            cg_strum_down_check_->setChecked(cg->params().strum_down);
        } else if (const auto* ap = dynamic_cast<const ArpeggiatorProcessor*>(proc)) {
            arp_group_->setChecked(ap->isEnabled());
            arp_mode_combo_->setCurrentIndex(
                findComboDataIndex(arp_mode_combo_, static_cast<int>(ap->params().mode), 0));
            arp_rate_combo_->setCurrentIndex(
                findComboDataIndex(arp_rate_combo_, static_cast<int>(ap->params().step_ticks), 3));
            arp_octaves_spin_->setValue(ap->params().octaves);
            arp_gate_spin_->setValue(static_cast<int>(std::llround(ap->params().gate * 100.0)));
            arp_latch_check_->setChecked(ap->params().latch);
            arp_mask_edit_->setText(
                QStringLiteral("%1").arg(ap->params().step_mask, 4, 16, QLatin1Char('0')).toUpper());
        }
    }

    updateCountsAndPreview(*block);
    reloading_ = false;
}

void BlockInspectorWidget::onHeaderEdited() {
    if (reloading_ || current_block_id_.isEmpty()) {
        return;
    }
    MidiBlock* block = song_.findBlock(current_block_id_.toStdString());
    if (!block) {
        return;
    }

    block->name = name_edit_->text().toStdString();
    block->length_ticks = static_cast<Tick>(bars_spin_->value()) * 4 * kPPQ;
    block->setLpb(lpb_combo_->currentData().toInt());

    updateCountsAndPreview(*block);
    emit blockModified(current_block_id_);
}

void BlockInspectorWidget::onParamsEdited() {
    if (reloading_ || current_block_id_.isEmpty()) {
        return;
    }
    MidiBlock* block = song_.findBlock(current_block_id_.toStdString());
    if (!block) {
        return;
    }

    auto& chain = block->processors();
    chain.clear();

    if (scale_group_->isChecked()) {
        ScaleQuantizerParams sqp;
        sqp.follow_song_scale = sq_follow_song_->isChecked();
        sqp.root_key = static_cast<uint8_t>(sq_root_combo_->currentIndex());
        sqp.scale = static_cast<ScaleType>(sq_scale_combo_->currentData().toInt());
        chain.add(std::make_unique<ScaleQuantizerProcessor>(sqp));
    }

    if (chord_group_->isChecked()) {
        ChordParams cp;
        cp.quality = static_cast<ChordQuality>(cg_quality_combo_->currentData().toInt());
        cp.follow_song_scale = cg_follow_song_->isChecked();
        cp.root_key = song_.root_key;
        cp.scale = song_.scale;
        cp.inversion = cg_inversion_spin_->value();
        cp.drop2 = cg_drop2_check_->isChecked();
        cp.octave_shift = cg_octave_spin_->value();
        cp.strum_ticks = cg_strum_spin_->value();
        cp.strum_down = cg_strum_down_check_->isChecked();
        chain.add(std::make_unique<ChordGeneratorProcessor>(cp));
    }

    if (arp_group_->isChecked()) {
        ArpParams ap;
        ap.mode = static_cast<ArpMode>(arp_mode_combo_->currentData().toInt());
        ap.step_ticks = arp_rate_combo_->currentData().toLongLong();
        ap.octaves = arp_octaves_spin_->value();
        ap.gate = static_cast<double>(arp_gate_spin_->value()) / 100.0;
        ap.latch = arp_latch_check_->isChecked();
        bool ok = false;
        const uint mask = arp_mask_edit_->text().toUInt(&ok, 16);
        ap.step_mask = ok ? static_cast<uint16_t>(mask & 0xFFFFu) : static_cast<uint16_t>(0xFFFFu);
        chain.add(std::make_unique<ArpeggiatorProcessor>(ap));
    }

    updateCountsAndPreview(*block);
    emit blockModified(current_block_id_);
}

void BlockInspectorWidget::updateCountsAndPreview(const MidiBlock& block) {
    const ProcessorContext ctx{song_.bpm, 0, song_.root_key, song_.scale};
    const auto rendered = block.renderEffectiveNotes(ctx);
    counts_label_->setText(
        QStringLiteral("Source: %1 | Rendered: %2")
            .arg(block.notes().size())
            .arg(rendered.size()));
    bake_btn_->setEnabled(!block.processors().empty());

    const std::string ascii = TrackerProjection::formatGridAscii(TrackerProjection::fromBlock(block));
    QString preview = QString::fromStdString(ascii);
    QStringList lines = preview.split(QLatin1Char('\n'));
    if (lines.size() > 34) {
        lines = lines.mid(0, 34);
        lines.append(QStringLiteral("... (truncated)"));
    }
    tracker_preview_->setPlainText(lines.join(QLatin1Char('\n')));
}

}  // namespace midiseq::gui
