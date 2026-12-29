#include "ProcessorEditorDialog.hpp"

#include "ParamCcBindingUi.hpp"
#include "ProcessorHelpContent.hpp"
#include "UndoCommands.hpp"
#include "midiseq/MidiProcessor.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTextBrowser>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <optional>

namespace midiseq::gui {

namespace {
std::optional<int> g_fx_help_font_px;
}

class ModPreviewWidget final : public QWidget {
public:
    explicit ModPreviewWidget(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedHeight(78);
        setMinimumWidth(260);
        setMouseTracking(true);
        setToolTip(QStringLiteral("1-cycle modulation preview (click or drag bars in Step 16 mode to edit)"));
    }

    void setParams(const MidiModulatorParams& p) {
        params_ = p;
        update();
    }

    void setStepEditedCallback(std::function<void(int, uint8_t)> cb) {
        on_step_edited_ = std::move(cb);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), QColor(22, 27, 35));
        p.setPen(QColor(60, 72, 88));
        p.drawRect(rect().adjusted(0, 0, -1, -1));

        // Midline guide
        p.setPen(QPen(QColor(46, 56, 70), 1, Qt::DashLine));
        const int mid_y = height() / 2;
        p.drawLine(2, mid_y, width() - 2, mid_y);

        const int w = std::max(1, width() - 8);
        const int h = std::max(1, height() - 8);
        if (params_.waveform == ModWaveform::Step16) {
            const double bar_w = static_cast<double>(w) / 16.0;
            for (int i = 0; i < 16; ++i) {
                const int val = std::clamp<int>(params_.step_values[static_cast<size_t>(i)], 0, 127);
                const double bh = (static_cast<double>(val) / 127.0) * h;
                const QRectF r(4.0 + i * bar_w + 1.0,
                               4.0 + h - bh,
                               std::max(2.0, bar_w - 2.0),
                               std::max(1.0, bh));
                p.fillRect(r, (i % 4 == 0) ? QColor(79, 195, 247) : QColor(48, 138, 184));
            }
            return;
        }

        p.setPen(QPen(QColor(79, 195, 247), 2.0));
        const int samples = std::max(64, w);
        QPointF prev;
        for (int i = 0; i <= samples; ++i) {
            const double ph = static_cast<double>(i) / static_cast<double>(samples) +
                              static_cast<double>(params_.phase_deg) / 360.0;
            const uint8_t val = MidiModulatorProcessor::evaluateValueAtPhase(params_, ph);
            const double x = 4.0 + (static_cast<double>(i) / static_cast<double>(samples)) * w;
            const double y = 4.0 + h - (static_cast<double>(val) / 127.0) * h;
            const QPointF cur(x, y);
            if (i > 0) {
                p.drawLine(prev, cur);
            }
            prev = cur;
        }
    }

    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton && params_.waveform == ModWaveform::Step16) {
            dragging_ = true;
            applyBarAt(ev->position());
        }
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        if (dragging_ && params_.waveform == ModWaveform::Step16) {
            applyBarAt(ev->position());
        }
    }

    void mouseReleaseEvent(QMouseEvent*) override {
        dragging_ = false;
    }

private:
    void applyBarAt(const QPointF& pos) {
        const int w = std::max(1, width() - 8);
        const int h = std::max(1, height() - 8);
        const int idx = std::clamp(static_cast<int>(((pos.x() - 4.0) / w) * 16.0), 0, 15);
        const double norm = std::clamp(1.0 - ((pos.y() - 4.0) / h), 0.0, 1.0);
        const uint8_t val = static_cast<uint8_t>(std::clamp(static_cast<int>(std::llround(norm * 127.0)), 0, 127));
        params_.step_values[static_cast<size_t>(idx)] = val;
        update();
        if (on_step_edited_) {
            on_step_edited_(idx, val);
        }
    }

    MidiModulatorParams params_;
    bool dragging_ = false;
    std::function<void(int, uint8_t)> on_step_edited_;
};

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
    combo->addItem(QStringLiteral("Diatonic 9th"), static_cast<int>(ChordQuality::Diatonic9th));
    combo->addItem(QStringLiteral("Diatonic Add9"), static_cast<int>(ChordQuality::DiatonicAdd9));
    combo->addItem(QStringLiteral("Maj9"), static_cast<int>(ChordQuality::Maj9));
    combo->addItem(QStringLiteral("Min9"), static_cast<int>(ChordQuality::Min9));
    combo->addItem(QStringLiteral("Dom9"), static_cast<int>(ChordQuality::Dom9));
    combo->addItem(QStringLiteral("Dom13"), static_cast<int>(ChordQuality::Dom13));
    combo->addItem(QStringLiteral("Min11"), static_cast<int>(ChordQuality::Min11));
    combo->addItem(QStringLiteral("6/9"), static_cast<int>(ChordQuality::SixNine));
    combo->addItem(QStringLiteral("9sus4"), static_cast<int>(ChordQuality::NineSus4));
    combo->addItem(QStringLiteral("m7b5"), static_cast<int>(ChordQuality::HalfDim7));
    combo->addItem(QStringLiteral("Dim7"), static_cast<int>(ChordQuality::Dim7));
    combo->addItem(QStringLiteral("7b9"), static_cast<int>(ChordQuality::Dom7b9));
    combo->addItem(QStringLiteral("7#9"), static_cast<int>(ChordQuality::Dom7Sharp9));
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

int findComboData(QComboBox* combo, int val, int fallback = 0) {
    const int idx = combo->findData(val);
    return (idx >= 0) ? idx : fallback;
}

QString pitchNumberToName(int pitch) {
    static constexpr const char* kKeys[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    const int p = std::clamp(pitch, 0, 127);
    return QStringLiteral("%1%2").arg(QLatin1String(kKeys[p % 12])).arg((p / 12) - 1);
}

void populateVoicingStyleCombo(QComboBox* combo) {
    for (int i = 0; i <= static_cast<int>(VoicingStyle::Quartal); ++i) {
        combo->addItem(QString::fromLatin1(voicingStyleName(static_cast<VoicingStyle>(i))), i);
    }
}

void populateVoiceLeadingCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("Off"), static_cast<int>(VoiceLeadingMode::Off));
    combo->addItem(QStringLiteral("Smooth (All Voices)"), static_cast<int>(VoiceLeadingMode::SmoothAll));
    combo->addItem(QStringLiteral("Smooth (Keep Bass)"), static_cast<int>(VoiceLeadingMode::SmoothKeepBass));
}

void populateVariationModeCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("Fixed"), static_cast<int>(VariationMode::Fixed));
    combo->addItem(QStringLiteral("Cycle Inversions"), static_cast<int>(VariationMode::CycleInversions));
    combo->addItem(QStringLiteral("Seeded Random"), static_cast<int>(VariationMode::SeededRandom));
}

void populateProgressionSourceCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("Preset"), static_cast<int>(ProgressionSource::Preset));
    combo->addItem(QStringLiteral("Markov Generator"), static_cast<int>(ProgressionSource::Markov));
    combo->addItem(QStringLiteral("Custom Degrees"), static_cast<int>(ProgressionSource::Custom));
}

void populateProgressionTriggerCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("Auto (Block Grid)"), static_cast<int>(ProgressionTriggerMode::AutoGrid));
    combo->addItem(QStringLiteral("Step on Input"), static_cast<int>(ProgressionTriggerMode::StepOnInput));
}

void populateProgressionPresetCombo(QComboBox* combo) {
    for (int i = 0; i <= static_cast<int>(ProgressionPreset::ElectronicaHypnotic); ++i) {
        combo->addItem(QString::fromLatin1(progressionPresetName(static_cast<ProgressionPreset>(i))), i);
    }
}

void populateProgressionRateCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("2 Bars (7680t)"), kPPQ * 8);
    combo->addItem(QStringLiteral("1 Bar (3840t)"), kPPQ * 4);
    combo->addItem(QStringLiteral("1/2 Bar (1920t)"), kPPQ * 2);
    combo->addItem(QStringLiteral("1/4 Bar (960t)"), kPPQ);
}

}  // namespace

ProcessorEditorDialog::ProcessorEditorDialog(Song& song,
                                             QUndoStack* undo_stack,
                                             BlockEditedCallback on_block_edited,
                                             QWidget* parent)
    : QDialog(parent, Qt::Tool),
      song_(song),
      undo_stack_(undo_stack),
      on_block_edited_(std::move(on_block_edited)) {
    setModal(false);
    setAttribute(Qt::WA_DeleteOnClose, false);
    setWindowTitle(QStringLiteral("MIDI Insert FX Editor"));
    resize(440, 460);
    buildUi();
}

void ProcessorEditorDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    // Top bar: Bypass toggle + title
    auto* header = new QHBoxLayout();
    enabled_check_ = new QCheckBox(QStringLiteral("Active"), this);
    enabled_check_->setChecked(true);
    enabled_check_->setToolTip(QStringLiteral("Enable or bypass this MIDI processor slot"));
    title_label_ = new QLabel(QStringLiteral("FX: (none)"), this);
    title_label_->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 13px;"));
    header->addWidget(enabled_check_);
    header->addSpacing(8);
    header->addWidget(title_label_, 1);
    help_btn_ = new QPushButton(QStringLiteral("?"), this);
    help_btn_->setObjectName(QStringLiteral("fxHelpButton"));
    help_btn_->setFixedSize(26, 26);
    help_btn_->setStyleSheet(QStringLiteral(
        "QPushButton { font-weight: bold; font-size: 13px; border-radius: 13px; "
        "border: 1px solid #6c7a89; padding: 0; }"
        "QPushButton:hover { background-color: #2e86c1; color: white; border-color: #1b4f72; }"));
    help_btn_->setToolTip(QStringLiteral("Show detailed guide for this MIDI FX and all parameters (F1)"));
    connect(help_btn_, &QPushButton::clicked, this, &ProcessorEditorDialog::showHelpDialog);
    header->addWidget(help_btn_);
    root->addLayout(header);

    stack_ = new QStackedWidget(this);
    root->addWidget(stack_, 1);

    // Page 0: Empty
    empty_label_ = new QLabel(QStringLiteral("No FX slot selected."), stack_);
    empty_label_->setAlignment(Qt::AlignCenter);
    empty_label_->setStyleSheet(QStringLiteral("color: #777;"));
    stack_->addWidget(empty_label_);

    // Page 1: Scale Quantizer
    auto* sq_page = new QWidget(stack_);
    auto* sq_form = new QFormLayout(sq_page);
    sq_follow_song_ = new QCheckBox(QStringLiteral("Follow Song Scale"), sq_page);
    sq_follow_song_->setToolTip(QStringLiteral("Use the global song root key and scale mode"));
    sq_root_combo_ = new QComboBox(sq_page);
    populateKeyCombo(sq_root_combo_);
    sq_root_combo_->setToolTip(QStringLiteral("Root key for this Scale Quantizer"));
    sq_scale_combo_ = new QComboBox(sq_page);
    populateScaleCombo(sq_scale_combo_);
    sq_scale_combo_->setToolTip(QStringLiteral("Scale mode for this Scale Quantizer"));
    const QString kSq = QStringLiteral("ScaleQuantizer");
    addBindableCheckRow(sq_form, kSq, QStringLiteral("follow_song_scale"), sq_follow_song_);
    addBindableRow(sq_form, kSq, QStringLiteral("root_key"), QStringLiteral("Root Key:"), sq_root_combo_);
    addBindableRow(sq_form, kSq, QStringLiteral("scale"), QStringLiteral("Scale:"), sq_scale_combo_);
    stack_->addWidget(sq_page);

    // Page 2: Chord Generator
    auto* cg_page = new QWidget(stack_);
    auto* cg_form = new QFormLayout(cg_page);
    cg_quality_combo_ = new QComboBox(cg_page);
    populateChordQualityCombo(cg_quality_combo_);
    cg_quality_combo_->setToolTip(QStringLiteral("Chord voicing quality generated from each input note"));
    cg_follow_song_ = new QCheckBox(QStringLiteral("Follow Song Scale"), cg_page);
    cg_follow_song_->setToolTip(QStringLiteral("Use the global song root key and scale mode"));
    cg_root_combo_ = new QComboBox(cg_page);
    populateKeyCombo(cg_root_combo_);
    cg_root_combo_->setToolTip(QStringLiteral("Root key for diatonic chord generation"));
    cg_scale_combo_ = new QComboBox(cg_page);
    populateScaleCombo(cg_scale_combo_);
    cg_scale_combo_->setToolTip(QStringLiteral("Scale mode for diatonic chord generation"));
    cg_inversion_spin_ = new QSpinBox(cg_page);
    cg_inversion_spin_->setRange(-2, 3);
    cg_inversion_spin_->setToolTip(QStringLiteral("Chord inversion offset (-2 to +3)"));
    cg_drop2_check_ = new QCheckBox(QStringLiteral("Drop-2 Voicing"), cg_page);
    cg_drop2_check_->setToolTip(QStringLiteral("Drop the second-highest chord tone down one octave"));
    cg_octave_spin_ = new QSpinBox(cg_page);
    cg_octave_spin_->setRange(-3, 3);
    cg_octave_spin_->setToolTip(QStringLiteral("Transpose generated chord by octaves (-3 to +3)"));
    cg_strum_spin_ = new QSpinBox(cg_page);
    cg_strum_spin_->setRange(0, 240);
    cg_strum_spin_->setSingleStep(5);
    cg_strum_spin_->setToolTip(QStringLiteral("Stagger delay in ticks between consecutive chord tones"));
    cg_strum_down_check_ = new QCheckBox(QStringLiteral("Strum Down"), cg_page);
    cg_strum_down_check_->setToolTip(QStringLiteral("Strum chord tones from highest to lowest pitch"));
    const QString kCg = QStringLiteral("ChordGenerator");
    addBindableRow(cg_form, kCg, QStringLiteral("quality"), QStringLiteral("Chord Quality:"), cg_quality_combo_);
    addBindableCheckRow(cg_form, kCg, QStringLiteral("follow_song_scale"), cg_follow_song_);
    addBindableRow(cg_form, kCg, QStringLiteral("root_key"), QStringLiteral("Root Key:"), cg_root_combo_);
    addBindableRow(cg_form, kCg, QStringLiteral("scale"), QStringLiteral("Scale:"), cg_scale_combo_);
    addBindableRow(cg_form, kCg, QStringLiteral("inversion"), QStringLiteral("Inversion:"), cg_inversion_spin_);
    addBindableCheckRow(cg_form, kCg, QStringLiteral("drop2"), cg_drop2_check_);
    addBindableRow(cg_form, kCg, QStringLiteral("octave_shift"), QStringLiteral("Octave Shift:"), cg_octave_spin_);
    addBindableRow(cg_form, kCg, QStringLiteral("strum_ticks"), QStringLiteral("Strum (ticks):"), cg_strum_spin_);
    addBindableCheckRow(cg_form, kCg, QStringLiteral("strum_down"), cg_strum_down_check_);
    stack_->addWidget(cg_page);

    // Page 3: Arpeggiator
    auto* arp_page = new QWidget(stack_);
    auto* arp_layout = new QVBoxLayout(arp_page);
    auto* arp_form = new QFormLayout();
    arp_mode_combo_ = new QComboBox(arp_page);
    populateArpModeCombo(arp_mode_combo_);
    arp_mode_combo_->setToolTip(QStringLiteral("Arpeggiator note playback pattern"));
    arp_rate_combo_ = new QComboBox(arp_page);
    populateArpRateCombo(arp_rate_combo_);
    arp_rate_combo_->setToolTip(QStringLiteral("Arpeggiator rhythmic step rate"));
    arp_octaves_spin_ = new QSpinBox(arp_page);
    arp_octaves_spin_->setRange(1, 4);
    arp_octaves_spin_->setToolTip(QStringLiteral("Number of octaves spanned by the arpeggio (1-4)"));
    arp_gate_spin_ = new QSpinBox(arp_page);
    arp_gate_spin_->setRange(5, 100);
    arp_gate_spin_->setSuffix(QStringLiteral("%"));
    arp_gate_spin_->setToolTip(QStringLiteral("Note duration ratio relative to each step (5-100%)"));
    arp_latch_check_ = new QCheckBox(QStringLiteral("Latch Notes"), arp_page);
    arp_latch_check_->setToolTip(QStringLiteral("Hold input notes until replaced by new input"));
    arp_vel_spin_ = new QSpinBox(arp_page);
    arp_vel_spin_->setRange(0, 127);
    arp_vel_spin_->setSpecialValueText(QStringLiteral("Input"));
    arp_vel_spin_->setToolTip(QStringLiteral("Fixed velocity for arpeggiated notes (0 / Input keeps source velocity)"));
    arp_seed_spin_ = new QSpinBox(arp_page);
    arp_seed_spin_->setRange(0, 999999);
    arp_seed_spin_->setToolTip(QStringLiteral("Deterministic random seed for Random arpeggio mode"));
    const QString kArp = QStringLiteral("Arpeggiator");
    addBindableRow(arp_form, kArp, QStringLiteral("mode"), QStringLiteral("Mode:"), arp_mode_combo_);
    addBindableRow(arp_form, kArp, QStringLiteral("step_ticks"), QStringLiteral("Rate:"), arp_rate_combo_);
    addBindableRow(arp_form, kArp, QStringLiteral("octaves"), QStringLiteral("Octaves:"), arp_octaves_spin_);
    addBindableRow(arp_form, kArp, QStringLiteral("gate_pct"), QStringLiteral("Gate:"), arp_gate_spin_);
    addBindableCheckRow(arp_form, kArp, QStringLiteral("latch"), arp_latch_check_);
    addBindableRow(arp_form, kArp, QStringLiteral("velocity_override"), QStringLiteral("Velocity:"), arp_vel_spin_);
    addBindableRow(arp_form, kArp, QStringLiteral("random_seed"), QStringLiteral("Random Seed:"), arp_seed_spin_);
    arp_layout->addLayout(arp_form);

    // 16-Step Rhythm Mask visual button grid
    auto* mask_group = new QGroupBox(QStringLiteral("16-Step Rhythm Mask"), arp_page);
    auto* mask_vbox = new QVBoxLayout(mask_group);
    auto* grid = new QGridLayout();
    grid->setSpacing(3);
    for (int i = 0; i < 16; ++i) {
        auto* btn = new QPushButton(QString::number(i + 1), mask_group);
        btn->setCheckable(true);
        btn->setChecked(true);
        btn->setFixedSize(36, 26);
        btn->setToolTip(QStringLiteral("Toggle arpeggio step %1 active/rest").arg(i + 1));
        const bool beat_start = (i % 4 == 0);
        btn->setStyleSheet(QStringLiteral(
            "QPushButton { font-size: 10px; font-weight: %1; padding: 0; }"
            "QPushButton:checked { background-color: #2e86c1; color: white; border: 1px solid #1b4f72; }")
                               .arg(beat_start ? QStringLiteral("bold") : QStringLiteral("normal")));
        arp_step_btns_[static_cast<size_t>(i)] = btn;
        grid->addWidget(btn, i / 8, i % 8);
        connect(btn, &QPushButton::toggled, this, [this] {
            if (reloading_) return;
            const uint16_t mask = readStepMaskFromButtons();
            {
                QSignalBlocker sb(arp_mask_edit_);
                arp_mask_edit_->setText(QStringLiteral("%1").arg(mask, 4, 16, QLatin1Char('0')).toUpper());
            }
            applyMutation(QStringLiteral("Edit Arp Step Mask"));
        });
    }
    mask_vbox->addLayout(grid);

    auto* mask_row = new QHBoxLayout();
    mask_row->addWidget(new QLabel(QStringLiteral("Hex:"), mask_group));
    arp_mask_edit_ = new QLineEdit(QStringLiteral("FFFF"), mask_group);
    arp_mask_edit_->setMaxLength(4);
    arp_mask_edit_->setMaximumWidth(64);
    arp_mask_edit_->setToolTip(QStringLiteral("16-bit hexadecimal rhythm mask (e.g. FFFF = all steps active)"));
    mask_row->addWidget(arp_mask_edit_);

    auto* all_btn = new QPushButton(QStringLiteral("All"), mask_group);
    all_btn->setToolTip(QStringLiteral("Enable all 16 rhythm steps (FFFF)"));
    auto* odd_btn = new QPushButton(QStringLiteral("Odd"), mask_group);
    odd_btn->setToolTip(QStringLiteral("Enable odd rhythm steps only (5555)"));
    auto* sync_btn = new QPushButton(QStringLiteral("Sync"), mask_group);
    sync_btn->setToolTip(QStringLiteral("Apply a syncopated 16-step rhythm mask"));
    all_btn->setMaximumWidth(44);
    odd_btn->setMaximumWidth(44);
    sync_btn->setMaximumWidth(48);
    mask_row->addWidget(all_btn);
    mask_row->addWidget(odd_btn);
    mask_row->addWidget(sync_btn);
    mask_row->addStretch(1);
    mask_vbox->addLayout(mask_row);
    arp_layout->addWidget(mask_group);
    stack_->addWidget(arp_page);

    // Footer close button
    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    auto* close_btn = new QPushButton(QStringLiteral("Close"), this);
    close_btn->setToolTip(QStringLiteral("Close this processor parameter editor"));
    connect(close_btn, &QPushButton::clicked, this, &QDialog::hide);
    footer->addWidget(close_btn);
    root->addLayout(footer);

    // Wire signals
    connect(enabled_check_, &QCheckBox::toggled, this, [this] {
        applyMutation(QStringLiteral("Toggle FX Bypass"));
    });

    connect(sq_follow_song_, &QCheckBox::toggled, this, [this](bool follow) {
        sq_root_combo_->setEnabled(!follow);
        sq_scale_combo_->setEnabled(!follow);
        applyMutation(QStringLiteral("Edit Scale Quantizer"));
    });
    connect(sq_root_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Scale Quantizer"));
    });
    connect(sq_scale_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Scale Quantizer"));
    });

    connect(cg_quality_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Generator"));
    });
    connect(cg_follow_song_, &QCheckBox::toggled, this, [this](bool follow) {
        cg_root_combo_->setEnabled(!follow);
        cg_scale_combo_->setEnabled(!follow);
        applyMutation(QStringLiteral("Edit Chord Generator"));
    });
    connect(cg_root_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Generator"));
    });
    connect(cg_scale_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Generator"));
    });
    connect(cg_inversion_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Generator"));
    });
    connect(cg_drop2_check_, &QCheckBox::toggled, this, [this] {
        applyMutation(QStringLiteral("Edit Chord Generator"));
    });
    connect(cg_octave_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Generator"));
    });
    connect(cg_strum_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Generator"));
    });
    connect(cg_strum_down_check_, &QCheckBox::toggled, this, [this] {
        applyMutation(QStringLiteral("Edit Chord Generator"));
    });

    connect(arp_mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Arpeggiator"));
    });
    connect(arp_rate_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Arpeggiator"));
    });
    connect(arp_octaves_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Arpeggiator"));
    });
    connect(arp_gate_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Arpeggiator"));
    });
    connect(arp_latch_check_, &QCheckBox::toggled, this, [this] {
        applyMutation(QStringLiteral("Edit Arpeggiator"));
    });
    connect(arp_vel_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Arpeggiator"));
    });
    connect(arp_seed_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Arpeggiator"));
    });
    connect(arp_mask_edit_, &QLineEdit::editingFinished, this, [this] {
        if (reloading_) return;
        bool ok = false;
        const uint val = arp_mask_edit_->text().toUInt(&ok, 16);
        const uint16_t mask = ok ? static_cast<uint16_t>(val & 0xFFFFu) : static_cast<uint16_t>(0xFFFFu);
        setStepMaskControls(mask);
        applyMutation(QStringLiteral("Edit Arp Step Mask"));
    });

    auto applyQuickMask = [this](uint16_t mask) {
        if (reloading_) return;
        setStepMaskControls(mask);
        applyMutation(QStringLiteral("Edit Arp Step Mask"));
    };
    connect(all_btn, &QPushButton::clicked, this, [applyQuickMask] { applyQuickMask(0xFFFFu); });
    connect(odd_btn, &QPushButton::clicked, this, [applyQuickMask] { applyQuickMask(0x5555u); });
    connect(sync_btn, &QPushButton::clicked, this, [applyQuickMask] { applyQuickMask(0xEBEBu); });

    // Page 4: Chord Variation
    auto* cv_page = new QWidget(stack_);
    auto* cv_form = new QFormLayout(cv_page);
    cv_style_combo_ = new QComboBox(cv_page);
    populateVoicingStyleCombo(cv_style_combo_);
    cv_style_combo_->setToolTip(QStringLiteral("Chord voicing / fingering algorithm (keeps chord pitch classes)"));

    cv_vl_combo_ = new QComboBox(cv_page);
    populateVoiceLeadingCombo(cv_vl_combo_);
    cv_vl_combo_->setToolTip(QStringLiteral("Voice-leading mode minimizing movement from the previous chord"));

    cv_var_combo_ = new QComboBox(cv_page);
    populateVariationModeCombo(cv_var_combo_);
    cv_var_combo_->setToolTip(QStringLiteral("How fingerings vary across consecutive chords"));

    cv_inv_spin_ = new QSpinBox(cv_page);
    cv_inv_spin_->setRange(-3, 3);
    cv_inv_spin_->setToolTip(QStringLiteral("Base inversion or fingering variation offset (-3 to +3)"));

    auto* range_row = new QHBoxLayout();
    cv_min_pitch_spin_ = new QSpinBox(cv_page);
    cv_min_pitch_spin_->setRange(0, 127);
    cv_min_pitch_spin_->setToolTip(QStringLiteral("Lowest target MIDI pitch for voicing range (0-127)"));
    cv_max_pitch_spin_ = new QSpinBox(cv_page);
    cv_max_pitch_spin_->setRange(0, 127);
    cv_max_pitch_spin_->setToolTip(QStringLiteral("Highest target MIDI pitch / top-note ceiling (0-127)"));
    cv_range_label_ = new QLabel(QStringLiteral("C3 – G5"), cv_page);
    cv_range_label_->setStyleSheet(QStringLiteral("color: #555;"));
    const QString kCv = QStringLiteral("ChordVariation");
    range_row->addWidget(makeBindLabel(kCv, QStringLiteral("min_pitch"), QStringLiteral("Min:"), cv_page));
    range_row->addWidget(cv_min_pitch_spin_);
    range_row->addWidget(makeBindLabel(kCv, QStringLiteral("max_pitch"), QStringLiteral("Max:"), cv_page));
    range_row->addWidget(cv_max_pitch_spin_);
    range_row->addWidget(cv_range_label_, 1);

    auto* fret_row = new QHBoxLayout();
    cv_guitar_min_fret_spin_ = new QSpinBox(cv_page);
    cv_guitar_min_fret_spin_->setRange(0, 15);
    cv_guitar_min_fret_spin_->setToolTip(QStringLiteral("Minimum guitar fret position (0 allows open strings)"));
    cv_guitar_max_fret_spin_ = new QSpinBox(cv_page);
    cv_guitar_max_fret_spin_->setRange(3, 20);
    cv_guitar_max_fret_spin_->setToolTip(QStringLiteral("Maximum guitar fret position (span capped at 4 frets)"));
    fret_row->addWidget(makeBindLabel(kCv, QStringLiteral("guitar_min_fret"), QStringLiteral("Min:"), cv_page));
    fret_row->addWidget(cv_guitar_min_fret_spin_);
    fret_row->addWidget(makeBindLabel(kCv, QStringLiteral("guitar_max_fret"), QStringLiteral("Max:"), cv_page));
    fret_row->addWidget(cv_guitar_max_fret_spin_);
    fret_row->addStretch(1);

    cv_cluster_spin_ = new QSpinBox(cv_page);
    cv_cluster_spin_->setRange(0, 60);
    cv_cluster_spin_->setSingleStep(5);
    cv_cluster_spin_->setSpecialValueText(QStringLiteral("0 (Exact)"));
    cv_cluster_spin_->setToolTip(QStringLiteral("Time window in ticks to group near-simultaneous chord notes (0 = exact tick)"));

    cv_strum_spin_ = new QSpinBox(cv_page);
    cv_strum_spin_->setRange(0, 240);
    cv_strum_spin_->setSingleStep(5);
    cv_strum_spin_->setToolTip(QStringLiteral("Stagger delay in ticks between consecutive voiced chord tones"));

    cv_strum_down_check_ = new QCheckBox(QStringLiteral("Strum Down"), cv_page);
    cv_strum_down_check_->setToolTip(QStringLiteral("Emit strummed chord tones from highest to lowest pitch"));

    cv_seed_spin_ = new QSpinBox(cv_page);
    cv_seed_spin_->setRange(0, 999999);
    cv_seed_spin_->setToolTip(QStringLiteral("Deterministic random seed for Seeded Random variation mode"));

    addBindableRow(cv_form, kCv, QStringLiteral("style"), QStringLiteral("Voicing Style:"), cv_style_combo_);
    addBindableRow(cv_form, kCv, QStringLiteral("voice_leading"), QStringLiteral("Voice Leading:"), cv_vl_combo_);
    addBindableRow(cv_form, kCv, QStringLiteral("variation_mode"), QStringLiteral("Variation:"), cv_var_combo_);
    addBindableRow(cv_form, kCv, QStringLiteral("inversion_offset"), QStringLiteral("Inversion Offset:"), cv_inv_spin_);
    cv_form->addRow(QStringLiteral("Pitch Range:"), range_row);
    cv_form->addRow(QStringLiteral("Guitar Frets:"), fret_row);
    addBindableRow(cv_form, kCv, QStringLiteral("cluster_window_ticks"), QStringLiteral("Cluster Window (t):"), cv_cluster_spin_);
    addBindableRow(cv_form, kCv, QStringLiteral("strum_ticks"), QStringLiteral("Strum (ticks):"), cv_strum_spin_);
    addBindableCheckRow(cv_form, kCv, QStringLiteral("strum_down"), cv_strum_down_check_);
    addBindableRow(cv_form, kCv, QStringLiteral("random_seed"), QStringLiteral("Random Seed:"), cv_seed_spin_);
    stack_->addWidget(cv_page);

    connect(cv_style_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        updateChordVariationUiState();
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_vl_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_var_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        updateChordVariationUiState();
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_inv_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_min_pitch_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        updateChordVariationUiState();
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_max_pitch_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        updateChordVariationUiState();
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_guitar_min_fret_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_guitar_max_fret_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_cluster_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_strum_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_strum_down_check_, &QCheckBox::toggled, this, [this] {
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });
    connect(cv_seed_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        applyMutation(QStringLiteral("Edit Chord Variation"));
    });

    // Page 5: Chord Progression
    auto* cp_page = new QWidget(stack_);
    auto* cp_form = new QFormLayout(cp_page);
    cp_source_combo_ = new QComboBox(cp_page);
    populateProgressionSourceCombo(cp_source_combo_);
    cp_source_combo_->setToolTip(QStringLiteral("Source of chord root sequence (Preset, Markov, or Custom degrees)"));

    cp_trigger_combo_ = new QComboBox(cp_page);
    populateProgressionTriggerCombo(cp_trigger_combo_);
    cp_trigger_combo_->setToolTip(QStringLiteral("Auto generates roots on block grid; Step advances on each incoming note"));

    cp_preset_combo_ = new QComboBox(cp_page);
    populateProgressionPresetCombo(cp_preset_combo_);
    cp_preset_combo_->setToolTip(QStringLiteral("Classic chord progression template"));

    cp_custom_edit_ = new QLineEdit(cp_page);
    cp_custom_edit_->setPlaceholderText(QStringLiteral("e.g. 1 5 6 4 or I bVII IV -"));
    cp_custom_edit_->setToolTip(QStringLiteral("Space-separated scale degrees (1-7, I-VII, b7, #4, - rest, . repeat)"));

    cp_preview_label_ = new QLabel(QStringLiteral("C3 → G3 → A3 → F3"), cp_page);
    cp_preview_label_->setStyleSheet(QStringLiteral("font-family: monospace; color: #1b4f72;"));
    cp_preview_label_->setWordWrap(true);

    cp_follow_song_check_ = new QCheckBox(QStringLiteral("Follow Song Scale"), cp_page);
    cp_follow_song_check_->setToolTip(QStringLiteral("Follow the global song root key and scale mode"));

    cp_root_combo_ = new QComboBox(cp_page);
    populateKeyCombo(cp_root_combo_);
    cp_root_combo_->setToolTip(QStringLiteral("Custom root key for progression degrees"));

    cp_scale_combo_ = new QComboBox(cp_page);
    populateScaleCombo(cp_scale_combo_);
    cp_scale_combo_->setToolTip(QStringLiteral("Custom scale mode for progression degrees"));

    cp_rate_combo_ = new QComboBox(cp_page);
    populateProgressionRateCombo(cp_rate_combo_);
    cp_rate_combo_->setToolTip(QStringLiteral("Duration of each chord step in Auto (Block Grid) mode"));

    const QString kCp = QStringLiteral("ChordProgression");
    auto* cp_gv_row = new QHBoxLayout();
    cp_gate_spin_ = new QSpinBox(cp_page);
    cp_gate_spin_->setRange(25, 100);
    cp_gate_spin_->setSuffix(QStringLiteral("%"));
    cp_gate_spin_->setToolTip(QStringLiteral("Note duration ratio per step in Auto mode (25-100%)"));
    cp_vel_spin_ = new QSpinBox(cp_page);
    cp_vel_spin_->setRange(1, 127);
    cp_vel_spin_->setToolTip(QStringLiteral("Fixed velocity for generated root notes in Auto mode (1-127)"));
    cp_gv_row->addWidget(cp_gate_spin_);
    cp_gv_row->addWidget(makeBindLabel(kCp, QStringLiteral("velocity"), QStringLiteral("Vel:"), cp_page));
    cp_gv_row->addWidget(cp_vel_spin_);
    cp_gv_row->addStretch(1);

    cp_octave_spin_ = new QSpinBox(cp_page);
    cp_octave_spin_->setRange(1, 6);
    cp_octave_spin_->setToolTip(QStringLiteral("Base octave for generated root notes (3 = C3)"));

    auto* cp_mk_row = new QHBoxLayout();
    cp_markov_len_spin_ = new QSpinBox(cp_page);
    cp_markov_len_spin_->setRange(2, 16);
    cp_markov_len_spin_->setToolTip(QStringLiteral("Number of steps generated by the Markov engine (2-16)"));
    cp_markov_tension_spin_ = new QSpinBox(cp_page);
    cp_markov_tension_spin_->setRange(0, 100);
    cp_markov_tension_spin_->setSuffix(QStringLiteral("%"));
    cp_markov_tension_spin_->setToolTip(QStringLiteral("Likelihood of deceptive or borrowed chord moves (0-100%)"));
    cp_mk_row->addWidget(cp_markov_len_spin_);
    cp_mk_row->addWidget(makeBindLabel(kCp, QStringLiteral("markov_tension"), QStringLiteral("Tension:"), cp_page));
    cp_mk_row->addWidget(cp_markov_tension_spin_);
    cp_mk_row->addStretch(1);

    auto* cp_seed_row = new QHBoxLayout();
    cp_seed_spin_ = new QSpinBox(cp_page);
    cp_seed_spin_->setRange(0, 999999);
    cp_seed_spin_->setToolTip(QStringLiteral("Deterministic random seed for Markov progression generation"));
    cp_roll_btn_ = new QPushButton(QStringLiteral("Roll"), cp_page);
    cp_roll_btn_->setToolTip(QStringLiteral("Pick a new seed to generate another functional chord progression"));
    cp_seed_row->addWidget(cp_seed_spin_, 1);
    cp_seed_row->addWidget(cp_roll_btn_);

    addBindableRow(cp_form, kCp, QStringLiteral("source"), QStringLiteral("Source:"), cp_source_combo_);
    addBindableRow(cp_form, kCp, QStringLiteral("trigger_mode"), QStringLiteral("Trigger Mode:"), cp_trigger_combo_);
    addBindableRow(cp_form, kCp, QStringLiteral("preset"), QStringLiteral("Preset:"), cp_preset_combo_);
    cp_form->addRow(QStringLiteral("Custom Degrees:"), cp_custom_edit_);
    cp_form->addRow(QStringLiteral("Preview:"), cp_preview_label_);
    addBindableCheckRow(cp_form, kCp, QStringLiteral("follow_song_scale"), cp_follow_song_check_);
    addBindableRow(cp_form, kCp, QStringLiteral("root_key"), QStringLiteral("Root Key:"), cp_root_combo_);
    addBindableRow(cp_form, kCp, QStringLiteral("scale"), QStringLiteral("Scale:"), cp_scale_combo_);
    addBindableRow(cp_form, kCp, QStringLiteral("chord_ticks"), QStringLiteral("Chord Rate:"), cp_rate_combo_);
    cp_form->addRow(makeBindLabel(kCp, QStringLiteral("gate_pct"), QStringLiteral("Gate:"), cp_page), cp_gv_row);
    addBindableRow(cp_form, kCp, QStringLiteral("base_octave"), QStringLiteral("Base Octave:"), cp_octave_spin_);
    cp_form->addRow(makeBindLabel(kCp, QStringLiteral("markov_length"), QStringLiteral("Markov Steps:"), cp_page), cp_mk_row);
    cp_form->addRow(makeBindLabel(kCp, QStringLiteral("random_seed"), QStringLiteral("Random Seed:"), cp_page), cp_seed_row);
    stack_->addWidget(cp_page);

    auto onCpEdited = [this] {
        updateChordProgressionUiState();
        applyMutation(QStringLiteral("Edit Chord Progression"));
    };
    connect(cp_source_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onCpEdited);
    connect(cp_trigger_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onCpEdited);
    connect(cp_preset_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onCpEdited);
    connect(cp_custom_edit_, &QLineEdit::editingFinished, this, onCpEdited);
    connect(cp_follow_song_check_, &QCheckBox::toggled, this, onCpEdited);
    connect(cp_root_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onCpEdited);
    connect(cp_scale_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onCpEdited);
    connect(cp_rate_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onCpEdited);
    connect(cp_gate_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCpEdited);
    connect(cp_vel_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCpEdited);
    connect(cp_octave_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCpEdited);
    connect(cp_markov_len_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCpEdited);
    connect(cp_markov_tension_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCpEdited);
    connect(cp_seed_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCpEdited);
    connect(cp_roll_btn_, &QPushButton::clicked, this, [this] {
        const int next_seed = (cp_seed_spin_->value() * 1103515245 + 12345) & 0x7FFFF;
        cp_seed_spin_->setValue(next_seed == cp_seed_spin_->value() ? (next_seed + 1) : next_seed);
    });

    // Page 6: Drum Pattern
    auto* dp_page = new QWidget(stack_);
    auto* dp_root = new QVBoxLayout(dp_page);
    dp_root->setContentsMargins(2, 2, 2, 2);
    dp_root->setSpacing(6);

    // Group 1: Source & Feel
    auto* dp_src_group = new QGroupBox(QStringLiteral("Source & Feel"), dp_page);
    auto* dp_src_layout = new QVBoxLayout(dp_src_group);
    dp_src_layout->setSpacing(4);

    auto* dp_r1 = new QHBoxLayout();
    dp_source_combo_ = new QComboBox(dp_src_group);
    dp_source_combo_->addItem(QStringLiteral("Preset"), static_cast<int>(DrumSource::Preset));
    dp_source_combo_->addItem(QStringLiteral("Euclidean"), static_cast<int>(DrumSource::Euclidean));
    dp_source_combo_->addItem(QStringLiteral("Custom"), static_cast<int>(DrumSource::Custom));
    dp_source_combo_->setToolTip(QStringLiteral("Drum pattern generation source: Preset, Euclidean, or Custom 6x16 grid"));

    dp_preset_combo_ = new QComboBox(dp_src_group);
    for (int i = 0; i <= static_cast<int>(DrumPreset::MetalDoubleKick); ++i) {
        dp_preset_combo_->addItem(QLatin1String(drumPresetName(static_cast<DrumPreset>(i))), i);
    }
    dp_preset_combo_->setToolTip(QStringLiteral("Select a genre rhythm weight template (12 presets)"));

    dp_feel_combo_ = new QComboBox(dp_src_group);
    for (int i = 0; i <= static_cast<int>(DrumTimeFeel::Triplet12); ++i) {
        dp_feel_combo_->addItem(QLatin1String(drumTimeFeelName(static_cast<DrumTimeFeel>(i))), i);
    }
    dp_feel_combo_->setToolTip(QStringLiteral("Time feel subdivision: 16th, Half-Time, Double-Time, or 12-step Triplet"));

    dp_input_combo_ = new QComboBox(dp_src_group);
    dp_input_combo_->addItem(QStringLiteral("Layer"), static_cast<int>(DrumInputMode::Layer));
    dp_input_combo_->addItem(QStringLiteral("Replace"), static_cast<int>(DrumInputMode::Replace));
    dp_input_combo_->setToolTip(QStringLiteral("Layer keeps hand-written Block notes alongside generated drums; Replace suppresses them"));

    dp_force_ch10_check_ = new QCheckBox(QStringLiteral("Ch 10"), dp_src_group);
    dp_force_ch10_check_->setToolTip(QStringLiteral("Force output to GM/XG drum channel 10 (unchecked follows Block channel)"));

    const QString kDp = QStringLiteral("DrumPattern");
    dp_r1->addWidget(makeBindLabel(kDp, QStringLiteral("source"), QStringLiteral("Src:"), dp_src_group));
    dp_r1->addWidget(dp_source_combo_);
    dp_r1->addWidget(makeBindLabel(kDp, QStringLiteral("preset"), QStringLiteral("Pr:"), dp_src_group));
    dp_r1->addWidget(dp_preset_combo_, 1);
    dp_r1->addWidget(makeBindLabel(kDp, QStringLiteral("time_feel"), QStringLiteral("Feel:"), dp_src_group));
    dp_r1->addWidget(dp_feel_combo_);
    dp_r1->addWidget(makeBindLabel(kDp, QStringLiteral("input_mode"), QStringLiteral("In:"), dp_src_group));
    dp_r1->addWidget(dp_input_combo_);
    dp_r1->addWidget(dp_force_ch10_check_);
    dp_r1->addWidget(makeBindCheckBtn(kDp, QStringLiteral("force_channel_10"), dp_force_ch10_check_->text(), dp_src_group));
    dp_src_layout->addLayout(dp_r1);

    auto* dp_r2 = new QHBoxLayout();
    dp_kick_dens_spin_ = new QSpinBox(dp_src_group);
    dp_kick_dens_spin_->setRange(0, 100);
    dp_kick_dens_spin_->setSuffix(QStringLiteral("%"));
    dp_kick_dens_spin_->setToolTip(QStringLiteral("Kick density threshold for Preset mode (0-100%)"));

    dp_snare_dens_spin_ = new QSpinBox(dp_src_group);
    dp_snare_dens_spin_->setRange(0, 100);
    dp_snare_dens_spin_->setSuffix(QStringLiteral("%"));
    dp_snare_dens_spin_->setToolTip(QStringLiteral("Snare and Clap/Rim density threshold for Preset mode (0-100%)"));

    dp_hat_dens_spin_ = new QSpinBox(dp_src_group);
    dp_hat_dens_spin_->setRange(0, 100);
    dp_hat_dens_spin_->setSuffix(QStringLiteral("%"));
    dp_hat_dens_spin_->setToolTip(QStringLiteral("Hi-Hat and Ride/Perc density threshold for Preset mode (0-100%)"));

    dp_base_vel_spin_ = new QSpinBox(dp_src_group);
    dp_base_vel_spin_->setRange(1, 127);
    dp_base_vel_spin_->setToolTip(QStringLiteral("Base velocity for generated drum hits (1-127)"));

    dp_swing_spin_ = new QSpinBox(dp_src_group);
    dp_swing_spin_->setRange(50, 75);
    dp_swing_spin_->setSuffix(QStringLiteral("%"));
    dp_swing_spin_->setToolTip(QStringLiteral("Swing delay on off-beat subdivisions (50% straight - 75% heavy shuffle; ignored in 12-Triplet feel)"));

    dp_ghost_spin_ = new QSpinBox(dp_src_group);
    dp_ghost_spin_->setRange(0, 100);
    dp_ghost_spin_->setSuffix(QStringLiteral("%"));
    dp_ghost_spin_->setToolTip(QStringLiteral("Probability of adding soft snare ghost notes on weak subdivisions (0-100%)"));

    dp_r2->addWidget(makeBindLabel(kDp, QStringLiteral("kick_density"), QStringLiteral("K:"), dp_src_group));
    dp_r2->addWidget(dp_kick_dens_spin_);
    dp_r2->addWidget(makeBindLabel(kDp, QStringLiteral("snare_density"), QStringLiteral("S:"), dp_src_group));
    dp_r2->addWidget(dp_snare_dens_spin_);
    dp_r2->addWidget(makeBindLabel(kDp, QStringLiteral("hat_density"), QStringLiteral("H:"), dp_src_group));
    dp_r2->addWidget(dp_hat_dens_spin_);
    dp_r2->addWidget(makeBindLabel(kDp, QStringLiteral("base_velocity"), QStringLiteral("Vel:"), dp_src_group));
    dp_r2->addWidget(dp_base_vel_spin_);
    dp_r2->addWidget(makeBindLabel(kDp, QStringLiteral("swing_pct"), QStringLiteral("Sw:"), dp_src_group));
    dp_r2->addWidget(dp_swing_spin_);
    dp_r2->addWidget(makeBindLabel(kDp, QStringLiteral("ghost_amount"), QStringLiteral("Ghost:"), dp_src_group));
    dp_r2->addWidget(dp_ghost_spin_);
    dp_r2->addStretch(1);
    dp_src_layout->addLayout(dp_r2);
    dp_root->addWidget(dp_src_group);

    // Group 2: Fill, Physics & Humanize
    auto* dp_phys_group = new QGroupBox(QStringLiteral("Fill, Physics & Humanize"), dp_page);
    auto* dp_r3 = new QHBoxLayout(dp_phys_group);
    dp_r3->setSpacing(4);

    dp_fill_every_combo_ = new QComboBox(dp_phys_group);
    dp_fill_every_combo_->addItem(QStringLiteral("Off"), 0);
    dp_fill_every_combo_->addItem(QStringLiteral("2b"), 2);
    dp_fill_every_combo_->addItem(QStringLiteral("4b"), 4);
    dp_fill_every_combo_->addItem(QStringLiteral("8b"), 8);
    dp_fill_every_combo_->setToolTip(QStringLiteral("Insert an automatic tom/snare fill every N bars"));

    dp_fill_int_spin_ = new QSpinBox(dp_phys_group);
    dp_fill_int_spin_->setRange(0, 100);
    dp_fill_int_spin_->setSuffix(QStringLiteral("%"));
    dp_fill_int_spin_->setToolTip(QStringLiteral("Auto-fill intensity and length (60%+ uses half-bar fills)"));

    dp_crash_check_ = new QCheckBox(QStringLiteral("Crash"), dp_phys_group);
    dp_crash_check_->setToolTip(QStringLiteral("Trigger a Crash cymbal on beat 1 after each fill cycle"));

    dp_choke_check_ = new QCheckBox(QStringLiteral("Choke"), dp_phys_group);
    dp_choke_check_->setToolTip(QStringLiteral("Closed Hi-Hat immediately chokes any ringing Open Hi-Hat"));

    dp_hum_tick_spin_ = new QSpinBox(dp_phys_group);
    dp_hum_tick_spin_->setRange(0, 40);
    dp_hum_tick_spin_->setSuffix(QStringLiteral("t"));
    dp_hum_tick_spin_->setToolTip(QStringLiteral("Timing humanization jitter in ticks (0-40t, half range on Kick)"));

    dp_hum_vel_spin_ = new QSpinBox(dp_phys_group);
    dp_hum_vel_spin_->setRange(0, 30);
    dp_hum_vel_spin_->setToolTip(QStringLiteral("Velocity humanization jitter range (+/-0-30)"));

    dp_seed_spin_ = new QSpinBox(dp_phys_group);
    dp_seed_spin_->setRange(0, 999999);
    dp_seed_spin_->setToolTip(QStringLiteral("Deterministic random seed for ghost notes, fills, and humanization"));

    dp_roll_btn_ = new QPushButton(QStringLiteral("Roll"), dp_phys_group);
    dp_roll_btn_->setToolTip(QStringLiteral("Pick a new random seed for drum variations and fills"));

    dp_r3->addWidget(makeBindLabel(kDp, QStringLiteral("fill_every_bars"), QStringLiteral("Fill:"), dp_phys_group));
    dp_r3->addWidget(dp_fill_every_combo_);
    dp_r3->addWidget(makeBindLabel(kDp, QStringLiteral("fill_intensity"), QStringLiteral("Int:"), dp_phys_group));
    dp_r3->addWidget(dp_fill_int_spin_);
    dp_r3->addWidget(dp_crash_check_);
    dp_r3->addWidget(makeBindCheckBtn(kDp, QStringLiteral("crash_after_fill"), dp_crash_check_->text(), dp_phys_group));
    dp_r3->addWidget(dp_choke_check_);
    dp_r3->addWidget(makeBindCheckBtn(kDp, QStringLiteral("hihat_choke"), dp_choke_check_->text(), dp_phys_group));
    dp_r3->addWidget(makeBindLabel(kDp, QStringLiteral("humanize_ticks"), QStringLiteral("Hum:"), dp_phys_group));
    dp_r3->addWidget(dp_hum_tick_spin_);
    dp_r3->addWidget(makeBindLabel(kDp, QStringLiteral("humanize_vel"), QStringLiteral("V:"), dp_phys_group));
    dp_r3->addWidget(dp_hum_vel_spin_);
    dp_r3->addWidget(makeBindLabel(kDp, QStringLiteral("random_seed"), QStringLiteral("Seed:"), dp_phys_group));
    dp_r3->addWidget(dp_seed_spin_);
    dp_r3->addWidget(dp_roll_btn_);
    dp_root->addWidget(dp_phys_group);

    // Group 3: Euclidean Polymetric Controls
    auto* dp_eu_group = new QGroupBox(QStringLiteral("Euclidean Rhythm (per voice, 2-32 steps)"), dp_page);
    auto* dp_r4 = new QHBoxLayout(dp_eu_group);
    dp_euclid_voice_combo_ = new QComboBox(dp_eu_group);
    for (size_t v = 0; v < kNumDrumVoices; ++v) {
        dp_euclid_voice_combo_->addItem(QLatin1String(drumVoiceName(static_cast<DrumVoice>(v))),
                                        static_cast<int>(v));
    }
    dp_euclid_voice_combo_->setToolTip(QStringLiteral("Select which drum voice to configure Euclidean steps, pulses, and rotation"));

    dp_euclid_steps_spin_ = new QSpinBox(dp_eu_group);
    dp_euclid_steps_spin_->setRange(2, 32);
    dp_euclid_steps_spin_->setToolTip(QStringLiteral("Euclidean cycle length in steps (2-32, flows polymetrically across bars)"));

    dp_euclid_pulses_spin_ = new QSpinBox(dp_eu_group);
    dp_euclid_pulses_spin_->setRange(0, 32);
    dp_euclid_pulses_spin_->setToolTip(QStringLiteral("Number of evenly distributed hits within the Euclidean cycle"));

    dp_euclid_rot_spin_ = new QSpinBox(dp_eu_group);
    dp_euclid_rot_spin_->setRange(0, 31);
    dp_euclid_rot_spin_->setToolTip(QStringLiteral("Phase rotation offset for the Euclidean pattern"));

    dp_r4->addWidget(new QLabel(QStringLiteral("Voice:"), dp_eu_group));
    dp_r4->addWidget(dp_euclid_voice_combo_);
    dp_r4->addWidget(new QLabel(QStringLiteral("Steps:"), dp_eu_group));
    dp_r4->addWidget(dp_euclid_steps_spin_);
    dp_r4->addWidget(new QLabel(QStringLiteral("Pulses:"), dp_eu_group));
    dp_r4->addWidget(dp_euclid_pulses_spin_);
    dp_r4->addWidget(new QLabel(QStringLiteral("Rot:"), dp_eu_group));
    dp_r4->addWidget(dp_euclid_rot_spin_);
    dp_r4->addStretch(1);
    dp_root->addWidget(dp_eu_group);

    // Group 4: 6x16 Interactive Step Matrix
    auto* dp_grid_group = new QGroupBox(QStringLiteral("Pattern Grid (click cell to edit / copy to Custom)"), dp_page);
    auto* dp_grid_vbox = new QVBoxLayout(dp_grid_group);
    dp_grid_vbox->setSpacing(4);

    auto* dp_grid_top = new QHBoxLayout();
    dp_copy_custom_btn_ = new QPushButton(QStringLiteral("Copy to Custom"), dp_grid_group);
    dp_copy_custom_btn_->setToolTip(QStringLiteral("Copy the current Preset or Euclidean pattern into the editable Custom grid"));
    dp_clear_custom_btn_ = new QPushButton(QStringLiteral("Clear Custom"), dp_grid_group);
    dp_clear_custom_btn_->setToolTip(QStringLiteral("Clear all steps in the Custom grid and switch to Custom mode"));
    auto* dp_legend = new QLabel(QStringLiteral("· Ghost   ● Normal   ★ Accent"), dp_grid_group);
    dp_legend->setStyleSheet(QStringLiteral("color: #666; font-size: 11px;"));
    dp_grid_top->addWidget(dp_copy_custom_btn_);
    dp_grid_top->addWidget(dp_clear_custom_btn_);
    dp_grid_top->addStretch(1);
    dp_grid_top->addWidget(dp_legend);
    dp_grid_vbox->addLayout(dp_grid_top);

    auto* dp_matrix = new QGridLayout();
    dp_matrix->setHorizontalSpacing(2);
    dp_matrix->setVerticalSpacing(2);
    dp_matrix->addWidget(new QLabel(QStringLiteral("Voice"), dp_grid_group), 0, 0);
    dp_matrix->addWidget(new QLabel(QStringLiteral("M"), dp_grid_group), 0, 1, Qt::AlignCenter);
    dp_matrix->addWidget(new QLabel(QStringLiteral("Note"), dp_grid_group), 0, 2, Qt::AlignCenter);
    for (int s = 0; s < 16; ++s) {
        auto* slbl = new QLabel(QString::number(s + 1), dp_grid_group);
        slbl->setAlignment(Qt::AlignCenter);
        slbl->setStyleSheet((s % 4 == 0)
                                ? QStringLiteral("font-weight: bold; font-size: 10px;")
                                : QStringLiteral("color: #777; font-size: 10px;"));
        dp_matrix->addWidget(slbl, 0, 3 + s);
    }

    for (size_t v = 0; v < kNumDrumVoices; ++v) {
        const QString vname = QLatin1String(drumVoiceName(static_cast<DrumVoice>(v)));
        auto* vlbl = new QLabel(vname, dp_grid_group);
        vlbl->setFixedWidth(62);
        vlbl->setStyleSheet(QStringLiteral("font-size: 11px; font-weight: bold;"));
        dp_matrix->addWidget(vlbl, static_cast<int>(v) + 1, 0);

        auto* mbtn = new QPushButton(QStringLiteral("M"), dp_grid_group);
        mbtn->setCheckable(true);
        mbtn->setFixedSize(22, 22);
        mbtn->setToolTip(QStringLiteral("Mute or unmute %1 voice").arg(vname));
        dp_mute_btns_[v] = mbtn;
        dp_matrix->addWidget(mbtn, static_cast<int>(v) + 1, 1);

        auto* pspin = new QSpinBox(dp_grid_group);
        pspin->setRange(0, 127);
        pspin->setFixedWidth(48);
        pspin->setToolTip(QStringLiteral("MIDI note number for %1 (GM/XG drum map)").arg(vname));
        dp_pitch_spins_[v] = pspin;
        dp_matrix->addWidget(pspin, static_cast<int>(v) + 1, 2);

        for (int s = 0; s < 16; ++s) {
            auto* btn = new QPushButton(dp_grid_group);
            btn->setFixedSize(26, 24);
            btn->setToolTip(QStringLiteral("%1 step %2: click to cycle Off / Normal / Accent / Ghost")
                                .arg(vname)
                                .arg(s + 1));
            dp_grid_btns_[v][static_cast<size_t>(s)] = btn;
            dp_matrix->addWidget(btn, static_cast<int>(v) + 1, 3 + s);

            connect(btn, &QPushButton::clicked, this, [this, v, s] {
                onDrumGridCellClicked(static_cast<int>(v), s);
            });
        }

        connect(mbtn, &QPushButton::toggled, this, [this] {
            if (reloading_) return;
            updateDrumPatternUiState();
            applyMutation(QStringLiteral("Toggle Drum Voice Mute"));
        });
        connect(pspin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
            if (reloading_) return;
            applyMutation(QStringLiteral("Edit Drum Voice Note"));
        });
    }
    dp_grid_vbox->addLayout(dp_matrix);
    dp_root->addWidget(dp_grid_group, 1);
    dp_root->addStretch(0);
    stack_->addWidget(dp_page);

    auto onDpEdited = [this] {
        if (reloading_) return;
        updateDrumPatternUiState();
        applyMutation(QStringLiteral("Edit Drum Pattern"));
    };
    connect(dp_source_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onDpEdited);
    connect(dp_preset_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onDpEdited);
    connect(dp_feel_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onDpEdited);
    connect(dp_input_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onDpEdited);
    connect(dp_force_ch10_check_, &QCheckBox::toggled, this, onDpEdited);
    connect(dp_kick_dens_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_snare_dens_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_hat_dens_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_base_vel_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_swing_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_ghost_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_fill_every_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onDpEdited);
    connect(dp_fill_int_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_crash_check_, &QCheckBox::toggled, this, onDpEdited);
    connect(dp_choke_check_, &QCheckBox::toggled, this, onDpEdited);
    connect(dp_hum_tick_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_hum_vel_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_seed_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onDpEdited);
    connect(dp_roll_btn_, &QPushButton::clicked, this, [this] {
        const int next_seed = (dp_seed_spin_->value() * 1103515245 + 12345) & 0x7FFFF;
        dp_seed_spin_->setValue(next_seed == dp_seed_spin_->value() ? (next_seed + 1) : next_seed);
    });
    connect(dp_euclid_voice_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (reloading_) return;
        syncEuclideanControlsFromVoice();
    });
    auto onEuclidEdited = [this] {
        if (reloading_) return;
        const int v = std::clamp(dp_euclid_voice_combo_->currentIndex(), 0, static_cast<int>(kNumDrumVoices) - 1);
        const int steps = std::clamp(dp_euclid_steps_spin_->value(), 2, 32);
        {
            QSignalBlocker bp(dp_euclid_pulses_spin_);
            QSignalBlocker br(dp_euclid_rot_spin_);
            dp_euclid_pulses_spin_->setMaximum(steps);
            dp_euclid_rot_spin_->setMaximum(std::max(0, steps - 1));
            if (dp_euclid_pulses_spin_->value() > steps) dp_euclid_pulses_spin_->setValue(steps);
            if (dp_euclid_rot_spin_->value() >= steps) dp_euclid_rot_spin_->setValue(steps - 1);
        }
        dp_euclid_cache_[static_cast<size_t>(v)] = {
            steps,
            dp_euclid_pulses_spin_->value(),
            dp_euclid_rot_spin_->value(),
        };
        updateDrumPatternUiState();
        applyMutation(QStringLiteral("Edit Drum Euclidean"));
    };
    connect(dp_euclid_steps_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onEuclidEdited);
    connect(dp_euclid_pulses_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onEuclidEdited);
    connect(dp_euclid_rot_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onEuclidEdited);
    connect(dp_copy_custom_btn_, &QPushButton::clicked, this, [this] { onDrumCopyToCustom(); });
    connect(dp_clear_custom_btn_, &QPushButton::clicked, this, [this] { onDrumClearCustom(); });

    // -----------------------------------------------------------------------
    // Page 7: Bassline Generator
    // -----------------------------------------------------------------------
    auto* bl_page = new QWidget(stack_);
    auto* bl_root = new QVBoxLayout(bl_page);
    bl_root->setContentsMargins(6, 6, 6, 6);
    bl_root->setSpacing(8);

    auto* bl_top = new QHBoxLayout();
    bl_top->setSpacing(12);
    auto* bl_left = new QFormLayout();
    auto* bl_right = new QFormLayout();

    bl_source_combo_ = new QComboBox(bl_page);
    bl_source_combo_->addItem(QStringLiteral("Preset"), static_cast<int>(BassSource::Preset));
    bl_source_combo_->addItem(QStringLiteral("Custom"), static_cast<int>(BassSource::Custom));
    bl_source_combo_->setToolTip(QStringLiteral("Choose genre Preset generator or 16-step Custom bass pattern"));

    bl_preset_combo_ = new QComboBox(bl_page);
    for (int i = 0; i <= static_cast<int>(BassPreset::ElectronicaAcid303); ++i) {
        const auto pr = static_cast<BassPreset>(i);
        bl_preset_combo_->addItem(QString::fromLatin1(bassPresetName(pr)), i);
    }
    bl_preset_combo_->setToolTip(QStringLiteral("Select bassline genre style (Jazz, City Pop, Funk, Electronica)"));

    bl_follow_song_check_ = new QCheckBox(QStringLiteral("Follow Song Key/Scale"), bl_page);
    bl_follow_song_check_->setToolTip(QStringLiteral("Use song global key and scale for passing tones"));

    bl_root_combo_ = new QComboBox(bl_page);
    populateKeyCombo(bl_root_combo_);
    bl_root_combo_->setToolTip(QStringLiteral("Local root key when not following Song scale"));

    bl_scale_combo_ = new QComboBox(bl_page);
    populateScaleCombo(bl_scale_combo_);
    bl_scale_combo_->setToolTip(QStringLiteral("Local scale when not following Song scale"));

    bl_octave_spin_ = new QSpinBox(bl_page);
    bl_octave_spin_->setRange(-3, 2);
    bl_octave_spin_->setToolTip(QStringLiteral("Octave shift applied to incoming chord/root pitch (-3..+2)"));

    auto* bl_range_row = new QHBoxLayout();
    bl_min_pitch_spin_ = new QSpinBox(bl_page);
    bl_min_pitch_spin_->setRange(12, 96);
    bl_min_pitch_spin_->setToolTip(QStringLiteral("Lowest allowed bass MIDI note (e.g. 28 = E1)"));
    bl_max_pitch_spin_ = new QSpinBox(bl_page);
    bl_max_pitch_spin_->setRange(24, 108);
    bl_max_pitch_spin_->setToolTip(QStringLiteral("Highest allowed bass MIDI note (e.g. 60 = C4)"));
    const QString kBl = QStringLiteral("BasslineGenerator");
    bl_range_row->addWidget(makeBindLabel(kBl, QStringLiteral("min_pitch"), QStringLiteral("Min:"), bl_page));
    bl_range_row->addWidget(bl_min_pitch_spin_);
    bl_range_row->addWidget(makeBindLabel(kBl, QStringLiteral("max_pitch"), QStringLiteral("Max:"), bl_page));
    bl_range_row->addWidget(bl_max_pitch_spin_);

    addBindableRow(bl_left, kBl, QStringLiteral("source"), QStringLiteral("Source:"), bl_source_combo_);
    addBindableRow(bl_left, kBl, QStringLiteral("preset"), QStringLiteral("Preset:"), bl_preset_combo_);
    addBindableCheckRow(bl_left, kBl, QStringLiteral("follow_song_scale"), bl_follow_song_check_);
    addBindableRow(bl_left, kBl, QStringLiteral("root_key"), QStringLiteral("Key:"), bl_root_combo_);
    addBindableRow(bl_left, kBl, QStringLiteral("scale"), QStringLiteral("Scale:"), bl_scale_combo_);
    addBindableRow(bl_left, kBl, QStringLiteral("octave_shift"), QStringLiteral("Octave:"), bl_octave_spin_);
    bl_left->addRow(QStringLiteral("Range:"), bl_range_row);

    bl_density_spin_ = new QSpinBox(bl_page);
    bl_density_spin_->setRange(0, 100);
    bl_density_spin_->setSuffix(QStringLiteral("%"));
    bl_density_spin_->setToolTip(QStringLiteral("Syncopation and passing-note density"));

    bl_oct_jump_spin_ = new QSpinBox(bl_page);
    bl_oct_jump_spin_->setRange(0, 100);
    bl_oct_jump_spin_->setSuffix(QStringLiteral("%"));
    bl_oct_jump_spin_->setToolTip(QStringLiteral("Probability of high-octave pops (City Pop / Funk / Acid)"));

    bl_approach_spin_ = new QSpinBox(bl_page);
    bl_approach_spin_->setRange(0, 100);
    bl_approach_spin_->setSuffix(QStringLiteral("%"));
    bl_approach_spin_->setToolTip(QStringLiteral("Probability of chromatic approach notes near bar end"));

    bl_ghost_spin_ = new QSpinBox(bl_page);
    bl_ghost_spin_->setRange(0, 100);
    bl_ghost_spin_->setSuffix(QStringLiteral("%"));
    bl_ghost_spin_->setToolTip(QStringLiteral("Probability of muted low-velocity ghost notes"));

    bl_slide_spin_ = new QSpinBox(bl_page);
    bl_slide_spin_->setRange(0, 100);
    bl_slide_spin_->setSuffix(QStringLiteral("%"));
    bl_slide_spin_->setToolTip(QStringLiteral("Probability of legato overlapping Slide steps (Acid 303 / Synth Bass)"));

    bl_gate_spin_ = new QSpinBox(bl_page);
    bl_gate_spin_->setRange(15, 110);
    bl_gate_spin_->setSuffix(QStringLiteral("%"));
    bl_gate_spin_->setToolTip(QStringLiteral("Base note gate length as percent of a 16th step (15%-110%)"));

    bl_swing_spin_ = new QSpinBox(bl_page);
    bl_swing_spin_->setRange(50, 75);
    bl_swing_spin_->setSuffix(QStringLiteral("%"));
    bl_swing_spin_->setToolTip(QStringLiteral("Swing feel (8th swing for Jazz presets, 16th swing for others)"));

    auto* bl_vel_row = new QHBoxLayout();
    bl_vel_spin_ = new QSpinBox(bl_page);
    bl_vel_spin_->setRange(1, 127);
    bl_vel_spin_->setToolTip(QStringLiteral("Base note velocity (1-127)"));
    bl_accent_boost_spin_ = new QSpinBox(bl_page);
    bl_accent_boost_spin_->setRange(0, 40);
    bl_accent_boost_spin_->setPrefix(QStringLiteral("+"));
    bl_accent_boost_spin_->setToolTip(QStringLiteral("Extra velocity added on Accent steps"));
    bl_vel_row->addWidget(makeBindLabel(kBl, QStringLiteral("base_velocity"), QStringLiteral("Vel:"), bl_page));
    bl_vel_row->addWidget(bl_vel_spin_);
    bl_vel_row->addWidget(makeBindLabel(kBl, QStringLiteral("accent_boost"), QStringLiteral("Acc:"), bl_page));
    bl_vel_row->addWidget(bl_accent_boost_spin_);

    auto* bl_seed_row = new QHBoxLayout();
    bl_seed_spin_ = new QSpinBox(bl_page);
    bl_seed_spin_->setRange(0, 999999);
    bl_seed_spin_->setToolTip(QStringLiteral("Deterministic random seed for preset variation"));
    bl_roll_btn_ = new QPushButton(QStringLiteral("Roll"), bl_page);
    bl_roll_btn_->setToolTip(QStringLiteral("Pick a new random seed"));
    bl_seed_row->addWidget(bl_seed_spin_, 1);
    bl_seed_row->addWidget(bl_roll_btn_);

    addBindableRow(bl_right, kBl, QStringLiteral("density"), QStringLiteral("Density:"), bl_density_spin_);
    addBindableRow(bl_right, kBl, QStringLiteral("octave_jump_pct"), QStringLiteral("Oct Jump:"), bl_oct_jump_spin_);
    addBindableRow(bl_right, kBl, QStringLiteral("approach_pct"), QStringLiteral("Approach:"), bl_approach_spin_);
    addBindableRow(bl_right, kBl, QStringLiteral("ghost_pct"), QStringLiteral("Ghost:"), bl_ghost_spin_);
    addBindableRow(bl_right, kBl, QStringLiteral("slide_pct"), QStringLiteral("Slide:"), bl_slide_spin_);
    addBindableRow(bl_right, kBl, QStringLiteral("gate_pct"), QStringLiteral("Gate:"), bl_gate_spin_);
    addBindableRow(bl_right, kBl, QStringLiteral("swing_pct"), QStringLiteral("Swing:"), bl_swing_spin_);
    bl_right->addRow(QStringLiteral("Vel / Acc:"), bl_vel_row);
    bl_right->addRow(makeBindLabel(kBl, QStringLiteral("random_seed"), QStringLiteral("Seed:"), bl_page), bl_seed_row);

    bl_top->addLayout(bl_left, 1);
    bl_top->addLayout(bl_right, 1);
    bl_root->addLayout(bl_top);

    auto* bl_grid_group = new QGroupBox(QStringLiteral("Pattern (1 Bar, 16 Steps — click any cell to edit Custom)"), bl_page);
    auto* bl_grid_vbox = new QVBoxLayout(bl_grid_group);
    auto* bl_grid_bar = new QHBoxLayout();
    bl_copy_custom_btn_ = new QPushButton(QStringLiteral("Copy Preset → Custom"), bl_grid_group);
    bl_copy_custom_btn_->setToolTip(QStringLiteral("Snapshot the current preset preview into the Custom 16-step pattern"));
    bl_clear_custom_btn_ = new QPushButton(QStringLiteral("Clear"), bl_grid_group);
    bl_clear_custom_btn_->setToolTip(QStringLiteral("Clear all 16 Custom bass steps"));
    bl_grid_bar->addWidget(bl_copy_custom_btn_);
    bl_grid_bar->addWidget(bl_clear_custom_btn_);
    bl_grid_bar->addStretch(1);
    bl_grid_vbox->addLayout(bl_grid_bar);

    auto* bl_matrix = new QGridLayout();
    bl_matrix->setHorizontalSpacing(2);
    bl_matrix->setVerticalSpacing(3);
    bl_matrix->addWidget(new QLabel(QStringLiteral("Mode"), bl_grid_group), 1, 0);
    bl_matrix->addWidget(new QLabel(QStringLiteral("Role"), bl_grid_group), 2, 0);
    for (int s = 0; s < 16; ++s) {
        const int col = 1 + s + (s / 4);
        if (s > 0 && (s % 4) == 0) {
            bl_matrix->setColumnMinimumWidth(col - 1, 6);
        }
        auto* hdr = new QLabel(QString::number(s + 1), bl_grid_group);
        hdr->setAlignment(Qt::AlignCenter);
        hdr->setStyleSheet(QStringLiteral("font-size: 9px; color: #888;"));
        bl_matrix->addWidget(hdr, 0, col);

        auto* mbtn = new QPushButton(QStringLiteral("·"), bl_grid_group);
        mbtn->setFixedSize(28, 24);
        mbtn->setToolTip(QStringLiteral("Step %1 mode: Off -> Ghost (g) -> Normal -> Accent (*) -> Slide (~)").arg(s + 1));
        bl_mode_btns_[static_cast<size_t>(s)] = mbtn;
        bl_matrix->addWidget(mbtn, 1, col);
        connect(mbtn, &QPushButton::clicked, this, [this, s] { onBassModeCellClicked(s); });

        auto* rbtn = new QPushButton(QStringLiteral("R"), bl_grid_group);
        rbtn->setFixedSize(28, 22);
        rbtn->setToolTip(QStringLiteral("Step %1 interval role: R -> 8v -> 5 -> 3 -> 7 -> Ap").arg(s + 1));
        bl_role_btns_[static_cast<size_t>(s)] = rbtn;
        bl_matrix->addWidget(rbtn, 2, col);
        connect(rbtn, &QPushButton::clicked, this, [this, s] { onBassRoleCellClicked(s); });
    }
    bl_grid_vbox->addLayout(bl_matrix);
    bl_root->addWidget(bl_grid_group);
    bl_root->addStretch(1);
    stack_->addWidget(bl_page);

    auto onBlEdited = [this] {
        if (reloading_) return;
        updateBasslineUiState();
        applyMutation(QStringLiteral("Edit Bassline Generator"));
    };
    connect(bl_source_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onBlEdited);
    connect(bl_preset_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onBlEdited);
    connect(bl_follow_song_check_, &QCheckBox::toggled, this, onBlEdited);
    connect(bl_root_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onBlEdited);
    connect(bl_scale_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onBlEdited);
    connect(bl_octave_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_min_pitch_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_max_pitch_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_density_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_oct_jump_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_approach_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_ghost_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_slide_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_gate_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_swing_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_vel_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_accent_boost_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_seed_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onBlEdited);
    connect(bl_roll_btn_, &QPushButton::clicked, this, [this] {
        const int next_seed = (bl_seed_spin_->value() * 1103515245 + 12345) & 0x7FFFF;
        bl_seed_spin_->setValue(next_seed == bl_seed_spin_->value() ? (next_seed + 1) : next_seed);
    });
    connect(bl_copy_custom_btn_, &QPushButton::clicked, this, [this] { onBassCopyToCustom(); });
    connect(bl_clear_custom_btn_, &QPushButton::clicked, this, [this] { onBassClearCustom(); });

    // -----------------------------------------------------------------------
    // Page 8: Rhythm Comp / Gate
    // -----------------------------------------------------------------------
    auto* rc_page = new QWidget(stack_);
    auto* rc_root = new QVBoxLayout(rc_page);
    rc_root->setContentsMargins(6, 6, 6, 6);
    rc_root->setSpacing(8);

    auto* rc_top = new QHBoxLayout();
    rc_top->setSpacing(12);
    auto* rc_left = new QFormLayout();
    auto* rc_right = new QFormLayout();

    rc_source_combo_ = new QComboBox(rc_page);
    rc_source_combo_->addItem(QStringLiteral("Preset"), static_cast<int>(RhythmSource::Preset));
    rc_source_combo_->addItem(QStringLiteral("Custom"), static_cast<int>(RhythmSource::Custom));
    rc_source_combo_->setToolTip(QStringLiteral("Choose genre Preset comping or 16-step Custom gate pattern"));

    rc_preset_combo_ = new QComboBox(rc_page);
    for (int i = 0; i <= static_cast<int>(RhythmPreset::ElectronicaHouseStab); ++i) {
        const auto pr = static_cast<RhythmPreset>(i);
        rc_preset_combo_->addItem(QString::fromLatin1(rhythmPresetName(pr)), i);
    }
    rc_preset_combo_->setToolTip(QStringLiteral("Select rhythm comping / gate style (Jazz, City Pop, Funk, Electronica)"));

    rc_feel_combo_ = new QComboBox(rc_page);
    for (int i = 0; i <= static_cast<int>(RhythmTimeFeel::Eighth8); ++i) {
        const auto fl = static_cast<RhythmTimeFeel>(i);
        rc_feel_combo_->addItem(QString::fromLatin1(rhythmTimeFeelName(fl)), i);
    }
    rc_feel_combo_->setToolTip(QStringLiteral("Grid subdivision per bar (16th, 12-Triplet, or 8th)"));

    rc_voicing_split_combo_ = new QComboBox(rc_page);
    for (int i = 0; i <= static_cast<int>(RhythmVoicingSplit::GhostTopOnly); ++i) {
        const auto vs = static_cast<RhythmVoicingSplit>(i);
        rc_voicing_split_combo_->addItem(QString::fromLatin1(rhythmVoicingSplitName(vs)), i);
    }
    rc_voicing_split_combo_->setToolTip(QStringLiteral("Split bass/top voices on offbeats or ghost steps"));

    rc_strum_mode_combo_ = new QComboBox(rc_page);
    for (int i = 0; i <= static_cast<int>(RhythmStrumMode::Alternate); ++i) {
        const auto sm = static_cast<RhythmStrumMode>(i);
        rc_strum_mode_combo_->addItem(QString::fromLatin1(rhythmStrumModeName(sm)), i);
    }
    rc_strum_mode_combo_->setToolTip(QStringLiteral("Chord strum direction (Off, Down, Up, or Alternate Down/Up)"));

    rc_strum_ticks_spin_ = new QSpinBox(rc_page);
    rc_strum_ticks_spin_->setRange(0, 120);
    rc_strum_ticks_spin_->setSuffix(QStringLiteral(" t"));
    rc_strum_ticks_spin_->setToolTip(QStringLiteral("Spacing between chord notes during strum (0-120 ticks)"));

    const QString kRc = QStringLiteral("RhythmComp");
    addBindableRow(rc_left, kRc, QStringLiteral("source"), QStringLiteral("Source:"), rc_source_combo_);
    addBindableRow(rc_left, kRc, QStringLiteral("preset"), QStringLiteral("Preset:"), rc_preset_combo_);
    addBindableRow(rc_left, kRc, QStringLiteral("time_feel"), QStringLiteral("Time Feel:"), rc_feel_combo_);
    addBindableRow(rc_left, kRc, QStringLiteral("voicing_split"), QStringLiteral("Voicing Split:"), rc_voicing_split_combo_);
    addBindableRow(rc_left, kRc, QStringLiteral("strum_mode"), QStringLiteral("Strum Mode:"), rc_strum_mode_combo_);
    addBindableRow(rc_left, kRc, QStringLiteral("strum_ticks"), QStringLiteral("Strum Delay:"), rc_strum_ticks_spin_);

    rc_density_spin_ = new QSpinBox(rc_page);
    rc_density_spin_->setRange(0, 100);
    rc_density_spin_->setSuffix(QStringLiteral("%"));
    rc_density_spin_->setToolTip(QStringLiteral("Syncopation and ghost-hit density for presets"));

    rc_gate_spin_ = new QSpinBox(rc_page);
    rc_gate_spin_->setRange(15, 100);
    rc_gate_spin_->setSuffix(QStringLiteral("%"));
    rc_gate_spin_->setToolTip(QStringLiteral("Chord gate length percent per step (15%-100%)"));

    rc_ghost_vel_spin_ = new QSpinBox(rc_page);
    rc_ghost_vel_spin_->setRange(20, 70);
    rc_ghost_vel_spin_->setSuffix(QStringLiteral("%"));
    rc_ghost_vel_spin_->setToolTip(QStringLiteral("Velocity percentage for Ghost steps (20%-70%)"));

    rc_accent_boost_spin_ = new QSpinBox(rc_page);
    rc_accent_boost_spin_->setRange(0, 40);
    rc_accent_boost_spin_->setPrefix(QStringLiteral("+"));
    rc_accent_boost_spin_->setToolTip(QStringLiteral("Extra velocity added on Accent steps"));

    rc_swing_spin_ = new QSpinBox(rc_page);
    rc_swing_spin_->setRange(50, 75);
    rc_swing_spin_->setSuffix(QStringLiteral("%"));
    rc_swing_spin_->setToolTip(QStringLiteral("Swing feel (50% straight - 75% heavy shuffle; disabled on 12-Triplet)"));

    auto* rc_seed_row = new QHBoxLayout();
    rc_seed_spin_ = new QSpinBox(rc_page);
    rc_seed_spin_->setRange(0, 999999);
    rc_seed_spin_->setToolTip(QStringLiteral("Deterministic random seed for sparse comping presets"));
    rc_roll_btn_ = new QPushButton(QStringLiteral("Roll"), rc_page);
    rc_roll_btn_->setToolTip(QStringLiteral("Pick a new random seed"));
    rc_seed_row->addWidget(rc_seed_spin_, 1);
    rc_seed_row->addWidget(rc_roll_btn_);

    addBindableRow(rc_right, kRc, QStringLiteral("density"), QStringLiteral("Density:"), rc_density_spin_);
    addBindableRow(rc_right, kRc, QStringLiteral("gate_pct"), QStringLiteral("Gate:"), rc_gate_spin_);
    addBindableRow(rc_right, kRc, QStringLiteral("ghost_vel_pct"), QStringLiteral("Ghost Vel:"), rc_ghost_vel_spin_);
    addBindableRow(rc_right, kRc, QStringLiteral("accent_boost"), QStringLiteral("Accent Boost:"), rc_accent_boost_spin_);
    addBindableRow(rc_right, kRc, QStringLiteral("swing_pct"), QStringLiteral("Swing:"), rc_swing_spin_);
    rc_right->addRow(makeBindLabel(kRc, QStringLiteral("random_seed"), QStringLiteral("Seed:"), rc_page), rc_seed_row);

    rc_top->addLayout(rc_left, 1);
    rc_top->addLayout(rc_right, 1);
    rc_root->addLayout(rc_top);

    auto* rc_grid_group = new QGroupBox(QStringLiteral("Comp / Gate Steps (1 Bar — click any cell to edit Custom)"), rc_page);
    auto* rc_grid_vbox = new QVBoxLayout(rc_grid_group);
    auto* rc_grid_bar = new QHBoxLayout();
    rc_copy_custom_btn_ = new QPushButton(QStringLiteral("Copy Preset → Custom"), rc_grid_group);
    rc_copy_custom_btn_->setToolTip(QStringLiteral("Snapshot the current preset preview into the Custom gate pattern"));
    rc_clear_custom_btn_ = new QPushButton(QStringLiteral("Clear"), rc_grid_group);
    rc_clear_custom_btn_->setToolTip(QStringLiteral("Clear all 16 Custom comp/gate steps"));
    rc_grid_bar->addWidget(rc_copy_custom_btn_);
    rc_grid_bar->addWidget(rc_clear_custom_btn_);
    rc_grid_bar->addStretch(1);
    rc_grid_vbox->addLayout(rc_grid_bar);

    auto* rc_matrix = new QGridLayout();
    rc_matrix->setHorizontalSpacing(2);
    rc_matrix->setVerticalSpacing(3);
    for (int s = 0; s < 16; ++s) {
        const int col = s + (s / 4);
        if (s > 0 && (s % 4) == 0) {
            rc_matrix->setColumnMinimumWidth(col - 1, 6);
        }
        auto* hdr = new QLabel(QString::number(s + 1), rc_grid_group);
        hdr->setAlignment(Qt::AlignCenter);
        hdr->setStyleSheet(QStringLiteral("font-size: 9px; color: #888;"));
        rc_matrix->addWidget(hdr, 0, col);

        auto* btn = new QPushButton(QStringLiteral("·"), rc_grid_group);
        btn->setFixedSize(28, 28);
        btn->setToolTip(QStringLiteral("Step %1: Off -> Ghost (g) -> Normal -> Accent (*) -> Tie (-)").arg(s + 1));
        rc_step_btns_[static_cast<size_t>(s)] = btn;
        rc_matrix->addWidget(btn, 1, col);
        connect(btn, &QPushButton::clicked, this, [this, s] { onRhythmCellClicked(s); });
    }
    rc_grid_vbox->addLayout(rc_matrix);
    rc_root->addWidget(rc_grid_group);
    rc_root->addStretch(1);
    stack_->addWidget(rc_page);

    auto onRcEdited = [this] {
        if (reloading_) return;
        updateRhythmCompUiState();
        applyMutation(QStringLiteral("Edit Rhythm Comp"));
    };
    connect(rc_source_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onRcEdited);
    connect(rc_preset_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onRcEdited);
    connect(rc_feel_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onRcEdited);
    connect(rc_voicing_split_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onRcEdited);
    connect(rc_strum_mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onRcEdited);
    connect(rc_strum_ticks_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onRcEdited);
    connect(rc_density_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onRcEdited);
    connect(rc_gate_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onRcEdited);
    connect(rc_ghost_vel_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onRcEdited);
    connect(rc_accent_boost_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onRcEdited);
    connect(rc_swing_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onRcEdited);
    connect(rc_seed_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onRcEdited);
    connect(rc_roll_btn_, &QPushButton::clicked, this, [this] {
        const int next_seed = (rc_seed_spin_->value() * 1103515245 + 12345) & 0x7FFFF;
        rc_seed_spin_->setValue(next_seed == rc_seed_spin_->value() ? (next_seed + 1) : next_seed);
    });
    connect(rc_copy_custom_btn_, &QPushButton::clicked, this, [this] { onRhythmCopyToCustom(); });
    connect(rc_clear_custom_btn_, &QPushButton::clicked, this, [this] { onRhythmClearCustom(); });

    // -----------------------------------------------------------------------
    // Page 9: Groove & Humanizer
    // -----------------------------------------------------------------------
    auto* gh_page = new QWidget(stack_);
    auto* gh_root = new QVBoxLayout(gh_page);
    gh_root->setContentsMargins(6, 6, 6, 6);
    gh_root->setSpacing(8);

    auto* gh_preset_bar = new QHBoxLayout();
    gh_preset_bar->addWidget(new QLabel(QStringLiteral("Quick Feel:"), gh_page));
    auto addGhPresetBtn = [&](const QString& label,
                              const QString& tip,
                              GrooveSwingGrid grid,
                              int swing_pct,
                              int pocket,
                              GrooveAccentPreset acc,
                              int acc_depth,
                              int hum_t,
                              int hum_v) {
        auto* btn = new QPushButton(label, gh_page);
        btn->setToolTip(tip);
        connect(btn, &QPushButton::clicked, this,
                [this, label, grid, swing_pct, pocket, acc, acc_depth, hum_t, hum_v] {
                    applyGrooveQuickPreset(grid, swing_pct, pocket, acc, acc_depth, hum_t, hum_v, label);
                });
        gh_preset_bar->addWidget(btn);
    };
    addGhPresetBtn(QStringLiteral("Jazz 8th"),
                   QStringLiteral("Apply 8th swing 63%, +6t pocket, Jazz Ride accent, subtle humanize"),
                   GrooveSwingGrid::Eighth8, 63, 6, GrooveAccentPreset::JazzRide, 55, 6, 7);
    addGhPresetBtn(QStringLiteral("City Pop 16th"),
                   QStringLiteral("Apply 16th swing 55%, +4t pocket, Offbeat Sync accent"),
                   GrooveSwingGrid::Sixteenth16, 55, 4, GrooveAccentPreset::OffbeatSync, 45, 4, 6);
    addGhPresetBtn(QStringLiteral("Funk Pocket"),
                   QStringLiteral("Apply 16th swing 58%, +8t lay-back pocket, Backbeat 2&4 accent"),
                   GrooveSwingGrid::Sixteenth16, 58, 8, GrooveAccentPreset::Backbeat24, 65, 5, 8);
    addGhPresetBtn(QStringLiteral("Subtle Human"),
                   QStringLiteral("Straight timing with subtle timing and velocity humanization"),
                   GrooveSwingGrid::Sixteenth16, 50, 0, GrooveAccentPreset::Off, 0, 8, 9);
    gh_preset_bar->addStretch(1);
    gh_root->addLayout(gh_preset_bar);

    auto* gh_form = new QFormLayout();
    gh_grid_combo_ = new QComboBox(gh_page);
    gh_grid_combo_->addItem(QStringLiteral("16th (Funk / City Pop / House)"), static_cast<int>(GrooveSwingGrid::Sixteenth16));
    gh_grid_combo_->addItem(QStringLiteral("8th (Jazz / Shuffle)"), static_cast<int>(GrooveSwingGrid::Eighth8));
    gh_grid_combo_->setToolTip(QStringLiteral("Subdivision grid affected by Swing"));

    gh_swing_spin_ = new QSpinBox(gh_page);
    gh_swing_spin_->setRange(50, 75);
    gh_swing_spin_->setSuffix(QStringLiteral("%"));
    gh_swing_spin_->setToolTip(QStringLiteral("Forward swing amount (50% straight - 75% heavy shuffle)"));

    gh_pocket_spin_ = new QSpinBox(gh_page);
    gh_pocket_spin_->setRange(0, 40);
    gh_pocket_spin_->setPrefix(QStringLiteral("+"));
    gh_pocket_spin_->setSuffix(QStringLiteral(" t"));
    gh_pocket_spin_->setToolTip(QStringLiteral("Causal forward lay-back pocket delay in ticks (0-40t)"));

    gh_accent_combo_ = new QComboBox(gh_page);
    for (int i = 0; i <= static_cast<int>(GrooveAccentPreset::JazzRide); ++i) {
        gh_accent_combo_->addItem(QString::fromLatin1(grooveAccentPresetName(static_cast<GrooveAccentPreset>(i))), i);
    }
    gh_accent_combo_->setToolTip(QStringLiteral("Beat velocity accent curve across a 4/4 bar"));

    gh_accent_depth_spin_ = new QSpinBox(gh_page);
    gh_accent_depth_spin_->setRange(0, 100);
    gh_accent_depth_spin_->setSuffix(QStringLiteral("%"));
    gh_accent_depth_spin_->setToolTip(QStringLiteral("Strength of the beat velocity accent curve"));

    gh_hum_tick_spin_ = new QSpinBox(gh_page);
    gh_hum_tick_spin_->setRange(0, 30);
    gh_hum_tick_spin_->setSuffix(QStringLiteral(" t"));
    gh_hum_tick_spin_->setToolTip(QStringLiteral("Forward micro-timing jitter range [0..N ticks]"));

    gh_hum_vel_spin_ = new QSpinBox(gh_page);
    gh_hum_vel_spin_->setRange(0, 25);
    gh_hum_vel_spin_->setPrefix(QStringLiteral("±"));
    gh_hum_vel_spin_->setToolTip(QStringLiteral("Random velocity variation range around incoming velocity"));

    gh_preserve_chords_check_ = new QCheckBox(QStringLiteral("Preserve Chords (share timing jitter)"), gh_page);
    gh_preserve_chords_check_->setToolTip(QStringLiteral("Keep notes arriving on the same tick aligned when humanizing timing"));

    auto* gh_seed_row = new QHBoxLayout();
    gh_seed_spin_ = new QSpinBox(gh_page);
    gh_seed_spin_->setRange(0, 999999);
    gh_seed_spin_->setToolTip(QStringLiteral("Deterministic random seed for timing and velocity humanization"));
    gh_roll_btn_ = new QPushButton(QStringLiteral("Roll"), gh_page);
    gh_roll_btn_->setToolTip(QStringLiteral("Pick a new random seed"));
    gh_seed_row->addWidget(gh_seed_spin_, 1);
    gh_seed_row->addWidget(gh_roll_btn_);

    const QString kGh = QStringLiteral("GrooveHumanizer");
    addBindableRow(gh_form, kGh, QStringLiteral("swing_grid"), QStringLiteral("Swing Grid:"), gh_grid_combo_);
    addBindableRow(gh_form, kGh, QStringLiteral("swing_pct"), QStringLiteral("Swing:"), gh_swing_spin_);
    addBindableRow(gh_form, kGh, QStringLiteral("pocket_ticks"), QStringLiteral("Pocket Lay-back:"), gh_pocket_spin_);
    addBindableRow(gh_form, kGh, QStringLiteral("accent_preset"), QStringLiteral("Accent Curve:"), gh_accent_combo_);
    addBindableRow(gh_form, kGh, QStringLiteral("accent_depth"), QStringLiteral("Accent Depth:"), gh_accent_depth_spin_);
    addBindableRow(gh_form, kGh, QStringLiteral("humanize_ticks"), QStringLiteral("Humanize Timing:"), gh_hum_tick_spin_);
    addBindableRow(gh_form, kGh, QStringLiteral("humanize_vel"), QStringLiteral("Humanize Velocity:"), gh_hum_vel_spin_);
    addBindableCheckRow(gh_form, kGh, QStringLiteral("preserve_chords"), gh_preserve_chords_check_);
    gh_form->addRow(makeBindLabel(kGh, QStringLiteral("random_seed"), QStringLiteral("Seed:"), gh_page), gh_seed_row);
    gh_root->addLayout(gh_form);
    gh_root->addStretch(1);
    stack_->addWidget(gh_page);

    auto onGhEdited = [this] {
        if (reloading_) return;
        applyMutation(QStringLiteral("Edit Groove & Humanizer"));
    };
    connect(gh_grid_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onGhEdited);
    connect(gh_swing_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onGhEdited);
    connect(gh_pocket_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onGhEdited);
    connect(gh_accent_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onGhEdited);
    connect(gh_accent_depth_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onGhEdited);
    connect(gh_hum_tick_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onGhEdited);
    connect(gh_hum_vel_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onGhEdited);
    connect(gh_preserve_chords_check_, &QCheckBox::toggled, this, onGhEdited);
    connect(gh_seed_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onGhEdited);
    connect(gh_roll_btn_, &QPushButton::clicked, this, [this] {
        const int next_seed = (gh_seed_spin_->value() * 1103515245 + 12345) & 0x7FFFF;
        gh_seed_spin_->setValue(next_seed == gh_seed_spin_->value() ? (next_seed + 1) : next_seed);
    });

    // -----------------------------------------------------------------------
    // Page 10: MIDI CC Modulator
    // -----------------------------------------------------------------------
    auto* mm_page = new QWidget(stack_);
    auto* mm_root = new QVBoxLayout(mm_page);
    mm_root->setContentsMargins(6, 6, 6, 6);
    mm_root->setSpacing(8);

    auto* mm_preset_bar = new QHBoxLayout();
    mm_preset_bar->addWidget(new QLabel(QStringLiteral("Quick:"), mm_page));
    auto addMmPresetBtn = [&](const QString& label,
                              const QString& tip,
                              uint8_t cc_num,
                              ModWaveform wf,
                              ModTriggerMode trig,
                              Tick rate,
                              uint8_t min_v,
                              uint8_t max_v,
                              int curve) {
        auto* btn = new QPushButton(label, mm_page);
        btn->setToolTip(tip);
        connect(btn, &QPushButton::clicked, this,
                [this, label, cc_num, wf, trig, rate, min_v, max_v, curve] {
                    applyModQuickPreset(cc_num, wf, trig, rate, min_v, max_v, curve, label);
                });
        mm_preset_bar->addWidget(btn);
    };
    addMmPresetBtn(QStringLiteral("EDM Sidechain"),
                   QStringLiteral("Quarter-note CC11 Expression ducking pump"),
                   11, ModWaveform::SidechainPump, ModTriggerMode::Always, kPPQ, 22, 127, 55);
    addMmPresetBtn(QStringLiteral("Funk Auto-Wah"),
                   QStringLiteral("Note-triggered CC74 filter envelope decay"),
                   74, ModWaveform::SawDown, ModTriggerMode::WhileNotesHeld, kPPQ / 2, 28, 120, 35);
    addMmPresetBtn(QStringLiteral("City Pop Auto-Pan"),
                   QStringLiteral("1-bar smooth sine sweep on CC10 Pan"),
                   10, ModWaveform::Sine, ModTriggerMode::Always, kPPQ * 4, 34, 94, 0);
    addMmPresetBtn(QStringLiteral("Acid Filter Sweep"),
                   QStringLiteral("2-bar rising CC74 cutoff sweep"),
                   74, ModWaveform::SawUp, ModTriggerMode::Always, kPPQ * 8, 24, 127, -20);
    mm_preset_bar->addStretch(1);
    mm_root->addLayout(mm_preset_bar);

    auto* mm_top = new QHBoxLayout();
    mm_top->setSpacing(12);
    auto* mm_left = new QFormLayout();
    auto* mm_right = new QFormLayout();

    auto* mm_cc_row = new QHBoxLayout();
    mm_cc_preset_combo_ = new QComboBox(mm_page);
    mm_cc_preset_combo_->addItem(QStringLiteral("CC74 Cutoff"), 74);
    mm_cc_preset_combo_->addItem(QStringLiteral("CC71 Resonance"), 71);
    mm_cc_preset_combo_->addItem(QStringLiteral("CC11 Expression"), 11);
    mm_cc_preset_combo_->addItem(QStringLiteral("CC10 Pan"), 10);
    mm_cc_preset_combo_->addItem(QStringLiteral("CC1 Mod Wheel"), 1);
    mm_cc_preset_combo_->addItem(QStringLiteral("CC91 Reverb"), 91);
    mm_cc_preset_combo_->addItem(QStringLiteral("CC93 Chorus"), 93);
    mm_cc_preset_combo_->addItem(QStringLiteral("Custom"), -1);
    mm_cc_preset_combo_->setToolTip(QStringLiteral("Quick selector for common XG/GM MIDI CC targets"));
    mm_cc_spin_ = new QSpinBox(mm_page);
    mm_cc_spin_->setRange(0, 127);
    mm_cc_spin_->setToolTip(QStringLiteral("Target MIDI CC number (0-127)"));
    mm_cc_row->addWidget(mm_cc_preset_combo_, 1);
    mm_cc_row->addWidget(mm_cc_spin_);

    mm_waveform_combo_ = new QComboBox(mm_page);
    for (int i = 0; i <= static_cast<int>(ModWaveform::Step16); ++i) {
        mm_waveform_combo_->addItem(QString::fromLatin1(modWaveformName(static_cast<ModWaveform>(i))), i);
    }
    mm_waveform_combo_->setToolTip(QStringLiteral("Modulation waveform shape (Sidechain, LFO, or Step 16)"));

    mm_trigger_combo_ = new QComboBox(mm_page);
    mm_trigger_combo_->addItem(QStringLiteral("Always (Free-Run)"), static_cast<int>(ModTriggerMode::Always));
    mm_trigger_combo_->addItem(QStringLiteral("While Notes Held"), static_cast<int>(ModTriggerMode::WhileNotesHeld));
    mm_trigger_combo_->setToolTip(QStringLiteral("Generate CC continuously across the Block or only while notes are held"));

    mm_rate_combo_ = new QComboBox(mm_page);
    mm_rate_combo_->addItem(QStringLiteral("1/16 (240t)"), kPPQ / 4);
    mm_rate_combo_->addItem(QStringLiteral("1/8 (480t)"), kPPQ / 2);
    mm_rate_combo_->addItem(QStringLiteral("1/4 (960t)"), kPPQ);
    mm_rate_combo_->addItem(QStringLiteral("1/2 (1920t)"), kPPQ * 2);
    mm_rate_combo_->addItem(QStringLiteral("1 Bar (3840t)"), kPPQ * 4);
    mm_rate_combo_->addItem(QStringLiteral("2 Bars (7680t)"), kPPQ * 8);
    mm_rate_combo_->addItem(QStringLiteral("4 Bars (15360t)"), kPPQ * 16);
    mm_rate_combo_->setToolTip(QStringLiteral("Modulation cycle duration synced to song tempo"));

    const QString kMm = QStringLiteral("MidiModulator");
    mm_left->addRow(makeBindLabel(kMm, QStringLiteral("cc_number"), QStringLiteral("Target CC:"), mm_page), mm_cc_row);
    addBindableRow(mm_left, kMm, QStringLiteral("waveform"), QStringLiteral("Waveform:"), mm_waveform_combo_);
    addBindableRow(mm_left, kMm, QStringLiteral("trigger_mode"), QStringLiteral("Trigger:"), mm_trigger_combo_);
    addBindableRow(mm_left, kMm, QStringLiteral("rate_ticks"), QStringLiteral("Rate:"), mm_rate_combo_);

    auto* mm_minmax_row = new QHBoxLayout();
    mm_min_spin_ = new QSpinBox(mm_page);
    mm_min_spin_->setRange(0, 127);
    mm_min_spin_->setToolTip(QStringLiteral("Minimum CC value (0-127)"));
    mm_max_spin_ = new QSpinBox(mm_page);
    mm_max_spin_->setRange(0, 127);
    mm_max_spin_->setToolTip(QStringLiteral("Maximum CC value (0-127)"));
    mm_minmax_row->addWidget(makeBindLabel(kMm, QStringLiteral("min_val"), QStringLiteral("Min:"), mm_page));
    mm_minmax_row->addWidget(mm_min_spin_);
    mm_minmax_row->addWidget(makeBindLabel(kMm, QStringLiteral("max_val"), QStringLiteral("Max:"), mm_page));
    mm_minmax_row->addWidget(mm_max_spin_);

    mm_curve_spin_ = new QSpinBox(mm_page);
    mm_curve_spin_->setRange(-100, 100);
    mm_curve_spin_->setToolTip(QStringLiteral("Curve tension for Sidechain/Saw waveforms (-100 slow to +100 snappy)"));

    mm_phase_spin_ = new QSpinBox(mm_page);
    mm_phase_spin_->setRange(0, 359);
    mm_phase_spin_->setSuffix(QStringLiteral("°"));
    mm_phase_spin_->setToolTip(QStringLiteral("Phase offset in degrees (0-359)"));

    auto* mm_res_row = new QHBoxLayout();
    mm_res_combo_ = new QComboBox(mm_page);
    mm_res_combo_->addItem(QStringLiteral("1/16"), kPPQ / 4);
    mm_res_combo_->addItem(QStringLiteral("1/32"), kPPQ / 8);
    mm_res_combo_->addItem(QStringLiteral("1/64"), kPPQ / 16);
    mm_res_combo_->setToolTip(QStringLiteral("Sampling resolution for CC event emission"));
    mm_min_delta_spin_ = new QSpinBox(mm_page);
    mm_min_delta_spin_->setRange(1, 16);
    mm_min_delta_spin_->setPrefix(QStringLiteral("Δ≥"));
    mm_min_delta_spin_->setToolTip(QStringLiteral("Minimum CC value change before emitting (thinning to save MIDI bandwidth)"));
    mm_res_row->addWidget(makeBindLabel(kMm, QStringLiteral("resolution_ticks"), QStringLiteral("Res:"), mm_page));
    mm_res_row->addWidget(mm_res_combo_, 1);
    mm_res_row->addWidget(makeBindLabel(kMm, QStringLiteral("min_delta"), QStringLiteral("Thin:"), mm_page));
    mm_res_row->addWidget(mm_min_delta_spin_);

    mm_right->addRow(QStringLiteral("Range:"), mm_minmax_row);
    addBindableRow(mm_right, kMm, QStringLiteral("curve_shape"), QStringLiteral("Curve:"), mm_curve_spin_);
    addBindableRow(mm_right, kMm, QStringLiteral("phase_deg"), QStringLiteral("Phase:"), mm_phase_spin_);
    mm_right->addRow(QStringLiteral("Res / Thin:"), mm_res_row);

    mm_top->addLayout(mm_left, 1);
    mm_top->addLayout(mm_right, 1);
    mm_root->addLayout(mm_top);

    mm_preview_ = new ModPreviewWidget(mm_page);
    mm_preview_->setStepEditedCallback([this](int idx, uint8_t val) {
        if (reloading_ || idx < 0 || idx >= 16) return;
        mm_step_values_[static_cast<size_t>(idx)] = val;
        applyMutation(QStringLiteral("Edit Modulator Step"));
    });
    mm_root->addWidget(mm_preview_);
    mm_root->addStretch(1);
    stack_->addWidget(mm_page);

    auto onMmEdited = [this] {
        if (reloading_) return;
        updateModulatorUiState();
        applyMutation(QStringLiteral("Edit MIDI Modulator"));
    };
    connect(mm_cc_preset_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (reloading_) return;
        const int v = mm_cc_preset_combo_->currentData().toInt();
        if (v >= 0) {
            QSignalBlocker sb(mm_cc_spin_);
            mm_cc_spin_->setValue(v);
            updateModulatorUiState();
            applyMutation(QStringLiteral("Select Modulator CC"));
        }
    });
    connect(mm_cc_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        if (reloading_) return;
        {
            QSignalBlocker sb(mm_cc_preset_combo_);
            const int idx = mm_cc_preset_combo_->findData(v);
            mm_cc_preset_combo_->setCurrentIndex(idx >= 0 ? idx : mm_cc_preset_combo_->count() - 1);
        }
        updateModulatorUiState();
        applyMutation(QStringLiteral("Edit Modulator CC"));
    });
    connect(mm_waveform_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onMmEdited);
    connect(mm_trigger_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onMmEdited);
    connect(mm_rate_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onMmEdited);
    connect(mm_min_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMmEdited);
    connect(mm_max_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMmEdited);
    connect(mm_curve_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMmEdited);
    connect(mm_phase_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMmEdited);
    connect(mm_res_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onMmEdited);
    connect(mm_min_delta_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMmEdited);

    // -----------------------------------------------------------------------
    // Page 11: MIDI Note Echo
    // -----------------------------------------------------------------------
    auto* me_page = new QWidget(stack_);
    auto* me_root = new QVBoxLayout(me_page);
    me_root->setContentsMargins(6, 6, 6, 6);
    me_root->setSpacing(8);

    auto* me_preset_bar = new QHBoxLayout();
    me_preset_bar->addWidget(new QLabel(QStringLiteral("Quick:"), me_page));
    auto addMePresetBtn = [&](const QString& label,
                              const QString& tip,
                              Tick delay,
                              int reps,
                              int decay,
                              int gate,
                              int pstep,
                              bool qscale,
                              int prob) {
        auto* btn = new QPushButton(label, me_page);
        btn->setToolTip(tip);
        connect(btn, &QPushButton::clicked, this,
                [this, label, delay, reps, decay, gate, pstep, qscale, prob] {
                    applyEchoQuickPreset(delay, reps, decay, gate, pstep, qscale, prob, label);
                });
        me_preset_bar->addWidget(btn);
    };
    addMePresetBtn(QStringLiteral("Dub 3/16"),
                   QStringLiteral("Classic dotted 8th (3/16) dub techno chord delay"),
                   (kPPQ * 3) / 4, 4, 66, 80, 0, true, 100);
    addMePresetBtn(QStringLiteral("Shimmer +Oct"),
                   QStringLiteral("Ascending +12 semitone octave shimmer echoes"),
                   kPPQ / 2, 3, 72, 95, 12, false, 100);
    addMePresetBtn(QStringLiteral("Scale Cascade"),
                   QStringLiteral("Scale-quantized +2 semitone melodic echo cascade"),
                   kPPQ / 4, 4, 74, 85, 2, true, 100);
    addMePresetBtn(QStringLiteral("Ambient Scatter"),
                   QStringLiteral("Probabilistic sparse delay taps for ambient textures"),
                   (kPPQ * 3) / 4, 5, 70, 105, 7, true, 65);
    me_preset_bar->addStretch(1);
    me_root->addLayout(me_preset_bar);

    auto* me_top = new QHBoxLayout();
    me_top->setSpacing(12);
    auto* me_left = new QFormLayout();
    auto* me_right = new QFormLayout();

    me_delay_combo_ = new QComboBox(me_page);
    me_delay_combo_->addItem(QStringLiteral("1/32 (120t)"), kPPQ / 8);
    me_delay_combo_->addItem(QStringLiteral("1/16T (160t)"), kPPQ / 6);
    me_delay_combo_->addItem(QStringLiteral("1/16 (240t)"), kPPQ / 4);
    me_delay_combo_->addItem(QStringLiteral("1/8T (320t)"), kPPQ / 3);
    me_delay_combo_->addItem(QStringLiteral("1/8 (480t)"), kPPQ / 2);
    me_delay_combo_->addItem(QStringLiteral("3/16 Dotted (720t)"), (kPPQ * 3) / 4);
    me_delay_combo_->addItem(QStringLiteral("1/4 (960t)"), kPPQ);
    me_delay_combo_->addItem(QStringLiteral("3/8 Dotted (1440t)"), (kPPQ * 3) / 2);
    me_delay_combo_->addItem(QStringLiteral("1/2 (1920t)"), kPPQ * 2);
    me_delay_combo_->setToolTip(QStringLiteral("Tempo-synced delay time between echo repeats"));

    me_repeats_spin_ = new QSpinBox(me_page);
    me_repeats_spin_->setRange(1, 8);
    me_repeats_spin_->setToolTip(QStringLiteral("Number of delayed echo repeats (1-8)"));

    me_decay_spin_ = new QSpinBox(me_page);
    me_decay_spin_->setRange(20, 95);
    me_decay_spin_->setSuffix(QStringLiteral("%"));
    me_decay_spin_->setToolTip(QStringLiteral("Velocity multiplier per echo repeat (20%-95%)"));

    me_gate_spin_ = new QSpinBox(me_page);
    me_gate_spin_->setRange(30, 120);
    me_gate_spin_->setSuffix(QStringLiteral("%"));
    me_gate_spin_->setToolTip(QStringLiteral("Note duration scaling per echo repeat (30%-120%)"));

    me_pitch_step_spin_ = new QSpinBox(me_page);
    me_pitch_step_spin_->setRange(-12, 12);
    me_pitch_step_spin_->setSuffix(QStringLiteral(" st"));
    me_pitch_step_spin_->setToolTip(QStringLiteral("Semitone shift added on each echo repeat (-12..+12)"));

    me_dry_check_ = new QCheckBox(QStringLiteral("Dry Through (keep original notes)"), me_page);
    me_dry_check_->setToolTip(QStringLiteral("Uncheck for 100% wet echo-only output"));

    const QString kMe = QStringLiteral("MidiNoteEcho");
    addBindableRow(me_left, kMe, QStringLiteral("delay_ticks"), QStringLiteral("Delay Time:"), me_delay_combo_);
    addBindableRow(me_left, kMe, QStringLiteral("repeats"), QStringLiteral("Repeats:"), me_repeats_spin_);
    addBindableRow(me_left, kMe, QStringLiteral("vel_decay_pct"), QStringLiteral("Vel Decay:"), me_decay_spin_);
    addBindableRow(me_left, kMe, QStringLiteral("gate_scale_pct"), QStringLiteral("Gate Scale:"), me_gate_spin_);
    addBindableRow(me_left, kMe, QStringLiteral("pitch_step"), QStringLiteral("Pitch Step:"), me_pitch_step_spin_);
    addBindableCheckRow(me_left, kMe, QStringLiteral("dry_through"), me_dry_check_);

    me_quant_check_ = new QCheckBox(QStringLiteral("Quantize Echo Pitch to Scale"), me_page);
    me_quant_check_->setToolTip(QStringLiteral("Snap pitch-shifted echoes into the selected musical scale"));
    me_follow_song_check_ = new QCheckBox(QStringLiteral("Follow Song Key/Scale"), me_page);
    me_follow_song_check_->setToolTip(QStringLiteral("Use the song global key and scale for echo quantization"));
    me_root_combo_ = new QComboBox(me_page);
    populateKeyCombo(me_root_combo_);
    me_root_combo_->setToolTip(QStringLiteral("Local root key when not following Song scale"));
    me_scale_combo_ = new QComboBox(me_page);
    populateScaleCombo(me_scale_combo_);
    me_scale_combo_->setToolTip(QStringLiteral("Local scale when not following Song scale"));

    me_prob_spin_ = new QSpinBox(me_page);
    me_prob_spin_->setRange(10, 100);
    me_prob_spin_->setSuffix(QStringLiteral("%"));
    me_prob_spin_->setToolTip(QStringLiteral("Deterministic probability for each echo repeat to trigger"));

    me_swing_spin_ = new QSpinBox(me_page);
    me_swing_spin_->setRange(50, 75);
    me_swing_spin_->setSuffix(QStringLiteral("%"));
    me_swing_spin_->setToolTip(QStringLiteral("Delay swing offset applied to odd repeats (50%-75%)"));

    auto* me_seed_row = new QHBoxLayout();
    me_seed_spin_ = new QSpinBox(me_page);
    me_seed_spin_->setRange(0, 999999);
    me_seed_spin_->setToolTip(QStringLiteral("Random seed for probabilistic echo triggering"));
    me_roll_btn_ = new QPushButton(QStringLiteral("Roll"), me_page);
    me_roll_btn_->setToolTip(QStringLiteral("Pick a new random seed"));
    me_seed_row->addWidget(me_seed_spin_, 1);
    me_seed_row->addWidget(me_roll_btn_);

    addBindableCheckRow(me_right, kMe, QStringLiteral("quantize_to_scale"), me_quant_check_);
    addBindableCheckRow(me_right, kMe, QStringLiteral("follow_song_scale"), me_follow_song_check_);
    addBindableRow(me_right, kMe, QStringLiteral("root_key"), QStringLiteral("Key:"), me_root_combo_);
    addBindableRow(me_right, kMe, QStringLiteral("scale"), QStringLiteral("Scale:"), me_scale_combo_);
    addBindableRow(me_right, kMe, QStringLiteral("probability_pct"), QStringLiteral("Probability:"), me_prob_spin_);
    addBindableRow(me_right, kMe, QStringLiteral("swing_pct"), QStringLiteral("Swing:"), me_swing_spin_);
    me_right->addRow(makeBindLabel(kMe, QStringLiteral("random_seed"), QStringLiteral("Seed:"), me_page), me_seed_row);

    me_top->addLayout(me_left, 1);
    me_top->addLayout(me_right, 1);
    me_root->addLayout(me_top);
    me_root->addStretch(1);
    stack_->addWidget(me_page);

    auto onMeEdited = [this] {
        if (reloading_) return;
        updateNoteEchoUiState();
        applyMutation(QStringLiteral("Edit MIDI Note Echo"));
    };
    connect(me_delay_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onMeEdited);
    connect(me_repeats_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMeEdited);
    connect(me_decay_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMeEdited);
    connect(me_gate_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMeEdited);
    connect(me_pitch_step_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMeEdited);
    connect(me_quant_check_, &QCheckBox::toggled, this, onMeEdited);
    connect(me_follow_song_check_, &QCheckBox::toggled, this, onMeEdited);
    connect(me_root_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onMeEdited);
    connect(me_scale_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onMeEdited);
    connect(me_dry_check_, &QCheckBox::toggled, this, onMeEdited);
    connect(me_prob_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMeEdited);
    connect(me_swing_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMeEdited);
    connect(me_seed_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onMeEdited);
    connect(me_roll_btn_, &QPushButton::clicked, this, [this] {
        const int next_seed = (me_seed_spin_->value() * 1103515245 + 12345) & 0x7FFFF;
        me_seed_spin_->setValue(next_seed == me_seed_spin_->value() ? (next_seed + 1) : next_seed);
    });

    // -----------------------------------------------------------------------
    // Page 12: Chord Optimizer (Whole-Block Viterbi / Cyclic-DP)
    // -----------------------------------------------------------------------
    auto* co_page = new QWidget(stack_);
    auto* co_root = new QVBoxLayout(co_page);
    co_root->setContentsMargins(6, 6, 6, 6);
    co_root->setSpacing(8);

    auto* co_preset_bar = new QHBoxLayout();
    co_preset_bar->addWidget(new QLabel(QStringLiteral("Quick:"), co_page));
    auto addCoPresetBtn = [&](const QString& label, const QString& tip, ChordOptPreset pr) {
        auto* btn = new QPushButton(label, co_page);
        btn->setToolTip(tip);
        connect(btn, &QPushButton::clicked, this, [this, pr] {
            applyChordOptimizerPreset(pr);
        });
        co_preset_bar->addWidget(btn);
    };
    addCoPresetBtn(QStringLiteral("Balanced Pop"),
                   QStringLiteral("Auto Mix voicings keeping root bass in a balanced pop register (C3–G5)"),
                   ChordOptPreset::BalancedPop);
    addCoPresetBtn(QStringLiteral("Jazz Smooth"),
                   QStringLiteral("Drop-2/Drop-3 voicings with smooth slash bass voice leading"),
                   ChordOptPreset::JazzSmooth);
    addCoPresetBtn(QStringLiteral("Open Cinematic"),
                   QStringLiteral("Wide open spread voicings with arch soprano contour"),
                   ChordOptPreset::OpenCinematic);
    addCoPresetBtn(QStringLiteral("Tight Comp"),
                   QStringLiteral("Compact close-position free-inversion comping voicings"),
                   ChordOptPreset::TightComp);
    addCoPresetBtn(QStringLiteral("Piano Ballad"),
                   QStringLiteral("Left-hand root bass split from smooth right-hand chord voicings"),
                   ChordOptPreset::PianoBallad);
    co_preset_bar->addStretch(1);
    co_root->addLayout(co_preset_bar);

    const QString kCo = QStringLiteral("ChordOptimizer");
    auto* co_top = new QHBoxLayout();
    co_top->setSpacing(12);
    auto* co_left = new QFormLayout();
    auto* co_right = new QFormLayout();

    co_preset_combo_ = new QComboBox(co_page);
    co_preset_combo_->addItem(QStringLiteral("Balanced Pop"), static_cast<int>(ChordOptPreset::BalancedPop));
    co_preset_combo_->addItem(QStringLiteral("Jazz Smooth"), static_cast<int>(ChordOptPreset::JazzSmooth));
    co_preset_combo_->addItem(QStringLiteral("Open Cinematic"), static_cast<int>(ChordOptPreset::OpenCinematic));
    co_preset_combo_->addItem(QStringLiteral("Tight Comp"), static_cast<int>(ChordOptPreset::TightComp));
    co_preset_combo_->addItem(QStringLiteral("Piano Ballad"), static_cast<int>(ChordOptPreset::PianoBallad));
    co_preset_combo_->addItem(QStringLiteral("Custom"), static_cast<int>(ChordOptPreset::Custom));
    co_preset_combo_->setToolTip(QStringLiteral("Style preset configuring voicing pool, bass strategy, register, and weights"));

    co_pool_combo_ = new QComboBox(co_page);
    co_pool_combo_->addItem(QStringLiteral("Auto Mix (Close+Open+Drop+Split)"), static_cast<int>(ChordOptVoicingPool::AutoMix));
    co_pool_combo_->addItem(QStringLiteral("Close Only"), static_cast<int>(ChordOptVoicingPool::CloseOnly));
    co_pool_combo_->addItem(QStringLiteral("Open & Spread"), static_cast<int>(ChordOptVoicingPool::OpenSpread));
    co_pool_combo_->addItem(QStringLiteral("Drop-2 / Drop-3"), static_cast<int>(ChordOptVoicingPool::Drop2Drop3));
    co_pool_combo_->addItem(QStringLiteral("Piano Split (LH Root + RH)"), static_cast<int>(ChordOptVoicingPool::PianoSplit));
    co_pool_combo_->setToolTip(QStringLiteral("Candidate voicing types considered by the global Viterbi optimizer"));

    co_bass_combo_ = new QComboBox(co_page);
    co_bass_combo_->addItem(QStringLiteral("Keep Root Bass"), static_cast<int>(ChordOptBassStrategy::KeepRootBass));
    co_bass_combo_->addItem(QStringLiteral("Smooth Slash"), static_cast<int>(ChordOptBassStrategy::SmoothSlash));
    co_bass_combo_->addItem(QStringLiteral("Free Inversion"), static_cast<int>(ChordOptBassStrategy::FreeInversion));
    co_bass_combo_->setToolTip(QStringLiteral("How lowest bass tones are treated: keep original root, allow stepwise slash bass, or invert freely"));

    auto* co_range_row = new QHBoxLayout();
    co_min_pitch_spin_ = new QSpinBox(co_page);
    co_min_pitch_spin_->setRange(0, 127);
    co_min_pitch_spin_->setToolTip(QStringLiteral("Lowest allowed output MIDI pitch (0-127)"));
    co_max_pitch_spin_ = new QSpinBox(co_page);
    co_max_pitch_spin_->setRange(0, 127);
    co_max_pitch_spin_->setToolTip(QStringLiteral("Highest allowed output MIDI pitch (0-127)"));
    co_range_label_ = new QLabel(QStringLiteral("C3 – G5"), co_page);
    co_range_label_->setStyleSheet(QStringLiteral("color: #555;"));
    co_range_row->addWidget(makeBindLabel(kCo, QStringLiteral("min_pitch"), QStringLiteral("Min:"), co_page));
    co_range_row->addWidget(co_min_pitch_spin_);
    co_range_row->addWidget(makeBindLabel(kCo, QStringLiteral("max_pitch"), QStringLiteral("Max:"), co_page));
    co_range_row->addWidget(co_max_pitch_spin_);
    co_range_row->addWidget(co_range_label_, 1);

    auto* co_center_row = new QHBoxLayout();
    co_center_spin_ = new QSpinBox(co_page);
    co_center_spin_->setRange(24, 108);
    co_center_spin_->setToolTip(QStringLiteral("Ideal center MIDI pitch to prevent voicing register drift (24-108)"));
    co_center_label_ = new QLabel(QStringLiteral("C4"), co_page);
    co_center_label_->setStyleSheet(QStringLiteral("color: #555;"));
    co_center_row->addWidget(co_center_spin_);
    co_center_row->addWidget(co_center_label_, 1);

    co_cluster_spin_ = new QSpinBox(co_page);
    co_cluster_spin_->setRange(0, 60);
    co_cluster_spin_->setSingleStep(5);
    co_cluster_spin_->setSpecialValueText(QStringLiteral("0 (Exact)"));
    co_cluster_spin_->setToolTip(QStringLiteral("Time window in ticks to group near-simultaneous chord tones (0 = exact tick)"));

    addBindableRow(co_left, kCo, QStringLiteral("preset"), QStringLiteral("Style Preset:"), co_preset_combo_);
    addBindableRow(co_left, kCo, QStringLiteral("voicing_pool"), QStringLiteral("Voicing Pool:"), co_pool_combo_);
    addBindableRow(co_left, kCo, QStringLiteral("bass_strategy"), QStringLiteral("Bass Strategy:"), co_bass_combo_);
    co_left->addRow(QStringLiteral("Pitch Range:"), co_range_row);
    co_left->addRow(makeBindLabel(kCo, QStringLiteral("target_center"), QStringLiteral("Target Center:"), co_page), co_center_row);
    addBindableRow(co_left, kCo, QStringLiteral("cluster_window_ticks"), QStringLiteral("Cluster Window (t):"), co_cluster_spin_);

    co_openness_spin_ = new QSpinBox(co_page);
    co_openness_spin_->setRange(0, 100);
    co_openness_spin_->setSuffix(QStringLiteral("%"));
    co_openness_spin_->setToolTip(QStringLiteral("Preferred chord spread: 0% tight close voicing, 100% wide open voicing"));

    co_common_tone_spin_ = new QSpinBox(co_page);
    co_common_tone_spin_->setRange(0, 100);
    co_common_tone_spin_->setSuffix(QStringLiteral("%"));
    co_common_tone_spin_->setToolTip(QStringLiteral("Weight placed on keeping common tones and minimizing stepwise voice motion"));

    co_contour_combo_ = new QComboBox(co_page);
    co_contour_combo_->addItem(QStringLiteral("Smooth"), static_cast<int>(ChordOptTopContour::Smooth));
    co_contour_combo_->addItem(QStringLiteral("Arch"), static_cast<int>(ChordOptTopContour::Arch));
    co_contour_combo_->addItem(QStringLiteral("Ascending"), static_cast<int>(ChordOptTopContour::Ascending));
    co_contour_combo_->addItem(QStringLiteral("Descending"), static_cast<int>(ChordOptTopContour::Descending));
    co_contour_combo_->setToolTip(QStringLiteral("Desired melodic contour for the highest voice across the block"));

    co_loop_check_ = new QCheckBox(QStringLiteral("Loop-Aware (wrap last → first)"), co_page);
    co_loop_check_->setToolTip(QStringLiteral("Optimize as a closed cycle so the last chord wraps smoothly back to the first chord"));

    co_lil_check_ = new QCheckBox(QStringLiteral("Low-Interval Guard (anti-mud)"), co_page);
    co_lil_check_->setToolTip(QStringLiteral("Penalize tight low-register intervals (thirds/seconds below E3) to keep chords clear"));

    co_keep_top_check_ = new QCheckBox(QStringLiteral("Keep Top Melody (lock highest note)"), co_page);
    co_keep_top_check_->setToolTip(QStringLiteral("Preserve the highest note of each chord unchanged and optimize only the lower accompaniment"));

    addBindableRow(co_right, kCo, QStringLiteral("openness_pct"), QStringLiteral("Openness:"), co_openness_spin_);
    addBindableRow(co_right, kCo, QStringLiteral("common_tone_weight_pct"), QStringLiteral("Common-Tone:"), co_common_tone_spin_);
    addBindableRow(co_right, kCo, QStringLiteral("top_contour"), QStringLiteral("Top Contour:"), co_contour_combo_);
    addBindableCheckRow(co_right, kCo, QStringLiteral("loop_aware"), co_loop_check_);
    addBindableCheckRow(co_right, kCo, QStringLiteral("low_interval_guard"), co_lil_check_);
    addBindableCheckRow(co_right, kCo, QStringLiteral("keep_top_melody"), co_keep_top_check_);

    co_top->addLayout(co_left, 1);
    co_top->addLayout(co_right, 1);
    co_root->addLayout(co_top);

    co_stats_label_ = new QLabel(QStringLiteral("Block Analysis: waiting for chord data..."), co_page);
    co_stats_label_->setObjectName(QStringLiteral("coStatsLabel"));
    co_stats_label_->setWordWrap(true);
    co_stats_label_->setStyleSheet(QStringLiteral(
        "font-family: monospace; font-size: 11px; color: #1b4f72;"
        "background: #eef5fa; border: 1px solid #c5d9e8; border-radius: 3px; padding: 6px 8px;"));
    co_stats_label_->setToolTip(QStringLiteral("Live whole-block analysis showing chord count, before/after voice motion, common tones, and average spread"));
    co_root->addWidget(co_stats_label_);
    co_root->addStretch(1);
    stack_->addWidget(co_page);

    connect(co_preset_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (reloading_) return;
        const auto pr = static_cast<ChordOptPreset>(co_preset_combo_->currentData().toInt());
        if (pr != ChordOptPreset::Custom) {
            applyChordOptimizerPreset(pr);
        } else {
            updateChordOptimizerUiState();
            applyMutation(QStringLiteral("Edit Chord Optimizer"));
        }
    });
    auto onCoFieldEdited = [this] {
        if (reloading_) return;
        {
            QSignalBlocker sb(co_preset_combo_);
            co_preset_combo_->setCurrentIndex(
                findComboData(co_preset_combo_, static_cast<int>(ChordOptPreset::Custom), 5));
        }
        updateChordOptimizerUiState();
        applyMutation(QStringLiteral("Edit Chord Optimizer"));
    };
    connect(co_pool_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onCoFieldEdited);
    connect(co_bass_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onCoFieldEdited);
    connect(co_min_pitch_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCoFieldEdited);
    connect(co_max_pitch_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCoFieldEdited);
    connect(co_center_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCoFieldEdited);
    connect(co_openness_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCoFieldEdited);
    connect(co_common_tone_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCoFieldEdited);
    connect(co_contour_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onCoFieldEdited);
    connect(co_loop_check_, &QCheckBox::toggled, this, onCoFieldEdited);
    connect(co_lil_check_, &QCheckBox::toggled, this, onCoFieldEdited);
    connect(co_keep_top_check_, &QCheckBox::toggled, this, onCoFieldEdited);
    connect(co_cluster_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onCoFieldEdited);
}

void ProcessorEditorDialog::openForProcessor(const QString& block_id, size_t stage_index) {
    block_id_ = block_id;
    stage_index_ = stage_index;
    loadCurrentProcessor();
    if (stack_->currentIndex() != 0) {
        show();
        raise();
        activateWindow();
    }
}

void ProcessorEditorDialog::refreshFromSong() {
    loadCurrentProcessor();
}

void ProcessorEditorDialog::loadCurrentProcessor() {
    reloading_ = true;

    const MidiBlock* blk = block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
    const IMidiProcessor* proc = blk ? blk->processors().stage(stage_index_) : nullptr;
    if (!blk || !proc) {
        current_fx_type_.clear();
        title_label_->setText(QStringLiteral("FX: (none)"));
        setWindowTitle(QStringLiteral("MIDI Insert FX Editor"));
        enabled_check_->setEnabled(false);
        if (help_btn_) help_btn_->setEnabled(false);
        stack_->setCurrentIndex(0);
        if (help_dialog_ && help_dialog_->isVisible()) {
            help_dialog_->hide();
        }
        reloading_ = false;
        hide();
        return;
    }

    current_fx_type_ = proc->name();
    if (help_btn_) help_btn_->setEnabled(true);
    enabled_check_->setEnabled(true);
    enabled_check_->setChecked(proc->isEnabled());
    const QString header = QStringLiteral("FX #%1: %2 — %3")
                               .arg(stage_index_ + 1)
                               .arg(QString::fromStdString(proc->name()))
                               .arg(block_id_);
    title_label_->setText(header);
    setWindowTitle(header);

    if (const auto* sq = dynamic_cast<const ScaleQuantizerProcessor*>(proc)) {
        const auto& p = sq->params();
        sq_follow_song_->setChecked(p.follow_song_scale);
        sq_root_combo_->setCurrentIndex(p.root_key % 12);
        sq_scale_combo_->setCurrentIndex(findComboData(sq_scale_combo_, static_cast<int>(p.scale), 1));
        sq_root_combo_->setEnabled(!p.follow_song_scale);
        sq_scale_combo_->setEnabled(!p.follow_song_scale);
        stack_->setCurrentIndex(1);
    } else if (const auto* cg = dynamic_cast<const ChordGeneratorProcessor*>(proc)) {
        const auto& p = cg->params();
        cg_quality_combo_->setCurrentIndex(findComboData(cg_quality_combo_, static_cast<int>(p.quality), 0));
        cg_follow_song_->setChecked(p.follow_song_scale);
        cg_root_combo_->setCurrentIndex(p.root_key % 12);
        cg_scale_combo_->setCurrentIndex(findComboData(cg_scale_combo_, static_cast<int>(p.scale), 1));
        cg_root_combo_->setEnabled(!p.follow_song_scale);
        cg_scale_combo_->setEnabled(!p.follow_song_scale);
        cg_inversion_spin_->setValue(p.inversion);
        cg_drop2_check_->setChecked(p.drop2);
        cg_octave_spin_->setValue(p.octave_shift);
        cg_strum_spin_->setValue(static_cast<int>(p.strum_ticks));
        cg_strum_down_check_->setChecked(p.strum_down);
        stack_->setCurrentIndex(2);
    } else if (const auto* ap = dynamic_cast<const ArpeggiatorProcessor*>(proc)) {
        const auto& p = ap->params();
        arp_mode_combo_->setCurrentIndex(findComboData(arp_mode_combo_, static_cast<int>(p.mode), 0));
        arp_rate_combo_->setCurrentIndex(findComboData(arp_rate_combo_, static_cast<int>(p.step_ticks), 3));
        arp_octaves_spin_->setValue(p.octaves);
        arp_gate_spin_->setValue(static_cast<int>(std::llround(p.gate * 100.0)));
        arp_latch_check_->setChecked(p.latch);
        arp_vel_spin_->setValue(p.velocity_override);
        arp_seed_spin_->setValue(static_cast<int>(p.random_seed % 1000000u));
        setStepMaskControls(p.step_mask);
        stack_->setCurrentIndex(3);
    } else if (const auto* cv = dynamic_cast<const ChordVariationProcessor*>(proc)) {
        const auto& p = cv->params();
        cv_style_combo_->setCurrentIndex(findComboData(cv_style_combo_, static_cast<int>(p.style), 2));
        cv_vl_combo_->setCurrentIndex(findComboData(cv_vl_combo_, static_cast<int>(p.voice_leading), 0));
        cv_var_combo_->setCurrentIndex(findComboData(cv_var_combo_, static_cast<int>(p.variation_mode), 0));
        cv_inv_spin_->setValue(p.inversion_offset);
        cv_min_pitch_spin_->setValue(p.min_pitch);
        cv_max_pitch_spin_->setValue(p.max_pitch);
        cv_guitar_min_fret_spin_->setValue(p.guitar_min_fret);
        cv_guitar_max_fret_spin_->setValue(p.guitar_max_fret);
        cv_cluster_spin_->setValue(static_cast<int>(p.cluster_window_ticks));
        cv_strum_spin_->setValue(static_cast<int>(p.strum_ticks));
        cv_strum_down_check_->setChecked(p.strum_down);
        cv_seed_spin_->setValue(static_cast<int>(p.random_seed % 1000000u));
        updateChordVariationUiState();
        stack_->setCurrentIndex(4);
    } else if (const auto* cp = dynamic_cast<const ChordProgressionProcessor*>(proc)) {
        const auto& p = cp->params();
        cp_source_combo_->setCurrentIndex(findComboData(cp_source_combo_, static_cast<int>(p.source), 0));
        cp_trigger_combo_->setCurrentIndex(findComboData(cp_trigger_combo_, static_cast<int>(p.trigger_mode), 0));
        cp_preset_combo_->setCurrentIndex(findComboData(cp_preset_combo_, static_cast<int>(p.preset), 0));
        cp_custom_edit_->setText(QString::fromStdString(p.custom_degrees));
        cp_follow_song_check_->setChecked(p.follow_song_scale);
        cp_root_combo_->setCurrentIndex(p.root_key % 12);
        cp_scale_combo_->setCurrentIndex(findComboData(cp_scale_combo_, static_cast<int>(p.scale), 1));
        cp_rate_combo_->setCurrentIndex(findComboData(cp_rate_combo_, static_cast<int>(p.chord_ticks), 1));
        cp_gate_spin_->setValue(static_cast<int>(std::llround(p.gate * 100.0)));
        cp_vel_spin_->setValue(p.velocity);
        cp_octave_spin_->setValue(p.base_octave);
        cp_markov_len_spin_->setValue(p.markov_length);
        cp_markov_tension_spin_->setValue(p.markov_tension);
        cp_seed_spin_->setValue(static_cast<int>(p.random_seed % 1000000u));
        updateChordProgressionUiState();
        stack_->setCurrentIndex(5);
    } else if (const auto* dp = dynamic_cast<const DrumPatternProcessor*>(proc)) {
        const auto& p = dp->params();
        dp_source_combo_->setCurrentIndex(findComboData(dp_source_combo_, static_cast<int>(p.source), 0));
        dp_preset_combo_->setCurrentIndex(findComboData(dp_preset_combo_, static_cast<int>(p.preset), 0));
        dp_feel_combo_->setCurrentIndex(findComboData(dp_feel_combo_, static_cast<int>(p.time_feel), 0));
        dp_input_combo_->setCurrentIndex(findComboData(dp_input_combo_, static_cast<int>(p.input_mode), 0));
        dp_force_ch10_check_->setChecked(p.force_channel_10);
        dp_kick_dens_spin_->setValue(p.kick_density);
        dp_snare_dens_spin_->setValue(p.snare_density);
        dp_hat_dens_spin_->setValue(p.hat_density);
        dp_base_vel_spin_->setValue(p.base_velocity);
        dp_swing_spin_->setValue(p.swing_pct);
        dp_ghost_spin_->setValue(p.ghost_amount);
        dp_fill_every_combo_->setCurrentIndex(findComboData(dp_fill_every_combo_, p.fill_every_bars, 2));
        dp_fill_int_spin_->setValue(p.fill_intensity);
        dp_crash_check_->setChecked(p.crash_after_fill);
        dp_choke_check_->setChecked(p.hihat_choke);
        dp_hum_tick_spin_->setValue(p.humanize_ticks);
        dp_hum_vel_spin_->setValue(p.humanize_vel);
        dp_seed_spin_->setValue(static_cast<int>(p.random_seed % 1000000u));
        dp_euclid_cache_ = p.euclidean;
        dp_custom_cache_ = p.custom_grid;
        for (size_t v = 0; v < kNumDrumVoices; ++v) {
            dp_mute_btns_[v]->setChecked(p.voice_muted[v]);
            dp_pitch_spins_[v]->setValue(p.voice_pitches[v]);
        }
        syncEuclideanControlsFromVoice();
        updateDrumPatternUiState();
        stack_->setCurrentIndex(6);
        if (width() < 660 || height() < 560) {
            resize(std::max(width(), 660), std::max(height(), 560));
        }
    } else if (const auto* bp = dynamic_cast<const BasslineProcessor*>(proc)) {
        const auto& p = bp->params();
        bl_source_combo_->setCurrentIndex(findComboData(bl_source_combo_, static_cast<int>(p.source), 0));
        bl_preset_combo_->setCurrentIndex(findComboData(bl_preset_combo_, static_cast<int>(p.preset), 4));
        bl_follow_song_check_->setChecked(p.follow_song_scale);
        bl_root_combo_->setCurrentIndex(p.root_key % 12);
        bl_scale_combo_->setCurrentIndex(findComboData(bl_scale_combo_, static_cast<int>(p.scale), 1));
        bl_octave_spin_->setValue(p.octave_shift);
        bl_min_pitch_spin_->setValue(p.min_pitch);
        bl_max_pitch_spin_->setValue(p.max_pitch);
        bl_density_spin_->setValue(p.density);
        bl_oct_jump_spin_->setValue(p.octave_jump_pct);
        bl_approach_spin_->setValue(p.approach_pct);
        bl_ghost_spin_->setValue(p.ghost_pct);
        bl_slide_spin_->setValue(p.slide_pct);
        bl_gate_spin_->setValue(p.gate_pct);
        bl_swing_spin_->setValue(p.swing_pct);
        bl_vel_spin_->setValue(p.base_velocity);
        bl_accent_boost_spin_->setValue(p.accent_boost);
        bl_seed_spin_->setValue(static_cast<int>(p.random_seed % 1000000u));
        bl_custom_modes_ = p.custom_modes;
        bl_custom_roles_ = p.custom_roles;
        updateBasslineUiState();
        stack_->setCurrentIndex(7);
        if (width() < 660 || height() < 520) {
            resize(std::max(width(), 660), std::max(height(), 520));
        }
    } else if (const auto* rc = dynamic_cast<const RhythmCompProcessor*>(proc)) {
        const auto& p = rc->params();
        rc_source_combo_->setCurrentIndex(findComboData(rc_source_combo_, static_cast<int>(p.source), 0));
        rc_preset_combo_->setCurrentIndex(findComboData(rc_preset_combo_, static_cast<int>(p.preset), 2));
        rc_feel_combo_->setCurrentIndex(findComboData(rc_feel_combo_, static_cast<int>(p.time_feel), 0));
        rc_voicing_split_combo_->setCurrentIndex(findComboData(rc_voicing_split_combo_, static_cast<int>(p.voicing_split), 0));
        rc_strum_mode_combo_->setCurrentIndex(findComboData(rc_strum_mode_combo_, static_cast<int>(p.strum_mode), 0));
        rc_strum_ticks_spin_->setValue(static_cast<int>(p.strum_ticks));
        rc_density_spin_->setValue(p.density);
        rc_gate_spin_->setValue(p.gate_pct);
        rc_ghost_vel_spin_->setValue(p.ghost_vel_pct);
        rc_accent_boost_spin_->setValue(p.accent_boost);
        rc_swing_spin_->setValue(p.swing_pct);
        rc_seed_spin_->setValue(static_cast<int>(p.random_seed % 1000000u));
        rc_custom_steps_ = p.custom_steps;
        updateRhythmCompUiState();
        stack_->setCurrentIndex(8);
        if (width() < 660 || height() < 460) {
            resize(std::max(width(), 660), std::max(height(), 460));
        }
    } else if (const auto* gh = dynamic_cast<const GrooveHumanizerProcessor*>(proc)) {
        const auto& p = gh->params();
        gh_grid_combo_->setCurrentIndex(findComboData(gh_grid_combo_, static_cast<int>(p.swing_grid), 0));
        gh_swing_spin_->setValue(p.swing_pct);
        gh_pocket_spin_->setValue(p.pocket_ticks);
        gh_accent_combo_->setCurrentIndex(findComboData(gh_accent_combo_, static_cast<int>(p.accent_preset), 0));
        gh_accent_depth_spin_->setValue(p.accent_depth);
        gh_hum_tick_spin_->setValue(p.humanize_ticks);
        gh_hum_vel_spin_->setValue(p.humanize_vel);
        gh_preserve_chords_check_->setChecked(p.preserve_chords);
        gh_seed_spin_->setValue(static_cast<int>(p.random_seed % 1000000u));
        stack_->setCurrentIndex(9);
        if (width() < 480 || height() < 360) {
            resize(std::max(width(), 480), std::max(height(), 360));
        }
    } else if (const auto* mm = dynamic_cast<const MidiModulatorProcessor*>(proc)) {
        const auto& p = mm->params();
        mm_cc_spin_->setValue(p.cc_number);
        const int preset_idx = mm_cc_preset_combo_->findData(static_cast<int>(p.cc_number));
        mm_cc_preset_combo_->setCurrentIndex(preset_idx >= 0 ? preset_idx : mm_cc_preset_combo_->count() - 1);
        mm_waveform_combo_->setCurrentIndex(findComboData(mm_waveform_combo_, static_cast<int>(p.waveform), 0));
        mm_trigger_combo_->setCurrentIndex(findComboData(mm_trigger_combo_, static_cast<int>(p.trigger_mode), 0));
        mm_rate_combo_->setCurrentIndex(findComboData(mm_rate_combo_, static_cast<int>(p.rate_ticks), 2));
        mm_min_spin_->setValue(p.min_val);
        mm_max_spin_->setValue(p.max_val);
        mm_curve_spin_->setValue(p.curve_shape);
        mm_phase_spin_->setValue(p.phase_deg);
        mm_res_combo_->setCurrentIndex(findComboData(mm_res_combo_, static_cast<int>(p.resolution_ticks), 1));
        mm_min_delta_spin_->setValue(p.min_delta);
        mm_step_values_ = p.step_values;
        updateModulatorUiState();
        stack_->setCurrentIndex(10);
        if (width() < 560 || height() < 360) {
            resize(std::max(width(), 560), std::max(height(), 360));
        }
    } else if (const auto* me = dynamic_cast<const MidiNoteEchoProcessor*>(proc)) {
        const auto& p = me->params();
        me_delay_combo_->setCurrentIndex(findComboData(me_delay_combo_, static_cast<int>(p.delay_ticks), 5));
        me_repeats_spin_->setValue(p.repeats);
        me_decay_spin_->setValue(p.vel_decay_pct);
        me_gate_spin_->setValue(p.gate_scale_pct);
        me_pitch_step_spin_->setValue(p.pitch_step);
        me_quant_check_->setChecked(p.quantize_to_scale);
        me_follow_song_check_->setChecked(p.follow_song_scale);
        me_root_combo_->setCurrentIndex(p.root_key % 12);
        me_scale_combo_->setCurrentIndex(findComboData(me_scale_combo_, static_cast<int>(p.scale), 1));
        me_dry_check_->setChecked(p.dry_through);
        me_prob_spin_->setValue(p.probability_pct);
        me_swing_spin_->setValue(p.swing_pct);
        me_seed_spin_->setValue(static_cast<int>(p.random_seed % 1000000u));
        updateNoteEchoUiState();
        stack_->setCurrentIndex(11);
        if (width() < 560 || height() < 340) {
            resize(std::max(width(), 560), std::max(height(), 340));
        }
    } else if (const auto* co = dynamic_cast<const ChordOptimizerProcessor*>(proc)) {
        const auto& p = co->params();
        co_preset_combo_->setCurrentIndex(findComboData(co_preset_combo_, static_cast<int>(p.preset), 0));
        co_pool_combo_->setCurrentIndex(findComboData(co_pool_combo_, static_cast<int>(p.voicing_pool), 0));
        co_bass_combo_->setCurrentIndex(findComboData(co_bass_combo_, static_cast<int>(p.bass_strategy), 0));
        co_min_pitch_spin_->setValue(static_cast<int>(p.min_pitch));
        co_max_pitch_spin_->setValue(static_cast<int>(p.max_pitch));
        co_center_spin_->setValue(static_cast<int>(p.target_center));
        co_openness_spin_->setValue(p.openness_pct);
        co_common_tone_spin_->setValue(p.common_tone_weight_pct);
        co_contour_combo_->setCurrentIndex(findComboData(co_contour_combo_, static_cast<int>(p.top_contour), 0));
        co_loop_check_->setChecked(p.loop_aware);
        co_lil_check_->setChecked(p.low_interval_guard);
        co_keep_top_check_->setChecked(p.keep_top_melody);
        co_cluster_spin_->setValue(static_cast<int>(p.cluster_window_ticks));
        updateChordOptimizerUiState();
        stack_->setCurrentIndex(12);
        if (width() < 600 || height() < 350) {
            resize(std::max(width(), 600), std::max(height(), 350));
        }
    } else {
        stack_->setCurrentIndex(0);
    }

    reloading_ = false;
    refreshCcBindingBadges();
    if (help_dialog_ && help_dialog_->isVisible()) {
        updateHelpContent();
    }
}

ParamBindLabel* ProcessorEditorDialog::makeBindLabel(const QString& fx_type,
                                                     const QString& param_id,
                                                     const QString& label_text,
                                                     QWidget* parent) {
    auto* lbl = new ParamBindLabel(param_id, label_text, parent);
    lbl->setObjectName(QStringLiteral("paramBindLbl_%1_%2").arg(fx_type, param_id));
    bind_labels_.insert(fx_type + QLatin1Char(':') + param_id, lbl);
    connect(lbl, &ParamBindLabel::clicked, this, [this](const QString& pid, const QPoint& pos) {
        openCcBindingEditor(pid, pos);
    });
    connect(lbl, &ParamBindLabel::quickBindRequested, this, [this](const QString& pid, int cc) {
        applyQuickCcBinding(pid, cc);
    });
    return lbl;
}

void ProcessorEditorDialog::addBindableRow(QFormLayout* form,
                                           const QString& fx_type,
                                           const QString& param_id,
                                           const QString& label_text,
                                           QWidget* field_widget) {
    auto* lbl = makeBindLabel(fx_type, param_id, label_text, form ? form->parentWidget() : this);
    form->addRow(lbl, field_widget);
}

CheckBoxCcButton* ProcessorEditorDialog::makeBindCheckBtn(const QString& fx_type,
                                                           const QString& param_id,
                                                           const QString& label,
                                                           QWidget* parent) {
    auto* cc_btn = new CheckBoxCcButton(param_id, label, parent);
    cc_btn->setObjectName(QStringLiteral("paramCcBtn_%1_%2").arg(fx_type, param_id));
    bind_cc_btns_.insert(fx_type + QLatin1Char(':') + param_id, cc_btn);
    connect(cc_btn, &CheckBoxCcButton::clickedWithPos,
            this, [this](const QString& pid, const QPoint& pos) {
                openCcBindingEditor(pid, pos);
            });
    connect(cc_btn, &CheckBoxCcButton::quickBindRequested,
            this, [this](const QString& pid, int cc) {
                applyQuickCcBinding(pid, cc);
            });
    return cc_btn;
}

void ProcessorEditorDialog::addBindableCheckRow(QFormLayout* form,
                                                const QString& fx_type,
                                                const QString& param_id,
                                                QCheckBox* check) {
    auto* row_w = new QWidget(form ? form->parentWidget() : this);
    auto* row = new QHBoxLayout(row_w);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);
    auto* cc_btn = makeBindCheckBtn(fx_type, param_id, check ? check->text() : param_id, row_w);
    row->addWidget(check);
    row->addWidget(cc_btn);
    row->addStretch(1);
    form->addRow(QString(), row_w);
}

ParamBindLabel* ProcessorEditorDialog::paramBindLabel(const QString& fx_type,
                                                      const QString& param_id) const {
    return bind_labels_.value(fx_type + QLatin1Char(':') + param_id, nullptr);
}

CheckBoxCcButton* ProcessorEditorDialog::checkBoxCcButton(const QString& fx_type,
                                                          const QString& param_id) const {
    return bind_cc_btns_.value(fx_type + QLatin1Char(':') + param_id, nullptr);
}

void ProcessorEditorDialog::refreshCcBindingBadges() {
    const MidiBlock* blk = block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
    const IMidiProcessor* proc = blk ? blk->processors().stage(stage_index_) : nullptr;
    const QString fx_type = QString::fromStdString(current_fx_type_);
    const QString prefix = fx_type + QLatin1Char(':');

    for (auto it = bind_labels_.begin(); it != bind_labels_.end(); ++it) {
        if (!it.key().startsWith(prefix)) continue;
        const QString pid = it.value()->paramId();
        const std::string pid_std = pid.toStdString();
        const CcParamBinding* b = proc ? proc->findCcBinding(pid_std) : nullptr;
        const auto spec_opt = proc ? proc->findParamSpec(pid_std) : std::nullopt;
        it.value()->setBinding(b, spec_opt ? &(*spec_opt) : nullptr);
    }
    for (auto it = bind_cc_btns_.begin(); it != bind_cc_btns_.end(); ++it) {
        if (!it.key().startsWith(prefix)) continue;
        const QString pid = it.value()->paramId();
        const std::string pid_std = pid.toStdString();
        const CcParamBinding* b = proc ? proc->findCcBinding(pid_std) : nullptr;
        const auto spec_opt = proc ? proc->findParamSpec(pid_std) : std::nullopt;
        it.value()->setBinding(b, spec_opt ? &(*spec_opt) : nullptr);
    }
}

void ProcessorEditorDialog::openCcBindingEditor(const QString& param_id, const QPoint& global_pos) {
    if (block_id_.isEmpty()) return;
    const MidiBlock* blk = song_.findBlock(block_id_.toStdString());
    const IMidiProcessor* proc = blk ? blk->processors().stage(stage_index_) : nullptr;
    if (!blk || !proc) return;
    const auto spec_opt = proc->findParamSpec(param_id.toStdString());
    if (!spec_opt.has_value()) return;
    const CcParamBinding* existing = proc->findCcBinding(param_id.toStdString());
    const auto matrix = blk->processors().collectCcMatrix(false);

    CcBindingDialog dlg(QStringLiteral("#%1 %2").arg(stage_index_ + 1).arg(QString::fromStdString(proc->name())),
                        *spec_opt, existing, matrix, this);
    if (!global_pos.isNull()) {
        dlg.move(global_pos + QPoint(8, 8));
    }
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    if (dlg.resultAction() == CcBindingDialog::ResultAction::Unbind) {
        removeParameterCcBindingProgrammatic(param_id);
    } else if (dlg.resultAction() == CcBindingDialog::ResultAction::Apply) {
        setParameterCcBindingProgrammatic(param_id, dlg.resultBinding());
    }
}

void ProcessorEditorDialog::openCcBindingEditorForStage(size_t stage_index, const QString& param_id) {
    if (block_id_.isEmpty()) return;
    openForProcessor(block_id_, stage_index);
    openCcBindingEditor(param_id, QPoint());
}

void ProcessorEditorDialog::applyQuickCcBinding(const QString& param_id, int cc_number) {
    if (cc_number < 0) {
        removeParameterCcBindingProgrammatic(param_id);
        return;
    }
    const MidiBlock* blk = block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
    const IMidiProcessor* proc = blk ? blk->processors().stage(stage_index_) : nullptr;
    if (!proc) return;
    const auto spec_opt = proc->findParamSpec(param_id.toStdString());
    if (!spec_opt.has_value()) return;
    CcParamBinding b = proc->findCcBinding(param_id.toStdString())
                           ? *proc->findCcBinding(param_id.toStdString())
                           : defaultBindingForSpec(*spec_opt, static_cast<uint8_t>(cc_number));
    b.cc_number = static_cast<uint8_t>(std::clamp(cc_number, 0, 127));
    b.param_id = spec_opt->id;
    b.enabled = true;
    setParameterCcBindingProgrammatic(param_id, b);
}

bool ProcessorEditorDialog::setParameterCcBindingProgrammatic(const QString& param_id,
                                                              const CcParamBinding& binding) {
    if (block_id_.isEmpty()) return false;
    MidiBlock* blk = song_.findBlock(block_id_.toStdString());
    if (!blk || !blk->processors().stage(stage_index_)) return false;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    IMidiProcessor* proc = after.processors().stage(stage_index_);
    if (!proc) return false;
    CcParamBinding b = binding;
    b.param_id = param_id.toStdString();
    if (!proc->findParamSpec(b.param_id).has_value()) return false;
    proc->setCcBinding(b);

    const QString bid = block_id_;
    pushBlockEdit(undo_stack_, song_, bid, std::move(before), std::move(after),
                  QStringLiteral("Bind Dummy CC%1 to %2").arg(b.cc_number).arg(param_id),
                  [this](const QString& edited_id) {
                      refreshCcBindingBadges();
                      if (on_block_edited_) on_block_edited_(edited_id);
                  });
    return true;
}

bool ProcessorEditorDialog::removeParameterCcBindingProgrammatic(const QString& param_id) {
    if (block_id_.isEmpty()) return false;
    MidiBlock* blk = song_.findBlock(block_id_.toStdString());
    if (!blk || !blk->processors().stage(stage_index_)) return false;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    IMidiProcessor* proc = after.processors().stage(stage_index_);
    if (!proc || !proc->removeCcBinding(param_id.toStdString())) return false;

    const QString bid = block_id_;
    pushBlockEdit(undo_stack_, song_, bid, std::move(before), std::move(after),
                  QStringLiteral("Unbind Dummy CC from %1").arg(param_id),
                  [this](const QString& edited_id) {
                      refreshCcBindingBadges();
                      if (on_block_edited_) on_block_edited_(edited_id);
                  });
    return true;
}

void ProcessorEditorDialog::showHelpDialog() {
    if (!help_dialog_) {
        help_dialog_ = new QDialog(this, Qt::Tool);
        help_dialog_->setObjectName(QStringLiteral("fxHelpDialog"));
        help_dialog_->setModal(false);
        help_dialog_->setAttribute(Qt::WA_DeleteOnClose, false);
        help_dialog_->resize(560, 600);
        auto* layout = new QVBoxLayout(help_dialog_);
        layout->setContentsMargins(8, 8, 8, 8);
        layout->setSpacing(6);

        help_browser_ = new QTextBrowser(help_dialog_);
        help_browser_->setObjectName(QStringLiteral("fxHelpBrowser"));
        help_browser_->setReadOnly(true);
        help_browser_->setOpenExternalLinks(false);
        layout->addWidget(help_browser_, 1);

        auto* btn_row = new QHBoxLayout();
        btn_row->addStretch(1);
        auto* close_btn = new QPushButton(QStringLiteral("Close"), help_dialog_);
        close_btn->setObjectName(QStringLiteral("fxHelpCloseBtn"));
        close_btn->setToolTip(QStringLiteral("Close FX guide window"));
        connect(close_btn, &QPushButton::clicked, help_dialog_, &QDialog::hide);
        btn_row->addWidget(close_btn);
        layout->addLayout(btn_row);
    }

    updateHelpContent();
    if (!help_dialog_->isVisible()) {
        const QRect fg = frameGeometry();
        int target_x = fg.right() + 12;
        if (screen()) {
            const QRect avail = screen()->availableGeometry();
            if (target_x + help_dialog_->width() > avail.right()) {
                target_x = std::max(avail.left(), fg.left() - help_dialog_->width() - 12);
            }
        }
        help_dialog_->move(target_x, fg.top());
    }
    help_dialog_->show();
    help_dialog_->raise();
}

int ProcessorEditorDialog::helpFontSizePx() {
    if (!g_fx_help_font_px.has_value()) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        const int saved = settings.value(QStringLiteral("ui/fx_help_font_px"), kDefaultHelpFontPx).toInt();
        g_fx_help_font_px = std::clamp(saved, kMinHelpFontPx, kMaxHelpFontPx);
    }
    return *g_fx_help_font_px;
}

void ProcessorEditorDialog::setHelpFontSizePx(int px, bool persist) {
    const int clamped = std::clamp(px, kMinHelpFontPx, kMaxHelpFontPx);
    g_fx_help_font_px = clamped;
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        settings.setValue(QStringLiteral("ui/fx_help_font_px"), clamped);
    }
}

void ProcessorEditorDialog::resetHelpFontSize(bool persist) {
    setHelpFontSizePx(kDefaultHelpFontPx, persist);
}

void ProcessorEditorDialog::refreshHelpFont() {
    if (help_dialog_ && help_browser_) {
        updateHelpContent();
    }
}

void ProcessorEditorDialog::updateHelpContent() {
    if (!help_dialog_ || !help_browser_) {
        return;
    }
    help_dialog_->setWindowTitle(
        QStringLiteral("FX Guide — %1").arg(processorHelpTitle(current_fx_type_)));
    help_browser_->setHtml(processorHelpHtml(current_fx_type_, helpFontSizePx()));
}

void ProcessorEditorDialog::keyPressEvent(QKeyEvent* ev) {
    if (ev && ev->key() == Qt::Key_F1) {
        showHelpDialog();
        ev->accept();
        return;
    }
    QDialog::keyPressEvent(ev);
}

void ProcessorEditorDialog::hideEvent(QHideEvent* ev) {
    if (help_dialog_ && help_dialog_->isVisible()) {
        help_dialog_->hide();
    }
    QDialog::hideEvent(ev);
}

void ProcessorEditorDialog::applyMutation(const QString& description) {
    if (reloading_ || block_id_.isEmpty()) {
        return;
    }
    MidiBlock* blk = song_.findBlock(block_id_.toStdString());
    if (!blk || !blk->processors().stage(stage_index_)) {
        return;
    }

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    IMidiProcessor* proc = after.processors().stage(stage_index_);
    if (!proc) {
        return;
    }

    proc->setEnabled(enabled_check_->isChecked());

    if (auto* sq = dynamic_cast<ScaleQuantizerProcessor*>(proc)) {
        ScaleQuantizerParams p = sq->params();
        p.follow_song_scale = sq_follow_song_->isChecked();
        p.root_key = static_cast<uint8_t>(sq_root_combo_->currentIndex());
        p.scale = static_cast<ScaleType>(sq_scale_combo_->currentData().toInt());
        sq->setParams(p);
    } else if (auto* cg = dynamic_cast<ChordGeneratorProcessor*>(proc)) {
        ChordParams p = cg->params();
        p.quality = static_cast<ChordQuality>(cg_quality_combo_->currentData().toInt());
        p.follow_song_scale = cg_follow_song_->isChecked();
        p.root_key = static_cast<uint8_t>(cg_root_combo_->currentIndex());
        p.scale = static_cast<ScaleType>(cg_scale_combo_->currentData().toInt());
        p.inversion = cg_inversion_spin_->value();
        p.drop2 = cg_drop2_check_->isChecked();
        p.octave_shift = cg_octave_spin_->value();
        p.strum_ticks = cg_strum_spin_->value();
        p.strum_down = cg_strum_down_check_->isChecked();
        cg->setParams(p);
    } else if (auto* ap = dynamic_cast<ArpeggiatorProcessor*>(proc)) {
        ArpParams p = ap->params();
        p.mode = static_cast<ArpMode>(arp_mode_combo_->currentData().toInt());
        p.step_ticks = arp_rate_combo_->currentData().toLongLong();
        p.octaves = arp_octaves_spin_->value();
        p.gate = static_cast<double>(arp_gate_spin_->value()) / 100.0;
        p.latch = arp_latch_check_->isChecked();
        p.velocity_override = static_cast<uint8_t>(std::clamp(arp_vel_spin_->value(), 0, 127));
        p.random_seed = static_cast<uint32_t>(std::max(0, arp_seed_spin_->value()));
        p.step_mask = readStepMaskFromButtons();
        ap->setParams(p);
    } else if (auto* cv = dynamic_cast<ChordVariationProcessor*>(proc)) {
        ChordVariationParams p = cv->params();
        p.style = static_cast<VoicingStyle>(cv_style_combo_->currentData().toInt());
        p.voice_leading = static_cast<VoiceLeadingMode>(cv_vl_combo_->currentData().toInt());
        p.variation_mode = static_cast<VariationMode>(cv_var_combo_->currentData().toInt());
        p.inversion_offset = cv_inv_spin_->value();
        p.min_pitch = static_cast<uint8_t>(cv_min_pitch_spin_->value());
        p.max_pitch = static_cast<uint8_t>(cv_max_pitch_spin_->value());
        p.guitar_min_fret = cv_guitar_min_fret_spin_->value();
        p.guitar_max_fret = cv_guitar_max_fret_spin_->value();
        p.cluster_window_ticks = cv_cluster_spin_->value();
        p.strum_ticks = cv_strum_spin_->value();
        p.strum_down = cv_strum_down_check_->isChecked();
        p.random_seed = static_cast<uint32_t>(std::max(0, cv_seed_spin_->value()));
        cv->setParams(p);
    } else if (auto* cp = dynamic_cast<ChordProgressionProcessor*>(proc)) {
        ChordProgressionParams p = cp->params();
        p.source = static_cast<ProgressionSource>(cp_source_combo_->currentData().toInt());
        p.trigger_mode = static_cast<ProgressionTriggerMode>(cp_trigger_combo_->currentData().toInt());
        p.preset = static_cast<ProgressionPreset>(cp_preset_combo_->currentData().toInt());
        p.custom_degrees = cp_custom_edit_->text().toStdString();
        p.follow_song_scale = cp_follow_song_check_->isChecked();
        p.root_key = static_cast<uint8_t>(cp_root_combo_->currentIndex());
        p.scale = static_cast<ScaleType>(cp_scale_combo_->currentData().toInt());
        p.chord_ticks = cp_rate_combo_->currentData().toLongLong();
        p.gate = static_cast<double>(cp_gate_spin_->value()) / 100.0;
        p.velocity = static_cast<uint8_t>(cp_vel_spin_->value());
        p.base_octave = cp_octave_spin_->value();
        p.markov_length = cp_markov_len_spin_->value();
        p.markov_tension = cp_markov_tension_spin_->value();
        p.random_seed = static_cast<uint32_t>(std::max(0, cp_seed_spin_->value()));
        cp->setParams(p);
    } else if (auto* dp = dynamic_cast<DrumPatternProcessor*>(proc)) {
        DrumPatternParams p = dp->params();
        p.source = static_cast<DrumSource>(dp_source_combo_->currentData().toInt());
        p.preset = static_cast<DrumPreset>(dp_preset_combo_->currentData().toInt());
        p.time_feel = static_cast<DrumTimeFeel>(dp_feel_combo_->currentData().toInt());
        p.input_mode = static_cast<DrumInputMode>(dp_input_combo_->currentData().toInt());
        p.force_channel_10 = dp_force_ch10_check_->isChecked();
        p.kick_density = dp_kick_dens_spin_->value();
        p.snare_density = dp_snare_dens_spin_->value();
        p.hat_density = dp_hat_dens_spin_->value();
        p.base_velocity = static_cast<uint8_t>(dp_base_vel_spin_->value());
        p.swing_pct = dp_swing_spin_->value();
        p.ghost_amount = dp_ghost_spin_->value();
        p.fill_every_bars = dp_fill_every_combo_->currentData().toInt();
        p.fill_intensity = dp_fill_int_spin_->value();
        p.crash_after_fill = dp_crash_check_->isChecked();
        p.hihat_choke = dp_choke_check_->isChecked();
        p.humanize_ticks = dp_hum_tick_spin_->value();
        p.humanize_vel = dp_hum_vel_spin_->value();
        p.random_seed = static_cast<uint32_t>(std::max(0, dp_seed_spin_->value()));
        p.euclidean = dp_euclid_cache_;
        p.custom_grid = dp_custom_cache_;
        for (size_t v = 0; v < kNumDrumVoices; ++v) {
            p.voice_muted[v] = dp_mute_btns_[v]->isChecked();
            p.voice_pitches[v] = static_cast<uint8_t>(dp_pitch_spins_[v]->value());
        }
        dp->setParams(p);
    } else if (auto* bp = dynamic_cast<BasslineProcessor*>(proc)) {
        BasslineParams p = bp->params();
        p.source = static_cast<BassSource>(bl_source_combo_->currentData().toInt());
        p.preset = static_cast<BassPreset>(bl_preset_combo_->currentData().toInt());
        p.follow_song_scale = bl_follow_song_check_->isChecked();
        p.root_key = static_cast<uint8_t>(bl_root_combo_->currentIndex());
        p.scale = static_cast<ScaleType>(bl_scale_combo_->currentData().toInt());
        p.octave_shift = bl_octave_spin_->value();
        p.min_pitch = static_cast<uint8_t>(bl_min_pitch_spin_->value());
        p.max_pitch = static_cast<uint8_t>(bl_max_pitch_spin_->value());
        p.density = bl_density_spin_->value();
        p.octave_jump_pct = bl_oct_jump_spin_->value();
        p.approach_pct = bl_approach_spin_->value();
        p.ghost_pct = bl_ghost_spin_->value();
        p.slide_pct = bl_slide_spin_->value();
        p.gate_pct = bl_gate_spin_->value();
        p.swing_pct = bl_swing_spin_->value();
        p.base_velocity = static_cast<uint8_t>(bl_vel_spin_->value());
        p.accent_boost = bl_accent_boost_spin_->value();
        p.random_seed = static_cast<uint32_t>(std::max(0, bl_seed_spin_->value()));
        p.custom_modes = bl_custom_modes_;
        p.custom_roles = bl_custom_roles_;
        bp->setParams(p);
    } else if (auto* rc = dynamic_cast<RhythmCompProcessor*>(proc)) {
        RhythmCompParams p = rc->params();
        p.source = static_cast<RhythmSource>(rc_source_combo_->currentData().toInt());
        p.preset = static_cast<RhythmPreset>(rc_preset_combo_->currentData().toInt());
        p.time_feel = static_cast<RhythmTimeFeel>(rc_feel_combo_->currentData().toInt());
        p.voicing_split = static_cast<RhythmVoicingSplit>(rc_voicing_split_combo_->currentData().toInt());
        p.strum_mode = static_cast<RhythmStrumMode>(rc_strum_mode_combo_->currentData().toInt());
        p.strum_ticks = rc_strum_ticks_spin_->value();
        p.density = rc_density_spin_->value();
        p.gate_pct = rc_gate_spin_->value();
        p.ghost_vel_pct = rc_ghost_vel_spin_->value();
        p.accent_boost = rc_accent_boost_spin_->value();
        p.swing_pct = rc_swing_spin_->value();
        p.random_seed = static_cast<uint32_t>(std::max(0, rc_seed_spin_->value()));
        p.custom_steps = rc_custom_steps_;
        rc->setParams(p);
    } else if (auto* gh = dynamic_cast<GrooveHumanizerProcessor*>(proc)) {
        GrooveHumanizerParams p = gh->params();
        p.swing_grid = static_cast<GrooveSwingGrid>(gh_grid_combo_->currentData().toInt());
        p.swing_pct = gh_swing_spin_->value();
        p.pocket_ticks = gh_pocket_spin_->value();
        p.accent_preset = static_cast<GrooveAccentPreset>(gh_accent_combo_->currentData().toInt());
        p.accent_depth = gh_accent_depth_spin_->value();
        p.humanize_ticks = gh_hum_tick_spin_->value();
        p.humanize_vel = gh_hum_vel_spin_->value();
        p.preserve_chords = gh_preserve_chords_check_->isChecked();
        p.random_seed = static_cast<uint32_t>(std::max(0, gh_seed_spin_->value()));
        gh->setParams(p);
    } else if (auto* mm = dynamic_cast<MidiModulatorProcessor*>(proc)) {
        MidiModulatorParams p = mm->params();
        p.cc_number = static_cast<uint8_t>(mm_cc_spin_->value());
        p.waveform = static_cast<ModWaveform>(mm_waveform_combo_->currentData().toInt());
        p.trigger_mode = static_cast<ModTriggerMode>(mm_trigger_combo_->currentData().toInt());
        p.rate_ticks = mm_rate_combo_->currentData().toLongLong();
        p.min_val = static_cast<uint8_t>(mm_min_spin_->value());
        p.max_val = static_cast<uint8_t>(mm_max_spin_->value());
        p.curve_shape = mm_curve_spin_->value();
        p.phase_deg = mm_phase_spin_->value();
        p.resolution_ticks = mm_res_combo_->currentData().toLongLong();
        p.min_delta = mm_min_delta_spin_->value();
        p.step_values = mm_step_values_;
        mm->setParams(p);
    } else if (auto* me = dynamic_cast<MidiNoteEchoProcessor*>(proc)) {
        MidiNoteEchoParams p = me->params();
        p.delay_ticks = me_delay_combo_->currentData().toLongLong();
        p.repeats = me_repeats_spin_->value();
        p.vel_decay_pct = me_decay_spin_->value();
        p.gate_scale_pct = me_gate_spin_->value();
        p.pitch_step = me_pitch_step_spin_->value();
        p.quantize_to_scale = me_quant_check_->isChecked();
        p.follow_song_scale = me_follow_song_check_->isChecked();
        p.root_key = static_cast<uint8_t>(me_root_combo_->currentIndex());
        p.scale = static_cast<ScaleType>(me_scale_combo_->currentData().toInt());
        p.dry_through = me_dry_check_->isChecked();
        p.probability_pct = me_prob_spin_->value();
        p.swing_pct = me_swing_spin_->value();
        p.random_seed = static_cast<uint32_t>(std::max(0, me_seed_spin_->value()));
        me->setParams(p);
    } else if (auto* co = dynamic_cast<ChordOptimizerProcessor*>(proc)) {
        ChordOptimizerParams p = co->params();
        p.preset = static_cast<ChordOptPreset>(co_preset_combo_->currentData().toInt());
        p.voicing_pool = static_cast<ChordOptVoicingPool>(co_pool_combo_->currentData().toInt());
        p.bass_strategy = static_cast<ChordOptBassStrategy>(co_bass_combo_->currentData().toInt());
        p.min_pitch = static_cast<uint8_t>(co_min_pitch_spin_->value());
        p.max_pitch = static_cast<uint8_t>(co_max_pitch_spin_->value());
        p.target_center = static_cast<uint8_t>(co_center_spin_->value());
        p.openness_pct = co_openness_spin_->value();
        p.common_tone_weight_pct = co_common_tone_spin_->value();
        p.top_contour = static_cast<ChordOptTopContour>(co_contour_combo_->currentData().toInt());
        p.loop_aware = co_loop_check_->isChecked();
        p.low_interval_guard = co_lil_check_->isChecked();
        p.keep_top_melody = co_keep_top_check_->isChecked();
        p.cluster_window_ticks = co_cluster_spin_->value();
        co->setParams(p);
    }

    pushBlockEdit(undo_stack_, song_, block_id_, std::move(before), after, description, on_block_edited_);
    if (stack_->currentIndex() == 12) {
        refreshChordOptimizerStats();
    }
}

void ProcessorEditorDialog::updateChordVariationUiState() {
    if (!cv_style_combo_ || !cv_var_combo_) return;
    const bool is_guitar =
        static_cast<VoicingStyle>(cv_style_combo_->currentData().toInt()) == VoicingStyle::GuitarFretboard;
    if (cv_guitar_min_fret_spin_) cv_guitar_min_fret_spin_->setEnabled(is_guitar);
    if (cv_guitar_max_fret_spin_) cv_guitar_max_fret_spin_->setEnabled(is_guitar);
    const bool is_rand =
        static_cast<VariationMode>(cv_var_combo_->currentData().toInt()) == VariationMode::SeededRandom;
    if (cv_seed_spin_) cv_seed_spin_->setEnabled(is_rand);
    if (cv_range_label_ && cv_min_pitch_spin_ && cv_max_pitch_spin_) {
        const int lo = std::min(cv_min_pitch_spin_->value(), cv_max_pitch_spin_->value());
        const int hi = std::max(cv_min_pitch_spin_->value(), cv_max_pitch_spin_->value());
        cv_range_label_->setText(
            QStringLiteral("%1 – %2").arg(pitchNumberToName(lo), pitchNumberToName(hi)));
    }
}

void ProcessorEditorDialog::updateChordProgressionUiState() {
    if (!cp_source_combo_ || !cp_trigger_combo_) return;
    const auto src = static_cast<ProgressionSource>(cp_source_combo_->currentData().toInt());
    const auto trig = static_cast<ProgressionTriggerMode>(cp_trigger_combo_->currentData().toInt());
    const bool follow = cp_follow_song_check_ && cp_follow_song_check_->isChecked();
    const bool is_auto = (trig == ProgressionTriggerMode::AutoGrid);
    const bool is_markov = (src == ProgressionSource::Markov);

    if (cp_preset_combo_) cp_preset_combo_->setEnabled(src == ProgressionSource::Preset);
    if (cp_custom_edit_) cp_custom_edit_->setEnabled(src == ProgressionSource::Custom);
    if (cp_root_combo_) cp_root_combo_->setEnabled(!follow);
    if (cp_scale_combo_) cp_scale_combo_->setEnabled(!follow);
    if (cp_rate_combo_) cp_rate_combo_->setEnabled(is_auto);
    if (cp_gate_spin_) cp_gate_spin_->setEnabled(is_auto);
    if (cp_vel_spin_) cp_vel_spin_->setEnabled(is_auto);
    if (cp_markov_len_spin_) cp_markov_len_spin_->setEnabled(is_markov);
    if (cp_markov_tension_spin_) cp_markov_tension_spin_->setEnabled(is_markov);
    if (cp_seed_spin_) cp_seed_spin_->setEnabled(is_markov);
    if (cp_roll_btn_) cp_roll_btn_->setEnabled(is_markov);

    if (cp_preview_label_) {
        ChordProgressionParams p;
        p.source = src;
        p.trigger_mode = trig;
        p.preset = static_cast<ProgressionPreset>(cp_preset_combo_->currentData().toInt());
        p.custom_degrees = cp_custom_edit_->text().toStdString();
        p.follow_song_scale = follow;
        p.root_key = static_cast<uint8_t>(cp_root_combo_->currentIndex());
        p.scale = static_cast<ScaleType>(cp_scale_combo_->currentData().toInt());
        p.base_octave = cp_octave_spin_->value();
        p.markov_length = cp_markov_len_spin_->value();
        p.markov_tension = cp_markov_tension_spin_->value();
        p.random_seed = static_cast<uint32_t>(std::max(0, cp_seed_spin_->value()));
        const ProcessorContext ctx{song_.bpm, 0, song_.root_key, song_.scale};
        const auto seq = ChordProgressionProcessor::resolveSequence(p, ctx);
        QStringList labels;
        for (const auto& s : seq) {
            labels.push_back(QString::fromStdString(s.label));
        }
        cp_preview_label_->setText(labels.join(QStringLiteral(" → ")));
    }
}

void ProcessorEditorDialog::syncEuclideanControlsFromVoice() {
    if (!dp_euclid_voice_combo_ || !dp_euclid_steps_spin_) return;
    const int v = std::clamp(dp_euclid_voice_combo_->currentIndex(), 0, static_cast<int>(kNumDrumVoices) - 1);
    const auto& eu = dp_euclid_cache_[static_cast<size_t>(v)];
    const int steps = std::clamp(eu.steps, 2, 32);
    QSignalBlocker bs(dp_euclid_steps_spin_);
    QSignalBlocker bp(dp_euclid_pulses_spin_);
    QSignalBlocker br(dp_euclid_rot_spin_);
    dp_euclid_steps_spin_->setValue(steps);
    dp_euclid_pulses_spin_->setMaximum(steps);
    dp_euclid_pulses_spin_->setValue(std::clamp(eu.pulses, 0, steps));
    dp_euclid_rot_spin_->setMaximum(std::max(0, steps - 1));
    dp_euclid_rot_spin_->setValue(std::clamp(eu.rotation, 0, std::max(0, steps - 1)));
}

void ProcessorEditorDialog::refreshDrumGridButtons(const DrumPatternParams& p) {
    const auto grid = DrumPatternProcessor::previewPatternGrid(p, 0);
    const int visible_steps = (p.time_feel == DrumTimeFeel::Triplet12) ? 12 : 16;
    for (size_t v = 0; v < kNumDrumVoices; ++v) {
        const bool muted = p.voice_muted[v];
        for (int s = 0; s < 16; ++s) {
            auto* btn = dp_grid_btns_[v][static_cast<size_t>(s)];
            if (!btn) continue;
            const bool active_col = (s < visible_steps);
            btn->setEnabled(active_col);
            const uint8_t lvl = active_col ? grid[v][static_cast<size_t>(s)] : 0;
            const bool alt_beat = ((s / 4) % 2) == 1;
            QString bg = alt_beat ? QStringLiteral("#2d323a") : QStringLiteral("#23272e");
            QString fg = QStringLiteral("#9aa3ad");
            QString txt;
            if (!active_col) {
                bg = QStringLiteral("#1b1e23");
            } else if (lvl == 1) {
                bg = muted ? QStringLiteral("#3a3f46") : QStringLiteral("#3b556b");
                fg = QStringLiteral("#d8e6f2");
                txt = QStringLiteral("·");
            } else if (lvl == 2) {
                bg = muted ? QStringLiteral("#4c525a") : QStringLiteral("#2d8a68");
                fg = QStringLiteral("#ffffff");
                txt = QStringLiteral("●");
            } else if (lvl == 3) {
                bg = muted ? QStringLiteral("#5c636b") : QStringLiteral("#d97724");
                fg = QStringLiteral("#ffffff");
                txt = QStringLiteral("★");
            }
            btn->setText(txt);
            btn->setStyleSheet(
                QStringLiteral("QPushButton { background: %1; color: %2; border: 1px solid #444b55; border-radius: 3px; font-weight: bold; padding: 0px; }")
                    .arg(bg, fg));
        }
    }
}

void ProcessorEditorDialog::updateDrumPatternUiState() {
    if (!dp_source_combo_ || !dp_preset_combo_) return;
    const auto src = static_cast<DrumSource>(dp_source_combo_->currentData().toInt());
    const auto feel = static_cast<DrumTimeFeel>(dp_feel_combo_->currentData().toInt());
    const bool is_preset = (src == DrumSource::Preset);
    const bool is_euclid = (src == DrumSource::Euclidean);

    dp_preset_combo_->setEnabled(is_preset);
    dp_kick_dens_spin_->setEnabled(is_preset);
    dp_snare_dens_spin_->setEnabled(is_preset);
    dp_hat_dens_spin_->setEnabled(is_preset);
    dp_swing_spin_->setEnabled(feel != DrumTimeFeel::Triplet12);

    dp_euclid_voice_combo_->setEnabled(is_euclid);
    dp_euclid_steps_spin_->setEnabled(is_euclid);
    dp_euclid_pulses_spin_->setEnabled(is_euclid);
    dp_euclid_rot_spin_->setEnabled(is_euclid);

    DrumPatternParams p;
    p.source = src;
    p.preset = static_cast<DrumPreset>(dp_preset_combo_->currentData().toInt());
    p.time_feel = feel;
    p.kick_density = dp_kick_dens_spin_->value();
    p.snare_density = dp_snare_dens_spin_->value();
    p.hat_density = dp_hat_dens_spin_->value();
    p.random_seed = static_cast<uint32_t>(std::max(0, dp_seed_spin_->value()));
    p.euclidean = dp_euclid_cache_;
    p.custom_grid = dp_custom_cache_;
    for (size_t v = 0; v < kNumDrumVoices; ++v) {
        p.voice_muted[v] = dp_mute_btns_[v] && dp_mute_btns_[v]->isChecked();
    }
    refreshDrumGridButtons(p);
}

void ProcessorEditorDialog::onDrumGridCellClicked(int voice, int step) {
    if (reloading_ || voice < 0 || voice >= static_cast<int>(kNumDrumVoices) || step < 0 || step >= 16) {
        return;
    }
    const auto src = static_cast<DrumSource>(dp_source_combo_->currentData().toInt());
    if (src != DrumSource::Custom) {
        DrumPatternParams cur;
        cur.source = src;
        cur.preset = static_cast<DrumPreset>(dp_preset_combo_->currentData().toInt());
        cur.time_feel = static_cast<DrumTimeFeel>(dp_feel_combo_->currentData().toInt());
        cur.kick_density = dp_kick_dens_spin_->value();
        cur.snare_density = dp_snare_dens_spin_->value();
        cur.hat_density = dp_hat_dens_spin_->value();
        cur.random_seed = static_cast<uint32_t>(std::max(0, dp_seed_spin_->value()));
        cur.euclidean = dp_euclid_cache_;
        dp_custom_cache_ = DrumPatternProcessor::previewPatternGrid(cur, 0);
        QSignalBlocker sb(dp_source_combo_);
        dp_source_combo_->setCurrentIndex(findComboData(dp_source_combo_, static_cast<int>(DrumSource::Custom), 2));
    }
    uint8_t& cell = dp_custom_cache_[static_cast<size_t>(voice)][static_cast<size_t>(step)];
    // Cycle: Off (0) -> Normal (2) -> Accent (3) -> Ghost (1) -> Off (0)
    if (cell == 0) cell = 2;
    else if (cell == 2) cell = 3;
    else if (cell == 3) cell = 1;
    else cell = 0;

    updateDrumPatternUiState();
    applyMutation(QStringLiteral("Edit Drum Grid"));
}

void ProcessorEditorDialog::onDrumCopyToCustom() {
    if (reloading_) return;
    DrumPatternParams cur;
    cur.source = static_cast<DrumSource>(dp_source_combo_->currentData().toInt());
    cur.preset = static_cast<DrumPreset>(dp_preset_combo_->currentData().toInt());
    cur.time_feel = static_cast<DrumTimeFeel>(dp_feel_combo_->currentData().toInt());
    cur.kick_density = dp_kick_dens_spin_->value();
    cur.snare_density = dp_snare_dens_spin_->value();
    cur.hat_density = dp_hat_dens_spin_->value();
    cur.random_seed = static_cast<uint32_t>(std::max(0, dp_seed_spin_->value()));
    cur.euclidean = dp_euclid_cache_;
    cur.custom_grid = dp_custom_cache_;
    dp_custom_cache_ = DrumPatternProcessor::previewPatternGrid(cur, 0);
    {
        QSignalBlocker sb(dp_source_combo_);
        dp_source_combo_->setCurrentIndex(findComboData(dp_source_combo_, static_cast<int>(DrumSource::Custom), 2));
    }
    updateDrumPatternUiState();
    applyMutation(QStringLiteral("Copy Drum Pattern to Custom"));
}

void ProcessorEditorDialog::onDrumClearCustom() {
    if (reloading_) return;
    dp_custom_cache_ = {};
    {
        QSignalBlocker sb(dp_source_combo_);
        dp_source_combo_->setCurrentIndex(findComboData(dp_source_combo_, static_cast<int>(DrumSource::Custom), 2));
    }
    updateDrumPatternUiState();
    applyMutation(QStringLiteral("Clear Custom Drum Grid"));
}

void ProcessorEditorDialog::setStepMaskControls(uint16_t mask) {
    QSignalBlocker mask_block(arp_mask_edit_);
    arp_mask_edit_->setText(QStringLiteral("%1").arg(mask, 4, 16, QLatin1Char('0')).toUpper());
    for (int i = 0; i < 16; ++i) {
        auto* btn = arp_step_btns_[static_cast<size_t>(i)];
        if (!btn) continue;
        QSignalBlocker sb(btn);
        btn->setChecked((mask & (1u << i)) != 0);
    }
}

uint16_t ProcessorEditorDialog::readStepMaskFromButtons() const noexcept {
    uint16_t mask = 0;
    for (int i = 0; i < 16; ++i) {
        if (arp_step_btns_[static_cast<size_t>(i)] &&
            arp_step_btns_[static_cast<size_t>(i)]->isChecked()) {
            mask |= static_cast<uint16_t>(1u << i);
        }
    }
    return mask;
}

void ProcessorEditorDialog::refreshBassGridButtons(const BasslineParams& p) {
    const auto pat = BasslineProcessor::previewBarPattern(p, 0);
    for (int s = 0; s < 16; ++s) {
        const auto st = pat[static_cast<size_t>(s)];
        if (auto* mbtn = bl_mode_btns_[static_cast<size_t>(s)]) {
            switch (st.mode) {
                case BassStepMode::Off:
                    mbtn->setText(QStringLiteral("·"));
                    mbtn->setStyleSheet(QStringLiteral("background:#222831; color:#667080; font-weight:bold;"));
                    break;
                case BassStepMode::Ghost:
                    mbtn->setText(QStringLiteral("g"));
                    mbtn->setStyleSheet(QStringLiteral("background:#3b4b5e; color:#d8e6f5; font-weight:bold;"));
                    break;
                case BassStepMode::Normal:
                    mbtn->setText(QStringLiteral("●"));
                    mbtn->setStyleSheet(QStringLiteral("background:#1e88b5; color:#ffffff; font-weight:bold;"));
                    break;
                case BassStepMode::Accent:
                    mbtn->setText(QStringLiteral("★"));
                    mbtn->setStyleSheet(QStringLiteral("background:#e08e26; color:#111111; font-weight:bold;"));
                    break;
                case BassStepMode::Slide:
                    mbtn->setText(QStringLiteral("~"));
                    mbtn->setStyleSheet(QStringLiteral("background:#ab47bc; color:#ffffff; font-weight:bold;"));
                    break;
            }
        }
        if (auto* rbtn = bl_role_btns_[static_cast<size_t>(s)]) {
            rbtn->setText(QString::fromLatin1(bassStepRoleName(st.role)));
            rbtn->setStyleSheet(st.mode == BassStepMode::Off
                                    ? QStringLiteral("background:#1f242c; color:#555d6b; font-size:10px;")
                                    : QStringLiteral("background:#2f3a4a; color:#dce6f2; font-size:10px; font-weight:bold;"));
        }
    }
}

void ProcessorEditorDialog::updateBasslineUiState() {
    if (!bl_source_combo_) return;
    const auto src = static_cast<BassSource>(bl_source_combo_->currentData().toInt());
    const bool is_preset = (src == BassSource::Preset);
    const bool follow = bl_follow_song_check_ && bl_follow_song_check_->isChecked();
    bl_preset_combo_->setEnabled(is_preset);
    bl_density_spin_->setEnabled(is_preset);
    bl_oct_jump_spin_->setEnabled(is_preset);
    bl_approach_spin_->setEnabled(is_preset);
    bl_ghost_spin_->setEnabled(is_preset);
    bl_slide_spin_->setEnabled(is_preset);
    bl_root_combo_->setEnabled(!follow);
    bl_scale_combo_->setEnabled(!follow);

    BasslineParams p;
    p.source = src;
    p.preset = static_cast<BassPreset>(bl_preset_combo_->currentData().toInt());
    p.density = bl_density_spin_->value();
    p.octave_jump_pct = bl_oct_jump_spin_->value();
    p.approach_pct = bl_approach_spin_->value();
    p.ghost_pct = bl_ghost_spin_->value();
    p.slide_pct = bl_slide_spin_->value();
    p.random_seed = static_cast<uint32_t>(std::max(0, bl_seed_spin_->value()));
    p.custom_modes = bl_custom_modes_;
    p.custom_roles = bl_custom_roles_;
    refreshBassGridButtons(p);
}

void ProcessorEditorDialog::onBassModeCellClicked(int step) {
    if (reloading_ || step < 0 || step >= 16) return;
    const auto src = static_cast<BassSource>(bl_source_combo_->currentData().toInt());
    if (src != BassSource::Custom) {
        BasslineParams cur;
        cur.source = BassSource::Preset;
        cur.preset = static_cast<BassPreset>(bl_preset_combo_->currentData().toInt());
        cur.density = bl_density_spin_->value();
        cur.octave_jump_pct = bl_oct_jump_spin_->value();
        cur.approach_pct = bl_approach_spin_->value();
        cur.ghost_pct = bl_ghost_spin_->value();
        cur.slide_pct = bl_slide_spin_->value();
        cur.random_seed = static_cast<uint32_t>(std::max(0, bl_seed_spin_->value()));
        const auto pat = BasslineProcessor::previewBarPattern(cur, 0);
        for (size_t i = 0; i < 16; ++i) {
            bl_custom_modes_[i] = static_cast<uint8_t>(pat[i].mode);
            bl_custom_roles_[i] = static_cast<uint8_t>(pat[i].role);
        }
        QSignalBlocker sb(bl_source_combo_);
        bl_source_combo_->setCurrentIndex(findComboData(bl_source_combo_, static_cast<int>(BassSource::Custom), 1));
    }
    uint8_t& m = bl_custom_modes_[static_cast<size_t>(step)];
    m = static_cast<uint8_t>((m + 1) % 5);  // Off -> Ghost -> Normal -> Accent -> Slide -> Off
    updateBasslineUiState();
    applyMutation(QStringLiteral("Edit Bassline Step Mode"));
}

void ProcessorEditorDialog::onBassRoleCellClicked(int step) {
    if (reloading_ || step < 0 || step >= 16) return;
    const auto src = static_cast<BassSource>(bl_source_combo_->currentData().toInt());
    if (src != BassSource::Custom) {
        BasslineParams cur;
        cur.source = BassSource::Preset;
        cur.preset = static_cast<BassPreset>(bl_preset_combo_->currentData().toInt());
        cur.density = bl_density_spin_->value();
        cur.octave_jump_pct = bl_oct_jump_spin_->value();
        cur.approach_pct = bl_approach_spin_->value();
        cur.ghost_pct = bl_ghost_spin_->value();
        cur.slide_pct = bl_slide_spin_->value();
        cur.random_seed = static_cast<uint32_t>(std::max(0, bl_seed_spin_->value()));
        const auto pat = BasslineProcessor::previewBarPattern(cur, 0);
        for (size_t i = 0; i < 16; ++i) {
            bl_custom_modes_[i] = static_cast<uint8_t>(pat[i].mode);
            bl_custom_roles_[i] = static_cast<uint8_t>(pat[i].role);
        }
        QSignalBlocker sb(bl_source_combo_);
        bl_source_combo_->setCurrentIndex(findComboData(bl_source_combo_, static_cast<int>(BassSource::Custom), 1));
    }
    uint8_t& r = bl_custom_roles_[static_cast<size_t>(step)];
    r = static_cast<uint8_t>((r + 1) % 6);  // R -> 8v -> 5 -> 3 -> 7 -> Ap -> R
    updateBasslineUiState();
    applyMutation(QStringLiteral("Edit Bassline Step Role"));
}

void ProcessorEditorDialog::onBassCopyToCustom() {
    if (reloading_) return;
    BasslineParams cur;
    cur.source = BassSource::Preset;
    cur.preset = static_cast<BassPreset>(bl_preset_combo_->currentData().toInt());
    cur.density = bl_density_spin_->value();
    cur.octave_jump_pct = bl_oct_jump_spin_->value();
    cur.approach_pct = bl_approach_spin_->value();
    cur.ghost_pct = bl_ghost_spin_->value();
    cur.slide_pct = bl_slide_spin_->value();
    cur.random_seed = static_cast<uint32_t>(std::max(0, bl_seed_spin_->value()));
    const auto pat = BasslineProcessor::previewBarPattern(cur, 0);
    for (size_t i = 0; i < 16; ++i) {
        bl_custom_modes_[i] = static_cast<uint8_t>(pat[i].mode);
        bl_custom_roles_[i] = static_cast<uint8_t>(pat[i].role);
    }
    {
        QSignalBlocker sb(bl_source_combo_);
        bl_source_combo_->setCurrentIndex(findComboData(bl_source_combo_, static_cast<int>(BassSource::Custom), 1));
    }
    updateBasslineUiState();
    applyMutation(QStringLiteral("Copy Bassline Preset to Custom"));
}

void ProcessorEditorDialog::onBassClearCustom() {
    if (reloading_) return;
    bl_custom_modes_.fill(0);
    bl_custom_roles_.fill(0);
    {
        QSignalBlocker sb(bl_source_combo_);
        bl_source_combo_->setCurrentIndex(findComboData(bl_source_combo_, static_cast<int>(BassSource::Custom), 1));
    }
    updateBasslineUiState();
    applyMutation(QStringLiteral("Clear Custom Bassline"));
}

void ProcessorEditorDialog::refreshRhythmGridButtons(const RhythmCompParams& p) {
    const auto pat = RhythmCompProcessor::previewBarPattern(p, 0);
    const int active_steps = (p.time_feel == RhythmTimeFeel::Eighth8)
                                 ? 8
                                 : ((p.time_feel == RhythmTimeFeel::Triplet12) ? 12 : 16);
    for (int s = 0; s < 16; ++s) {
        auto* btn = rc_step_btns_[static_cast<size_t>(s)];
        if (!btn) continue;
        const bool in_range = (s < active_steps);
        btn->setEnabled(in_range);
        if (!in_range) {
            btn->setText(QStringLiteral("×"));
            btn->setStyleSheet(QStringLiteral("background:#191d24; color:#3d4450;"));
            continue;
        }
        switch (pat[static_cast<size_t>(s)]) {
            case RhythmStepMode::Off:
                btn->setText(QStringLiteral("·"));
                btn->setStyleSheet(QStringLiteral("background:#222831; color:#667080; font-weight:bold;"));
                break;
            case RhythmStepMode::Ghost:
                btn->setText(QStringLiteral("g"));
                btn->setStyleSheet(QStringLiteral("background:#3b4b5e; color:#d8e6f5; font-weight:bold;"));
                break;
            case RhythmStepMode::Normal:
                btn->setText(QStringLiteral("●"));
                btn->setStyleSheet(QStringLiteral("background:#1e88b5; color:#ffffff; font-weight:bold;"));
                break;
            case RhythmStepMode::Accent:
                btn->setText(QStringLiteral("★"));
                btn->setStyleSheet(QStringLiteral("background:#e08e26; color:#111111; font-weight:bold;"));
                break;
            case RhythmStepMode::Tie:
                btn->setText(QStringLiteral("─"));
                btn->setStyleSheet(QStringLiteral("background:#2f6d5a; color:#e6fff6; font-weight:bold;"));
                break;
        }
    }
}

void ProcessorEditorDialog::updateRhythmCompUiState() {
    if (!rc_source_combo_) return;
    const auto src = static_cast<RhythmSource>(rc_source_combo_->currentData().toInt());
    const auto feel = static_cast<RhythmTimeFeel>(rc_feel_combo_->currentData().toInt());
    const auto strum = static_cast<RhythmStrumMode>(rc_strum_mode_combo_->currentData().toInt());
    const bool is_preset = (src == RhythmSource::Preset);

    rc_preset_combo_->setEnabled(is_preset);
    rc_density_spin_->setEnabled(is_preset);
    rc_swing_spin_->setEnabled(feel != RhythmTimeFeel::Triplet12);
    rc_strum_ticks_spin_->setEnabled(strum != RhythmStrumMode::Off);

    RhythmCompParams p;
    p.source = src;
    p.preset = static_cast<RhythmPreset>(rc_preset_combo_->currentData().toInt());
    p.time_feel = feel;
    p.density = rc_density_spin_->value();
    p.random_seed = static_cast<uint32_t>(std::max(0, rc_seed_spin_->value()));
    p.custom_steps = rc_custom_steps_;
    refreshRhythmGridButtons(p);
}

void ProcessorEditorDialog::onRhythmCellClicked(int step) {
    if (reloading_ || step < 0 || step >= 16) return;
    const auto src = static_cast<RhythmSource>(rc_source_combo_->currentData().toInt());
    if (src != RhythmSource::Custom) {
        RhythmCompParams cur;
        cur.source = RhythmSource::Preset;
        cur.preset = static_cast<RhythmPreset>(rc_preset_combo_->currentData().toInt());
        cur.time_feel = static_cast<RhythmTimeFeel>(rc_feel_combo_->currentData().toInt());
        cur.density = rc_density_spin_->value();
        cur.random_seed = static_cast<uint32_t>(std::max(0, rc_seed_spin_->value()));
        const auto pat = RhythmCompProcessor::previewBarPattern(cur, 0);
        for (size_t i = 0; i < 16; ++i) {
            rc_custom_steps_[i] = static_cast<uint8_t>(pat[i]);
        }
        QSignalBlocker sb(rc_source_combo_);
        rc_source_combo_->setCurrentIndex(findComboData(rc_source_combo_, static_cast<int>(RhythmSource::Custom), 1));
    }
    uint8_t& cell = rc_custom_steps_[static_cast<size_t>(step)];
    cell = static_cast<uint8_t>((cell + 1) % 5);  // Off -> Ghost -> Normal -> Accent -> Tie -> Off
    updateRhythmCompUiState();
    applyMutation(QStringLiteral("Edit Rhythm Comp Step"));
}

void ProcessorEditorDialog::onRhythmCopyToCustom() {
    if (reloading_) return;
    RhythmCompParams cur;
    cur.source = RhythmSource::Preset;
    cur.preset = static_cast<RhythmPreset>(rc_preset_combo_->currentData().toInt());
    cur.time_feel = static_cast<RhythmTimeFeel>(rc_feel_combo_->currentData().toInt());
    cur.density = rc_density_spin_->value();
    cur.random_seed = static_cast<uint32_t>(std::max(0, rc_seed_spin_->value()));
    const auto pat = RhythmCompProcessor::previewBarPattern(cur, 0);
    for (size_t i = 0; i < 16; ++i) {
        rc_custom_steps_[i] = static_cast<uint8_t>(pat[i]);
    }
    {
        QSignalBlocker sb(rc_source_combo_);
        rc_source_combo_->setCurrentIndex(findComboData(rc_source_combo_, static_cast<int>(RhythmSource::Custom), 1));
    }
    updateRhythmCompUiState();
    applyMutation(QStringLiteral("Copy Rhythm Preset to Custom"));
}

void ProcessorEditorDialog::onRhythmClearCustom() {
    if (reloading_) return;
    rc_custom_steps_.fill(0);
    {
        QSignalBlocker sb(rc_source_combo_);
        rc_source_combo_->setCurrentIndex(findComboData(rc_source_combo_, static_cast<int>(RhythmSource::Custom), 1));
    }
    updateRhythmCompUiState();
    applyMutation(QStringLiteral("Clear Custom Rhythm Comp"));
}

void ProcessorEditorDialog::applyGrooveQuickPreset(GrooveSwingGrid grid,
                                                   int swing_pct,
                                                   int pocket_ticks,
                                                   GrooveAccentPreset accent,
                                                   int accent_depth,
                                                   int hum_ticks,
                                                   int hum_vel,
                                                   const QString& label) {
    if (reloading_) return;
    {
        QSignalBlocker b1(gh_grid_combo_);
        QSignalBlocker b2(gh_swing_spin_);
        QSignalBlocker b3(gh_pocket_spin_);
        QSignalBlocker b4(gh_accent_combo_);
        QSignalBlocker b5(gh_accent_depth_spin_);
        QSignalBlocker b6(gh_hum_tick_spin_);
        QSignalBlocker b7(gh_hum_vel_spin_);
        gh_grid_combo_->setCurrentIndex(findComboData(gh_grid_combo_, static_cast<int>(grid), 0));
        gh_swing_spin_->setValue(swing_pct);
        gh_pocket_spin_->setValue(pocket_ticks);
        gh_accent_combo_->setCurrentIndex(findComboData(gh_accent_combo_, static_cast<int>(accent), 0));
        gh_accent_depth_spin_->setValue(accent_depth);
        gh_hum_tick_spin_->setValue(hum_ticks);
        gh_hum_vel_spin_->setValue(hum_vel);
    }
    applyMutation(QStringLiteral("Apply Groove Preset: %1").arg(label));
}

void ProcessorEditorDialog::updateModulatorUiState() {
    if (!mm_waveform_combo_) return;
    const auto wf = static_cast<ModWaveform>(mm_waveform_combo_->currentData().toInt());
    const bool is_step = (wf == ModWaveform::Step16);
    mm_min_spin_->setEnabled(!is_step);
    mm_max_spin_->setEnabled(!is_step);
    mm_curve_spin_->setEnabled(wf == ModWaveform::SidechainPump ||
                               wf == ModWaveform::SawUp ||
                               wf == ModWaveform::SawDown);
    if (mm_preview_) {
        MidiModulatorParams p;
        p.cc_number = static_cast<uint8_t>(mm_cc_spin_->value());
        p.waveform = wf;
        p.trigger_mode = static_cast<ModTriggerMode>(mm_trigger_combo_->currentData().toInt());
        p.rate_ticks = mm_rate_combo_->currentData().toLongLong();
        p.min_val = static_cast<uint8_t>(mm_min_spin_->value());
        p.max_val = static_cast<uint8_t>(mm_max_spin_->value());
        p.curve_shape = mm_curve_spin_->value();
        p.phase_deg = mm_phase_spin_->value();
        p.step_values = mm_step_values_;
        mm_preview_->setParams(p);
    }
}

void ProcessorEditorDialog::applyModQuickPreset(uint8_t cc_num,
                                                ModWaveform wf,
                                                ModTriggerMode trig,
                                                Tick rate_ticks,
                                                uint8_t min_v,
                                                uint8_t max_v,
                                                int curve_shape,
                                                const QString& label) {
    if (reloading_) return;
    {
        QSignalBlocker b1(mm_cc_preset_combo_);
        QSignalBlocker b2(mm_cc_spin_);
        QSignalBlocker b3(mm_waveform_combo_);
        QSignalBlocker b4(mm_trigger_combo_);
        QSignalBlocker b5(mm_rate_combo_);
        QSignalBlocker b6(mm_min_spin_);
        QSignalBlocker b7(mm_max_spin_);
        QSignalBlocker b8(mm_curve_spin_);
        mm_cc_spin_->setValue(cc_num);
        const int idx = mm_cc_preset_combo_->findData(static_cast<int>(cc_num));
        mm_cc_preset_combo_->setCurrentIndex(idx >= 0 ? idx : mm_cc_preset_combo_->count() - 1);
        mm_waveform_combo_->setCurrentIndex(findComboData(mm_waveform_combo_, static_cast<int>(wf), 0));
        mm_trigger_combo_->setCurrentIndex(findComboData(mm_trigger_combo_, static_cast<int>(trig), 0));
        mm_rate_combo_->setCurrentIndex(findComboData(mm_rate_combo_, static_cast<int>(rate_ticks), 2));
        mm_min_spin_->setValue(min_v);
        mm_max_spin_->setValue(max_v);
        mm_curve_spin_->setValue(curve_shape);
    }
    updateModulatorUiState();
    applyMutation(QStringLiteral("Apply Modulator Preset: %1").arg(label));
}

void ProcessorEditorDialog::updateNoteEchoUiState() {
    if (!me_quant_check_) return;
    const bool q = me_quant_check_->isChecked();
    const bool follow = me_follow_song_check_->isChecked();
    me_follow_song_check_->setEnabled(q);
    me_root_combo_->setEnabled(q && !follow);
    me_scale_combo_->setEnabled(q && !follow);
}

void ProcessorEditorDialog::applyEchoQuickPreset(Tick delay_ticks,
                                                 int repeats,
                                                 int vel_decay,
                                                 int gate_scale,
                                                 int pitch_step,
                                                 bool quant_scale,
                                                 int prob_pct,
                                                 const QString& label) {
    if (reloading_) return;
    {
        QSignalBlocker b1(me_delay_combo_);
        QSignalBlocker b2(me_repeats_spin_);
        QSignalBlocker b3(me_decay_spin_);
        QSignalBlocker b4(me_gate_spin_);
        QSignalBlocker b5(me_pitch_step_spin_);
        QSignalBlocker b6(me_quant_check_);
        QSignalBlocker b7(me_prob_spin_);
        me_delay_combo_->setCurrentIndex(findComboData(me_delay_combo_, static_cast<int>(delay_ticks), 5));
        me_repeats_spin_->setValue(repeats);
        me_decay_spin_->setValue(vel_decay);
        me_gate_spin_->setValue(gate_scale);
        me_pitch_step_spin_->setValue(pitch_step);
        me_quant_check_->setChecked(quant_scale);
        me_prob_spin_->setValue(prob_pct);
    }
    updateNoteEchoUiState();
    applyMutation(QStringLiteral("Apply Echo Preset: %1").arg(label));
}

void ProcessorEditorDialog::applyChordOptimizerPreset(ChordOptPreset preset) {
    if (reloading_) return;
    const ChordOptimizerParams p = ChordOptimizerProcessor::presetParams(preset);
    {
        QSignalBlocker b1(co_preset_combo_);
        QSignalBlocker b2(co_pool_combo_);
        QSignalBlocker b3(co_bass_combo_);
        QSignalBlocker b4(co_min_pitch_spin_);
        QSignalBlocker b5(co_max_pitch_spin_);
        QSignalBlocker b6(co_center_spin_);
        QSignalBlocker b7(co_openness_spin_);
        QSignalBlocker b8(co_common_tone_spin_);
        QSignalBlocker b9(co_contour_combo_);
        QSignalBlocker b10(co_loop_check_);
        QSignalBlocker b11(co_lil_check_);
        QSignalBlocker b12(co_keep_top_check_);
        QSignalBlocker b13(co_cluster_spin_);
        co_preset_combo_->setCurrentIndex(findComboData(co_preset_combo_, static_cast<int>(p.preset), 0));
        co_pool_combo_->setCurrentIndex(findComboData(co_pool_combo_, static_cast<int>(p.voicing_pool), 0));
        co_bass_combo_->setCurrentIndex(findComboData(co_bass_combo_, static_cast<int>(p.bass_strategy), 0));
        co_min_pitch_spin_->setValue(static_cast<int>(p.min_pitch));
        co_max_pitch_spin_->setValue(static_cast<int>(p.max_pitch));
        co_center_spin_->setValue(static_cast<int>(p.target_center));
        co_openness_spin_->setValue(p.openness_pct);
        co_common_tone_spin_->setValue(p.common_tone_weight_pct);
        co_contour_combo_->setCurrentIndex(findComboData(co_contour_combo_, static_cast<int>(p.top_contour), 0));
        co_loop_check_->setChecked(p.loop_aware);
        co_lil_check_->setChecked(p.low_interval_guard);
        co_keep_top_check_->setChecked(p.keep_top_melody);
        co_cluster_spin_->setValue(static_cast<int>(p.cluster_window_ticks));
    }
    updateChordOptimizerUiState();
    applyMutation(QStringLiteral("Apply Chord Optimizer Preset: %1")
                      .arg(QString::fromUtf8(chordOptPresetName(preset))));
}

void ProcessorEditorDialog::updateChordOptimizerUiState() {
    if (co_range_label_ && co_min_pitch_spin_ && co_max_pitch_spin_) {
        const int lo = std::min(co_min_pitch_spin_->value(), co_max_pitch_spin_->value());
        const int hi = std::max(co_min_pitch_spin_->value(), co_max_pitch_spin_->value());
        co_range_label_->setText(
            QStringLiteral("%1 – %2").arg(pitchNumberToName(lo), pitchNumberToName(hi)));
    }
    if (co_center_label_ && co_center_spin_) {
        co_center_label_->setText(pitchNumberToName(co_center_spin_->value()));
    }
    if (co_contour_combo_ && co_keep_top_check_) {
        co_contour_combo_->setEnabled(!co_keep_top_check_->isChecked());
    }
    refreshChordOptimizerStats();
}

void ProcessorEditorDialog::refreshChordOptimizerStats() {
    if (!co_stats_label_) return;
    const MidiBlock* blk = block_id_.isEmpty() ? nullptr : song_.findBlock(block_id_.toStdString());
    const IMidiProcessor* proc = blk ? blk->processors().stage(stage_index_) : nullptr;
    if (!blk || !proc) {
        co_stats_label_->setText(QStringLiteral("Block Analysis: no active block."));
        return;
    }

    // Gather input notes produced by stages [0 .. stage_index_ - 1].
    ProcessorContext ctx;
    ctx.bpm = song_.bpm;
    ctx.root_key = song_.root_key;
    ctx.scale = song_.scale;
    ctx.default_channel = static_cast<uint8_t>(blk->default_channel & 0x0F);

    std::vector<TimedMidiMessage> all_ccs;
    all_ccs.reserve(blk->ccEvents().size());
    for (const auto& ev : blk->ccEvents()) {
        all_ccs.push_back({ev.tick, MidiMessage::cc(ev.channel, ev.cc_number, ev.value)});
    }

    std::vector<NoteEvent> pre_notes = blk->notes();
    if (stage_index_ > 0) {
        ProcessorChain prefix;
        for (size_t i = 0; i < stage_index_; ++i) {
            if (const auto* stg = blk->processors().stage(i)) {
                prefix.add(stg->clone());
            }
        }
        pre_notes = prefix.renderEvents(blk->notes(), all_ccs, blk->length_ticks, ctx).notes;
    }

    // Collect only Dummy CCs bound to this stage.
    std::array<bool, 128> stage_cc_mask{};
    for (const auto& b : proc->ccBindings()) {
        stage_cc_mask[b.cc_number & 0x7F] = true;
    }
    std::vector<TimedMidiMessage> stage_ccs;
    for (const auto& cc : all_ccs) {
        if (cc.msg.type == MidiEventType::ControlChange && stage_cc_mask[cc.msg.data1 & 0x7F]) {
            stage_ccs.push_back(cc);
        }
    }

    ChordOptimizerParams p;
    p.preset = static_cast<ChordOptPreset>(co_preset_combo_->currentData().toInt());
    p.voicing_pool = static_cast<ChordOptVoicingPool>(co_pool_combo_->currentData().toInt());
    p.bass_strategy = static_cast<ChordOptBassStrategy>(co_bass_combo_->currentData().toInt());
    p.min_pitch = static_cast<uint8_t>(co_min_pitch_spin_->value());
    p.max_pitch = static_cast<uint8_t>(co_max_pitch_spin_->value());
    p.target_center = static_cast<uint8_t>(co_center_spin_->value());
    p.openness_pct = co_openness_spin_->value();
    p.common_tone_weight_pct = co_common_tone_spin_->value();
    p.top_contour = static_cast<ChordOptTopContour>(co_contour_combo_->currentData().toInt());
    p.loop_aware = co_loop_check_->isChecked();
    p.low_interval_guard = co_lil_check_->isChecked();
    p.keep_top_melody = co_keep_top_check_->isChecked();
    p.cluster_window_ticks = co_cluster_spin_->value();

    ChordOptStats stats;
    ChordOptimizerProcessor::optimizeBlockNotes(
        pre_notes, p, stage_ccs, proc->ccBindings(), blk->length_ticks, &stats);

    if (stats.chord_count == 0) {
        co_stats_label_->setText(
            QStringLiteral("Block Analysis: No chords (>=2 notes) detected before this stage."));
        return;
    }

    QString pct_str;
    if (stats.input_motion_st > 0) {
        const int delta_pct = static_cast<int>(std::llround(
            100.0 * static_cast<double>(stats.output_motion_st - stats.input_motion_st) /
            static_cast<double>(stats.input_motion_st)));
        pct_str = QStringLiteral(" (%1%2%)")
                      .arg(delta_pct > 0 ? QStringLiteral("+") : QString())
                      .arg(delta_pct);
    }
    QString msg = QStringLiteral("Analyzed %1 chord%2 | Voice motion: %3 → %4 st%5 | Common tones: %6 | Avg spread: %7 st")
                      .arg(stats.chord_count)
                      .arg(stats.chord_count == 1 ? QString() : QStringLiteral("s"))
                      .arg(stats.input_motion_st)
                      .arg(stats.output_motion_st)
                      .arg(pct_str)
                      .arg(stats.common_tones_kept)
                      .arg(stats.avg_spread_st, 0, 'f', 1);
    if (stats.low_interval_fixes > 0) {
        msg += QStringLiteral(" | LIL fixed: %1").arg(stats.low_interval_fixes);
    }
    if (p.loop_aware && stats.chord_count >= 2) {
        msg += QStringLiteral(" (incl. loop wrap)");
    }
    co_stats_label_->setText(msg);
}

}  // namespace midiseq::gui
