#include "SettingsWidget.hpp"

#include "BlockStudioWidget.hpp"
#include "EventListWidget.hpp"
#include "PianoRollWidget.hpp"
#include "ProcessorEditorDialog.hpp"
#include "TooltipManager.hpp"
#include "TrackTimelineWidget.hpp"
#include "TrackerEditorWidget.hpp"
#include "UiThemeManager.hpp"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

namespace midiseq::gui {

namespace {

void populateTimelineZoomCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("25%"), 0.00625);
    combo->addItem(QStringLiteral("50%"), 0.0125);
    combo->addItem(QStringLiteral("75%"), 0.01875);
    combo->addItem(QStringLiteral("100%"), 0.025);
    combo->addItem(QStringLiteral("150%"), 0.0375);
    combo->addItem(QStringLiteral("200%"), 0.05);
    combo->addItem(QStringLiteral("300%"), 0.075);
}

void populatePianoRollZoomCombo(QComboBox* combo) {
    combo->addItem(QStringLiteral("25%"), 0.02);
    combo->addItem(QStringLiteral("50%"), 0.04);
    combo->addItem(QStringLiteral("75%"), 0.06);
    combo->addItem(QStringLiteral("100%"), 0.08);
    combo->addItem(QStringLiteral("150%"), 0.12);
    combo->addItem(QStringLiteral("200%"), 0.16);
    combo->addItem(QStringLiteral("300%"), 0.24);
}

void selectNearestComboDouble(QComboBox* combo, double value) {
    if (!combo || combo->count() == 0) {
        return;
    }
    int best_idx = 0;
    double best_diff = std::fabs(combo->itemData(0).toDouble() - value);
    for (int i = 1; i < combo->count(); ++i) {
        const double diff = std::fabs(combo->itemData(i).toDouble() - value);
        if (diff < best_diff) {
            best_diff = diff;
            best_idx = i;
        }
    }
    QSignalBlocker sb(combo);
    combo->setCurrentIndex(best_idx);
}

void styleColorSwatchButton(QPushButton* btn, const QColor& color) {
    if (!btn) {
        return;
    }
    const QString hex = color.name(QColor::HexRgb);
    const bool light_bg = (color.lightness() > 140);
    btn->setText(hex.toUpper());
    btn->setStyleSheet(
        QStringLiteral(
            "QPushButton { background-color: %1; color: %2; font-family: monospace; "
            "font-weight: bold; border: 1px solid #8892a0; padding: 3px 12px; border-radius: 3px; }")
            .arg(hex, light_bg ? QStringLiteral("#111111") : QStringLiteral("#f5f7fa")));
}

QSpinBox* makeFontSpinBox(const QString& obj_name,
                          const QString& tooltip,
                          int min_px,
                          int max_px,
                          QWidget* parent) {
    auto* spin = new QSpinBox(parent);
    spin->setObjectName(obj_name);
    spin->setRange(min_px, max_px);
    spin->setSuffix(QStringLiteral(" px"));
    spin->setToolTip(tooltip);
    return spin;
}

}  // namespace

SettingsWidget::SettingsWidget(TrackTimelineWidget* timeline,
                               BlockStudioWidget* block_studio,
                               QWidget* parent)
    : QWidget(parent),
      timeline_(timeline),
      block_studio_(block_studio) {
    setObjectName(QStringLiteral("settingsWidget"));
    setMinimumSize(0, 0);
    buildUi();
    syncFromWidgets();

    connect(&TooltipManager::instance(), &TooltipManager::delaySecondsChanged,
            this, [this](double sec) {
                if (tooltip_delay_spin_) {
                    QSignalBlocker sb(tooltip_delay_spin_);
                    tooltip_delay_spin_->setValue(sec);
                }
            });
    connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
            this, [this] { updateColorButtons(); });
}

void SettingsWidget::buildUi() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);

    auto* content = new QWidget(scroll);
    auto* root = new QVBoxLayout(content);
    root->setContentsMargins(16, 14, 16, 16);
    root->setSpacing(12);

    auto* header = new QLabel(QStringLiteral("Workspace Settings"), content);
    header->setStyleSheet(QStringLiteral("font-size: 16px; font-weight: bold;"));
    root->addWidget(header);

    // -----------------------------------------------------------------------
    // 1. General & Tooltips
    // -----------------------------------------------------------------------
    auto* gen_group = new QGroupBox(QStringLiteral("General & Tooltips"), content);
    auto* gen_form = new QFormLayout(gen_group);
    tooltip_delay_spin_ = new QDoubleSpinBox(gen_group);
    tooltip_delay_spin_->setObjectName(QStringLiteral("tooltipDelaySpin"));
    tooltip_delay_spin_->setRange(TooltipManager::kMinDelaySec, TooltipManager::kMaxDelaySec);
    tooltip_delay_spin_->setSingleStep(0.5);
    tooltip_delay_spin_->setDecimals(1);
    tooltip_delay_spin_->setSuffix(QStringLiteral("s"));
    tooltip_delay_spin_->setSpecialValueText(QStringLiteral("Off"));
    tooltip_delay_spin_->setMaximumWidth(120);
    tooltip_delay_spin_->setToolTip(
        QStringLiteral("Tooltip hover delay in seconds (0 / Off disables all tooltips)"));
    gen_form->addRow(QStringLiteral("Tooltip Delay:"), tooltip_delay_spin_);

    auto* preset_dir_row = new QHBoxLayout();
    preset_dir_row->setSpacing(6);
    fx_preset_dir_edit_ = new QLineEdit(gen_group);
    fx_preset_dir_edit_->setObjectName(QStringLiteral("settingsFxPresetDirEdit"));
    fx_preset_dir_edit_->setToolTip(
        QStringLiteral("Folder used to store and scan reusable FX Chain Presets (*.mfx.json)"));
    fx_preset_browse_btn_ = new QPushButton(QStringLiteral("Browse..."), gen_group);
    fx_preset_browse_btn_->setObjectName(QStringLiteral("settingsFxPresetBrowseBtn"));
    fx_preset_browse_btn_->setToolTip(
        QStringLiteral("Choose a custom directory for FX Chain Presets"));
    fx_preset_reset_btn_ = new QPushButton(QStringLiteral("Default"), gen_group);
    fx_preset_reset_btn_->setObjectName(QStringLiteral("settingsFxPresetDefaultBtn"));
    fx_preset_reset_btn_->setToolTip(
        QStringLiteral("Reset FX Presets folder to the default configuration directory"));
    preset_dir_row->addWidget(fx_preset_dir_edit_, 1);
    preset_dir_row->addWidget(fx_preset_browse_btn_);
    preset_dir_row->addWidget(fx_preset_reset_btn_);
    gen_form->addRow(QStringLiteral("FX Presets Folder:"), preset_dir_row);

    pr_remember_len_check_ = new QCheckBox(
        QStringLiteral("Remember last edited note length (Ctrl+C to capture)"), gen_group);
    pr_remember_len_check_->setObjectName(QStringLiteral("settingsPrRememberNoteLenCheck"));
    pr_remember_len_check_->setToolTip(
        QStringLiteral("When drawing notes with the mouse or Ins key in Tracks or Blocks Piano Roll, reuse the last edited or Ctrl+C-captured note duration"));
    gen_form->addRow(QStringLiteral("Piano Roll Draw:"), pr_remember_len_check_);

    auto* met_vol_row = new QHBoxLayout();
    met_vol_row->setSpacing(8);
    metronome_vol_slider_ = new QSlider(Qt::Horizontal, gen_group);
    metronome_vol_slider_->setObjectName(QStringLiteral("settingsMetronomeVolumeSlider"));
    metronome_vol_slider_->setRange(0, 100);
    metronome_vol_slider_->setValue(75);
    metronome_vol_slider_->setMaximumWidth(180);
    metronome_vol_slider_->setToolTip(QStringLiteral(
        "Metronome click volume percentage (0%-100%) for Audio and MIDI Ch 10 Hi-Hat during Rec (Live)"));
    metronome_vol_spin_ = new QSpinBox(gen_group);
    metronome_vol_spin_->setObjectName(QStringLiteral("settingsMetronomeVolumeSpin"));
    metronome_vol_spin_->setRange(0, 100);
    metronome_vol_spin_->setValue(75);
    metronome_vol_spin_->setSuffix(QStringLiteral("%"));
    metronome_vol_spin_->setMaximumWidth(74);
    metronome_vol_spin_->setToolTip(QStringLiteral(
        "Metronome click volume percentage (0%-100%) during Rec (Live)"));
    met_vol_row->addWidget(metronome_vol_slider_);
    met_vol_row->addWidget(metronome_vol_spin_);
    met_vol_row->addStretch(1);
    gen_form->addRow(QStringLiteral("Metronome Volume:"), met_vol_row);

    count_in_combo_ = new QComboBox(gen_group);
    count_in_combo_->setObjectName(QStringLiteral("settingsCountInCombo"));
    count_in_combo_->addItem(QStringLiteral("Off"), 0);
    count_in_combo_->addItem(QStringLiteral("1 Bar"), 1);
    count_in_combo_->addItem(QStringLiteral("2 Bars"), 2);
    count_in_combo_->setCurrentIndex(1);  // Default: 1 Bar
    count_in_combo_->setMaximumWidth(140);
    count_in_combo_->setToolTip(QStringLiteral(
        "Count-in pre-roll bars before recording starts when Rec (Live) is armed (requires Metronome Audio or Ch10 HH)"));
    gen_form->addRow(QStringLiteral("Rec Count-In:"), count_in_combo_);

    hs_auto_dump_check_ = new QCheckBox(
        QStringLiteral("Auto-dump HybridSynths state on Save Project"), gen_group);
    hs_auto_dump_check_->setObjectName(QStringLiteral("settingsHsAutoDumpCheck"));
    hs_auto_dump_check_->setChecked(true);
    hs_auto_dump_check_->setToolTip(QStringLiteral(
        "When connected to HybridSynths / MIDI In, automatically snapshot its full state into .msq.json on Save/Save As "
        "(offline saves always preserve existing stored state)."));
    gen_form->addRow(QString(), hs_auto_dump_check_);

    hs_auto_restore_check_ = new QCheckBox(
        QStringLiteral("Auto-launch && restore HybridSynths on Open Project"), gen_group);
    hs_auto_restore_check_->setObjectName(QStringLiteral("settingsHsAutoRestoreCheck"));
    hs_auto_restore_check_->setChecked(true);
    hs_auto_restore_check_->setToolTip(QStringLiteral(
        "When opening a project containing hybridsynths_state, automatically launch HybridSynths (with --no-autostart if stopped), "
        "restore its state, and exclusively connect MIDI Out."));
    gen_form->addRow(QString(), hs_auto_restore_check_);
    root->addWidget(gen_group);

    connect(hs_auto_dump_check_, &QCheckBox::toggled,
            this, &SettingsWidget::hybridSynthsAutoDumpChanged);
    connect(hs_auto_restore_check_, &QCheckBox::toggled,
            this, &SettingsWidget::hybridSynthsAutoRestoreChanged);

    connect(count_in_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (count_in_combo_) {
                    emit countInBarsChanged(count_in_combo_->currentData().toInt());
                }
            });

    connect(metronome_vol_slider_, &QSlider::valueChanged,
            this, [this](int pct) {
                if (metronome_vol_spin_) {
                    QSignalBlocker sb(metronome_vol_spin_);
                    metronome_vol_spin_->setValue(pct);
                }
                emit metronomeVolumeChanged(pct);
            });
    connect(metronome_vol_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int pct) {
                if (metronome_vol_slider_) {
                    QSignalBlocker sb(metronome_vol_slider_);
                    metronome_vol_slider_->setValue(pct);
                }
                emit metronomeVolumeChanged(pct);
            });

    connect(pr_remember_len_check_, &QCheckBox::toggled,
            this, [](bool checked) {
                PianoRollWidget::setRememberLastNoteLength(checked, true);
            });

    connect(tooltip_delay_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [](double v) {
                TooltipManager::instance().setDelaySeconds(v, true);
            });
    connect(fx_preset_dir_edit_, &QLineEdit::editingFinished, this, [this] {
        BlockStudioWidget::setFxPresetDirectory(fx_preset_dir_edit_->text().trimmed(), true);
        QSignalBlocker sb(fx_preset_dir_edit_);
        fx_preset_dir_edit_->setText(BlockStudioWidget::fxPresetDirectory());
    });
    connect(fx_preset_browse_btn_, &QPushButton::clicked, this, [this] {
        const QString picked = QFileDialog::getExistingDirectory(
            this,
            QStringLiteral("Select FX Presets Folder"),
            BlockStudioWidget::fxPresetDirectory());
        if (!picked.isEmpty()) {
            BlockStudioWidget::setFxPresetDirectory(picked, true);
            QSignalBlocker sb(fx_preset_dir_edit_);
            fx_preset_dir_edit_->setText(BlockStudioWidget::fxPresetDirectory());
        }
    });
    connect(fx_preset_reset_btn_, &QPushButton::clicked, this, [this] {
        BlockStudioWidget::setFxPresetDirectory(QString(), true);
        QSignalBlocker sb(fx_preset_dir_edit_);
        fx_preset_dir_edit_->setText(BlockStudioWidget::fxPresetDirectory());
    });

    // -----------------------------------------------------------------------
    // 2. Fonts & Zoom
    // -----------------------------------------------------------------------
    auto* fz_group = new QGroupBox(QStringLiteral("Fonts & Zoom"), content);
    auto* fz_vbox = new QVBoxLayout(fz_group);
    auto* fz_grid = new QHBoxLayout();
    fz_grid->setSpacing(20);

    // Tracks column
    auto* tracks_box = new QGroupBox(QStringLiteral("Tracks Workspace"), fz_group);
    auto* tracks_form = new QFormLayout(tracks_box);
    tracks_table_font_spin_ = makeFontSpinBox(
        QStringLiteral("settingsTracksTableFontSpin"),
        QStringLiteral("Tracks 16-channel table font size (also adjusts Clip Timeline row height)"),
        TrackTimelineWidget::kMinTrackFontPx, TrackTimelineWidget::kMaxTrackFontPx, tracks_box);
    timeline_zoom_combo_ = new QComboBox(tracks_box);
    timeline_zoom_combo_->setObjectName(QStringLiteral("settingsTimelineZoomCombo"));
    populateTimelineZoomCombo(timeline_zoom_combo_);
    timeline_zoom_combo_->setToolTip(QStringLiteral("Default horizontal zoom level for the Clip Timeline"));
    clip_lib_font_spin_ = makeFontSpinBox(
        QStringLiteral("settingsClipLibraryFontSpin"),
        QStringLiteral("Clip Library panel list font size"),
        TrackTimelineWidget::kMinDrawerFontPx, TrackTimelineWidget::kMaxDrawerFontPx, tracks_box);
    tracks_pr_zoom_combo_ = new QComboBox(tracks_box);
    tracks_pr_zoom_combo_->setObjectName(QStringLiteral("settingsTracksPianoRollZoomCombo"));
    populatePianoRollZoomCombo(tracks_pr_zoom_combo_);
    tracks_pr_zoom_combo_->setToolTip(QStringLiteral("Horizontal zoom level for the Melody Piano Roll in Tracks"));
    tracks_tracker_font_spin_ = makeFontSpinBox(
        QStringLiteral("settingsTracksTrackerFontSpin"),
        QStringLiteral("Font size for the Melody Tracker editor in Tracks"),
        TrackerEditorWidget::kMinFontPx, TrackerEditorWidget::kMaxFontPx, tracks_box);
    marker_font_spin_ = makeFontSpinBox(
        QStringLiteral("settingsMarkerFontSpin"),
        QStringLiteral("Font size for Clip Timeline Bar ruler Marker labels and Marker search dropdown"),
        TrackTimelineWidget::kMinMarkerFontPx, TrackTimelineWidget::kMaxMarkerFontPx, tracks_box);
    tracks_form->addRow(QStringLiteral("Tracks Table Font:"), tracks_table_font_spin_);
    tracks_form->addRow(QStringLiteral("Clip Timeline Zoom:"), timeline_zoom_combo_);
    tracks_form->addRow(QStringLiteral("Clip Library Font:"), clip_lib_font_spin_);
    tracks_form->addRow(QStringLiteral("Melody Piano Roll Zoom:"), tracks_pr_zoom_combo_);
    tracks_form->addRow(QStringLiteral("Melody Tracker Font:"), tracks_tracker_font_spin_);
    tracks_form->addRow(QStringLiteral("Marker Font:"), marker_font_spin_);
    fz_grid->addWidget(tracks_box, 1);

    // Blocks & Shared column
    auto* blocks_box = new QGroupBox(QStringLiteral("Blocks Workspace & Shared"), fz_group);
    auto* blocks_form = new QFormLayout(blocks_box);
    block_pool_font_spin_ = makeFontSpinBox(
        QStringLiteral("settingsBlockPoolFontSpin"),
        QStringLiteral("Block Pool list font size in Blocks workspace"),
        BlockStudioWidget::kMinPoolFontPx, BlockStudioWidget::kMaxPoolFontPx, blocks_box);
    fx_rack_font_spin_ = makeFontSpinBox(
        QStringLiteral("settingsFxRackFontSpin"),
        QStringLiteral("MIDI Insert FX Rack list font size in Blocks workspace"),
        BlockStudioWidget::kMinFxFontPx, BlockStudioWidget::kMaxFxFontPx, blocks_box);
    fx_help_font_spin_ = makeFontSpinBox(
        QStringLiteral("settingsFxHelpFontSpin"),
        QStringLiteral("Font size for the MIDI Insert FX Guide (?) help window"),
        ProcessorEditorDialog::kMinHelpFontPx, ProcessorEditorDialog::kMaxHelpFontPx, blocks_box);
    blocks_pr_zoom_combo_ = new QComboBox(blocks_box);
    blocks_pr_zoom_combo_->setObjectName(QStringLiteral("settingsBlocksPianoRollZoomCombo"));
    populatePianoRollZoomCombo(blocks_pr_zoom_combo_);
    blocks_pr_zoom_combo_->setToolTip(QStringLiteral("Horizontal zoom level for the Piano Roll in Blocks"));
    blocks_tracker_font_spin_ = makeFontSpinBox(
        QStringLiteral("settingsBlocksTrackerFontSpin"),
        QStringLiteral("Font size for the Tracker editor in Blocks"),
        TrackerEditorWidget::kMinFontPx, TrackerEditorWidget::kMaxFontPx, blocks_box);
    event_list_font_spin_ = makeFontSpinBox(
        QStringLiteral("settingsEventListFontSpin"),
        QStringLiteral("Shared font size for MIDI Event List editors in Tracks and Blocks"),
        EventListWidget::kMinFontPx, EventListWidget::kMaxFontPx, blocks_box);
    blocks_form->addRow(QStringLiteral("Block Pool Font:"), block_pool_font_spin_);
    blocks_form->addRow(QStringLiteral("FX Rack Font:"), fx_rack_font_spin_);
    blocks_form->addRow(QStringLiteral("FX Help Font:"), fx_help_font_spin_);
    blocks_form->addRow(QStringLiteral("Blocks Piano Roll Zoom:"), blocks_pr_zoom_combo_);
    blocks_form->addRow(QStringLiteral("Blocks Tracker Font:"), blocks_tracker_font_spin_);
    blocks_form->addRow(QStringLiteral("Event List Font (Shared):"), event_list_font_spin_);
    fz_grid->addWidget(blocks_box, 1);
    fz_vbox->addLayout(fz_grid);

    auto* fz_btn_row = new QHBoxLayout();
    fz_btn_row->addStretch(1);
    auto* reset_fz_btn = new QPushButton(QStringLiteral("Reset Fonts & Zoom"), fz_group);
    reset_fz_btn->setObjectName(QStringLiteral("settingsResetFontsZoomBtn"));
    reset_fz_btn->setToolTip(QStringLiteral("Restore all pane font sizes and zoom levels to factory defaults"));
    fz_btn_row->addWidget(reset_fz_btn);
    fz_vbox->addLayout(fz_btn_row);
    root->addWidget(fz_group);

    connect(tracks_table_font_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                if (timeline_) timeline_->setTrackTableFontSizePx(v, true);
            });
    connect(timeline_zoom_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (timeline_ && idx >= 0) {
                    timeline_->setZoomPixelsPerTick(timeline_zoom_combo_->itemData(idx).toDouble(), true);
                }
            });
    connect(clip_lib_font_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                if (timeline_) timeline_->setDrawerFontSizePx(v, true);
            });
    connect(tracks_pr_zoom_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (timeline_ && timeline_->melodyPianoRoll() && idx >= 0) {
                    timeline_->melodyPianoRoll()->setZoomPixelsPerTick(
                        tracks_pr_zoom_combo_->itemData(idx).toDouble(), true);
                }
            });
    connect(tracks_tracker_font_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                if (timeline_ && timeline_->melodyTrackerEditor()) {
                    timeline_->melodyTrackerEditor()->setFontSizePx(v, true);
                }
            });
    connect(marker_font_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                if (timeline_) {
                    timeline_->setMarkerFontSizePx(v, true);
                }
            });
    connect(block_pool_font_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                if (block_studio_) block_studio_->setPoolFontSizePx(v, true);
            });
    connect(fx_rack_font_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                if (block_studio_) block_studio_->setFxFontSizePx(v, true);
            });
    connect(fx_help_font_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                ProcessorEditorDialog::setHelpFontSizePx(v, true);
                if (block_studio_ && block_studio_->processorEditor()) {
                    block_studio_->processorEditor()->refreshHelpFont();
                }
            });
    connect(blocks_pr_zoom_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (block_studio_ && block_studio_->pianoRoll() && idx >= 0) {
                    block_studio_->pianoRoll()->setZoomPixelsPerTick(
                        blocks_pr_zoom_combo_->itemData(idx).toDouble(), true);
                }
            });
    connect(blocks_tracker_font_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                if (block_studio_ && block_studio_->trackerEditor()) {
                    block_studio_->trackerEditor()->setFontSizePx(v, true);
                }
            });
    connect(event_list_font_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
                if (timeline_ && timeline_->melodyEventList()) {
                    timeline_->melodyEventList()->setFontSizePx(v, true);
                } else if (block_studio_ && block_studio_->eventList()) {
                    block_studio_->eventList()->setFontSizePx(v, true);
                }
            });
    connect(reset_fz_btn, &QPushButton::clicked, this, [this] { resetFontsAndZoom(); });

    // -----------------------------------------------------------------------
    // 3. Appearance & Colors
    // -----------------------------------------------------------------------
    auto* theme_group = new QGroupBox(QStringLiteral("Appearance & Colors"), content);
    auto* theme_vbox = new QVBoxLayout(theme_group);
    auto* theme_form = new QFormLayout();

    overview_box_color_btn_ = new QPushButton(theme_group);
    overview_box_color_btn_->setObjectName(QStringLiteral("settingsOverviewBoxColorBtn"));
    overview_box_color_btn_->setMaximumWidth(140);
    overview_box_color_btn_->setToolTip(
        QStringLiteral("Choose the Song Overview viewport rectangle border and handle color"));
    overview_box_width_spin_ = new QSpinBox(theme_group);
    overview_box_width_spin_->setObjectName(QStringLiteral("settingsOverviewBoxWidthSpin"));
    overview_box_width_spin_->setRange(UiThemeManager::kMinOverviewBoxWidth,
                                       UiThemeManager::kMaxOverviewBoxWidth);
    overview_box_width_spin_->setSuffix(QStringLiteral(" px"));
    overview_box_width_spin_->setMaximumWidth(120);
    overview_box_width_spin_->setToolTip(
        QStringLiteral("Border line thickness (1-5 px) for the Song Overview viewport rectangle"));
    overview_show_clips_check_ = new QCheckBox(QStringLiteral("Show Clip Thumbnails"), theme_group);
    overview_show_clips_check_->setObjectName(QStringLiteral("settingsOverviewShowClipsCheck"));
    overview_show_clips_check_->setToolTip(
        QStringLiteral("Show or hide 16-track mini clip thumbnails in the Song Overview strip"));
    auto* dim_row = new QHBoxLayout();
    dim_row->setSpacing(8);
    spotlight_dim_slider_ = new QSlider(Qt::Horizontal, theme_group);
    spotlight_dim_slider_->setObjectName(QStringLiteral("settingsSpotlightDimSlider"));
    spotlight_dim_slider_->setRange(UiThemeManager::kMinSpotlightDimPct,
                                    UiThemeManager::kMaxSpotlightDimPct);
    spotlight_dim_slider_->setMaximumWidth(180);
    spotlight_dim_slider_->setToolTip(
        QStringLiteral("Adjust backdrop dim opacity (20%-95%) while holding Tab for Focus Spotlight"));
    spotlight_dim_spin_ = new QSpinBox(theme_group);
    spotlight_dim_spin_->setObjectName(QStringLiteral("settingsSpotlightDimSpin"));
    spotlight_dim_spin_->setRange(UiThemeManager::kMinSpotlightDimPct,
                                  UiThemeManager::kMaxSpotlightDimPct);
    spotlight_dim_spin_->setSuffix(QStringLiteral("%"));
    spotlight_dim_spin_->setMaximumWidth(74);
    spotlight_dim_spin_->setToolTip(
        QStringLiteral("Backdrop dim opacity percentage (20%-95%) while holding Tab for Focus Spotlight"));
    dim_row->addWidget(spotlight_dim_slider_);
    dim_row->addWidget(spotlight_dim_spin_);
    dim_row->addStretch(1);
    auto* marker_op_row = new QHBoxLayout();
    marker_op_row->setSpacing(8);
    marker_fill_opacity_slider_ = new QSlider(Qt::Horizontal, theme_group);
    marker_fill_opacity_slider_->setObjectName(QStringLiteral("settingsMarkerFillOpacitySlider"));
    marker_fill_opacity_slider_->setRange(UiThemeManager::kMinMarkerFillOpacityPct,
                                            UiThemeManager::kMaxMarkerFillOpacityPct);
    marker_fill_opacity_slider_->setMaximumWidth(180);
    marker_fill_opacity_slider_->setToolTip(
        QStringLiteral("Adjust Marker color fill opacity (10%-100%) for both Song Overview and Clip Timeline Bar ruler"));
    marker_fill_opacity_spin_ = new QSpinBox(theme_group);
    marker_fill_opacity_spin_->setObjectName(QStringLiteral("settingsMarkerFillOpacitySpin"));
    marker_fill_opacity_spin_->setRange(UiThemeManager::kMinMarkerFillOpacityPct,
                                          UiThemeManager::kMaxMarkerFillOpacityPct);
    marker_fill_opacity_spin_->setSuffix(QStringLiteral("%"));
    marker_fill_opacity_spin_->setMaximumWidth(74);
    marker_fill_opacity_spin_->setToolTip(
        QStringLiteral("Marker color fill opacity percentage (10%-100%) for Song Overview and Clip Timeline Bar ruler"));
    marker_op_row->addWidget(marker_fill_opacity_slider_);
    marker_op_row->addWidget(marker_fill_opacity_spin_);
    marker_op_row->addStretch(1);
    focus_accent_color_btn_ = new QPushButton(theme_group);
    focus_accent_color_btn_->setObjectName(QStringLiteral("settingsFocusAccentColorBtn"));
    focus_accent_color_btn_->setMaximumWidth(140);
    focus_accent_color_btn_->setToolTip(
        QStringLiteral("Choose active pane border and selection accent color (default Aqua Blue #4FC3F7)"));
    selection_bg_color_btn_ = new QPushButton(theme_group);
    selection_bg_color_btn_->setObjectName(QStringLiteral("settingsSelectionBgColorBtn"));
    selection_bg_color_btn_->setMaximumWidth(140);
    selection_bg_color_btn_->setToolTip(
        QStringLiteral("Choose selected cell/row background highlight color (default #2F4F6F)"));

    theme_form->addRow(QStringLiteral("Overview Box Color:"), overview_box_color_btn_);
    theme_form->addRow(QStringLiteral("Overview Box Thickness:"), overview_box_width_spin_);
    theme_form->addRow(QStringLiteral("Overview Clips:"), overview_show_clips_check_);
    theme_form->addRow(QStringLiteral("Spotlight Dim:"), dim_row);
    theme_form->addRow(QStringLiteral("Marker Fill Opacity:"), marker_op_row);
    theme_form->addRow(QStringLiteral("Active / Focus Accent:"), focus_accent_color_btn_);
    theme_form->addRow(QStringLiteral("Selection Background:"), selection_bg_color_btn_);
    theme_vbox->addLayout(theme_form);

    // Quick color presets row
    auto* preset_row = new QHBoxLayout();
    preset_row->addWidget(new QLabel(QStringLiteral("Presets:"), theme_group));
    auto addPresetBtn = [&](const QString& label,
                            const QString& tip,
                            const QColor& box,
                            int width_px,
                            const QColor& accent,
                            const QColor& sel_bg) {
        auto* btn = new QPushButton(label, theme_group);
        btn->setToolTip(tip);
        connect(btn, &QPushButton::clicked, this, [box, width_px, accent, sel_bg] {
            UiThemeManager::instance().applyPreset(box, width_px, accent, sel_bg, true);
        });
        preset_row->addWidget(btn);
    };
    addPresetBtn(QStringLiteral("Classic Aqua"),
                 QStringLiteral("Apply default Aqua Blue (#4FC3F7) focus & Orange-Red (#FF5722) overview box"),
                 QColor(255, 87, 34), 2, QColor(79, 195, 247), QColor(47, 79, 111));
    addPresetBtn(QStringLiteral("Warm Amber"),
                 QStringLiteral("Apply warm Amber focus & Gold overview box preset"),
                 QColor(255, 193, 7), 2, QColor(255, 183, 77), QColor(84, 62, 34));
    addPresetBtn(QStringLiteral("Mint Emerald"),
                 QStringLiteral("Apply Mint Emerald focus & Coral overview box preset"),
                 QColor(255, 112, 67), 2, QColor(56, 217, 169), QColor(33, 74, 68));
    addPresetBtn(QStringLiteral("Soft Violet"),
                 QStringLiteral("Apply Soft Violet focus & Rose overview box preset"),
                 QColor(240, 98, 146), 2, QColor(179, 157, 219), QColor(64, 52, 92));
    addPresetBtn(QStringLiteral("High Contrast"),
                 QStringLiteral("Apply thick Yellow overview box & bright Cyan focus accent"),
                 QColor(255, 234, 0), 3, QColor(0, 229, 255), QColor(24, 72, 96));
    preset_row->addStretch(1);
    auto* reset_theme_btn = new QPushButton(QStringLiteral("Reset Appearance"), theme_group);
    reset_theme_btn->setObjectName(QStringLiteral("settingsResetAppearanceBtn"));
    reset_theme_btn->setToolTip(QStringLiteral("Restore overview box and active highlight colors to defaults"));
    preset_row->addWidget(reset_theme_btn);
    theme_vbox->addLayout(preset_row);
    root->addWidget(theme_group);

    connect(overview_box_color_btn_, &QPushButton::clicked, this, [this] {
        pickColorForButton(QStringLiteral("Overview Box Color"),
                           UiThemeManager::instance().overviewBoxColor(),
                           [](const QColor& c) { UiThemeManager::instance().setOverviewBoxColor(c, true); });
    });
    connect(overview_box_width_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [](int w) {
                UiThemeManager::instance().setOverviewBoxLineWidth(w, true);
            });
    connect(overview_show_clips_check_, &QCheckBox::toggled,
            this, [](bool checked) {
                UiThemeManager::instance().setShowOverviewClips(checked, true);
            });
    connect(spotlight_dim_slider_, &QSlider::valueChanged,
            this, [](int pct) {
                UiThemeManager::instance().setSpotlightDimPercent(pct, true);
            });
    connect(spotlight_dim_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [](int pct) {
                UiThemeManager::instance().setSpotlightDimPercent(pct, true);
            });
    connect(marker_fill_opacity_slider_, &QSlider::valueChanged,
            this, [](int pct) {
                UiThemeManager::instance().setMarkerFillOpacityPercent(pct, true);
            });
    connect(marker_fill_opacity_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [](int pct) {
                UiThemeManager::instance().setMarkerFillOpacityPercent(pct, true);
            });
    connect(focus_accent_color_btn_, &QPushButton::clicked, this, [this] {
        pickColorForButton(QStringLiteral("Active / Focus Accent Color"),
                           UiThemeManager::instance().focusAccentColor(),
                           [](const QColor& c) { UiThemeManager::instance().setFocusAccentColor(c, true); });
    });
    connect(selection_bg_color_btn_, &QPushButton::clicked, this, [this] {
        pickColorForButton(QStringLiteral("Selection Background Color"),
                           UiThemeManager::instance().selectionBgColor(),
                           [](const QColor& c) { UiThemeManager::instance().setSelectionBgColor(c, true); });
    });
    connect(reset_theme_btn, &QPushButton::clicked, this, [] {
        UiThemeManager::instance().resetToDefaults(true);
    });

    root->addStretch(1);
    scroll->setWidget(content);
}

void SettingsWidget::pickColorForButton(const QString& title,
                                        const QColor& current,
                                        const std::function<void(const QColor&)>& apply_fn) {
    const QColor chosen = QColorDialog::getColor(current, this, title);
    if (chosen.isValid() && apply_fn) {
        apply_fn(chosen);
    }
}

void SettingsWidget::updateColorButtons() {
    const auto& theme = UiThemeManager::instance();
    styleColorSwatchButton(overview_box_color_btn_, theme.overviewBoxColor());
    styleColorSwatchButton(focus_accent_color_btn_, theme.focusAccentColor());
    styleColorSwatchButton(selection_bg_color_btn_, theme.selectionBgColor());
    if (overview_box_width_spin_) {
        QSignalBlocker sb(overview_box_width_spin_);
        overview_box_width_spin_->setValue(theme.overviewBoxLineWidth());
    }
    if (overview_show_clips_check_) {
        QSignalBlocker sb(overview_show_clips_check_);
        overview_show_clips_check_->setChecked(theme.showOverviewClips());
    }
    if (spotlight_dim_slider_) {
        QSignalBlocker sb(spotlight_dim_slider_);
        spotlight_dim_slider_->setValue(theme.spotlightDimPercent());
    }
    if (spotlight_dim_spin_) {
        QSignalBlocker sb(spotlight_dim_spin_);
        spotlight_dim_spin_->setValue(theme.spotlightDimPercent());
    }
    if (marker_fill_opacity_slider_) {
        QSignalBlocker sb(marker_fill_opacity_slider_);
        marker_fill_opacity_slider_->setValue(theme.markerFillOpacityPercent());
    }
    if (marker_fill_opacity_spin_) {
        QSignalBlocker sb(marker_fill_opacity_spin_);
        marker_fill_opacity_spin_->setValue(theme.markerFillOpacityPercent());
    }
}

void SettingsWidget::resetFontsAndZoom() {
    if (timeline_) {
        timeline_->resetTrackTableFontSize(true);
        timeline_->resetZoom(true);
        timeline_->setDrawerFontSizePx(TrackTimelineWidget::kDefaultDrawerFontPx, true);
        timeline_->resetMarkerFontSize(true);
        if (timeline_->melodyPianoRoll()) {
            timeline_->melodyPianoRoll()->resetZoom(true);
        }
        if (timeline_->melodyTrackerEditor()) {
            timeline_->melodyTrackerEditor()->setFontSizePx(TrackerEditorWidget::kDefaultFontPx, true);
        }
        if (timeline_->melodyEventList()) {
            timeline_->melodyEventList()->resetFontSize(true);
        }
    }
    if (block_studio_) {
        block_studio_->setPoolFontSizePx(BlockStudioWidget::kDefaultPoolFontPx, true);
        block_studio_->resetFxFontSize(true);
        ProcessorEditorDialog::resetHelpFontSize(true);
        if (block_studio_->processorEditor()) {
            block_studio_->processorEditor()->refreshHelpFont();
        }
        if (block_studio_->pianoRoll()) {
            block_studio_->pianoRoll()->resetZoom(true);
        }
        if (block_studio_->trackerEditor()) {
            block_studio_->trackerEditor()->setFontSizePx(TrackerEditorWidget::kDefaultFontPx, true);
        }
        if (block_studio_->eventList()) {
            block_studio_->eventList()->resetFontSize(true);
        }
    }
    syncFromWidgets();
}

void SettingsWidget::setMetronomeVolumePercent(int pct) {
    const int clamped = std::clamp(pct, 0, 100);
    if (metronome_vol_slider_) {
        QSignalBlocker sb(metronome_vol_slider_);
        metronome_vol_slider_->setValue(clamped);
    }
    if (metronome_vol_spin_) {
        QSignalBlocker sb(metronome_vol_spin_);
        metronome_vol_spin_->setValue(clamped);
    }
}

void SettingsWidget::setCountInBars(int bars) {
    if (!count_in_combo_) {
        return;
    }
    const int clamped = std::clamp(bars, 0, 2);
    const int idx = count_in_combo_->findData(clamped);
    if (idx >= 0) {
        QSignalBlocker sb(count_in_combo_);
        count_in_combo_->setCurrentIndex(idx);
    }
}

void SettingsWidget::setHybridSynthsAutoDump(bool enabled) {
    if (hs_auto_dump_check_) {
        QSignalBlocker sb(hs_auto_dump_check_);
        hs_auto_dump_check_->setChecked(enabled);
    }
}

void SettingsWidget::setHybridSynthsAutoRestore(bool enabled) {
    if (hs_auto_restore_check_) {
        QSignalBlocker sb(hs_auto_restore_check_);
        hs_auto_restore_check_->setChecked(enabled);
    }
}

void SettingsWidget::syncFromWidgets() {
    if (tooltip_delay_spin_) {
        QSignalBlocker sb(tooltip_delay_spin_);
        tooltip_delay_spin_->setValue(TooltipManager::instance().delaySeconds());
    }
    if (fx_preset_dir_edit_) {
        QSignalBlocker sb(fx_preset_dir_edit_);
        fx_preset_dir_edit_->setText(BlockStudioWidget::fxPresetDirectory());
    }
    if (pr_remember_len_check_) {
        QSignalBlocker sb(pr_remember_len_check_);
        pr_remember_len_check_->setChecked(PianoRollWidget::rememberLastNoteLength());
    }
    if (timeline_) {
        if (tracks_table_font_spin_) {
            QSignalBlocker sb(tracks_table_font_spin_);
            tracks_table_font_spin_->setValue(timeline_->trackTableFontSizePx());
        }
        selectNearestComboDouble(timeline_zoom_combo_, timeline_->pixelsPerTick());
        if (clip_lib_font_spin_) {
            QSignalBlocker sb(clip_lib_font_spin_);
            clip_lib_font_spin_->setValue(timeline_->drawerFontSizePx());
        }
        if (timeline_->melodyPianoRoll()) {
            selectNearestComboDouble(tracks_pr_zoom_combo_, timeline_->melodyPianoRoll()->pixelsPerTick());
        }
        if (timeline_->melodyTrackerEditor() && tracks_tracker_font_spin_) {
            QSignalBlocker sb(tracks_tracker_font_spin_);
            tracks_tracker_font_spin_->setValue(timeline_->melodyTrackerEditor()->fontSizePx());
        }
        if (marker_font_spin_) {
            QSignalBlocker sb(marker_font_spin_);
            marker_font_spin_->setValue(timeline_->markerFontSizePx());
        }
        if (timeline_->melodyEventList() && event_list_font_spin_) {
            QSignalBlocker sb(event_list_font_spin_);
            event_list_font_spin_->setValue(timeline_->melodyEventList()->fontSizePx());
        }
    }
    if (block_studio_) {
        if (block_pool_font_spin_) {
            QSignalBlocker sb(block_pool_font_spin_);
            block_pool_font_spin_->setValue(block_studio_->poolFontSizePx());
        }
        if (fx_rack_font_spin_) {
            QSignalBlocker sb(fx_rack_font_spin_);
            fx_rack_font_spin_->setValue(block_studio_->fxFontSizePx());
        }
        if (fx_help_font_spin_) {
            QSignalBlocker sb(fx_help_font_spin_);
            fx_help_font_spin_->setValue(ProcessorEditorDialog::helpFontSizePx());
        }
        if (block_studio_->pianoRoll()) {
            selectNearestComboDouble(blocks_pr_zoom_combo_, block_studio_->pianoRoll()->pixelsPerTick());
        }
        if (block_studio_->trackerEditor() && blocks_tracker_font_spin_) {
            QSignalBlocker sb(blocks_tracker_font_spin_);
            blocks_tracker_font_spin_->setValue(block_studio_->trackerEditor()->fontSizePx());
        }
        if (!timeline_ && block_studio_->eventList() && event_list_font_spin_) {
            QSignalBlocker sb(event_list_font_spin_);
            event_list_font_spin_->setValue(block_studio_->eventList()->fontSizePx());
        }
    }
    updateColorButtons();
}

}  // namespace midiseq::gui
