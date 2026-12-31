#pragma once

#include <QColor>
#include <QWidget>
#include <functional>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLineEdit;
class QPushButton;
class QSlider;
class QSpinBox;

namespace midiseq::gui {

class BlockStudioWidget;
class TrackTimelineWidget;

// Dedicated Settings tab (West tab bar bottom item) centralizing:
// 1. Tooltip hover delay (removed from top transport toolbar)
// 2. Per-pane font sizes & horizontal zoom levels (Tracks / Blocks / Shared)
// 3. Appearance & colors (Overview viewport box color/width, focus accent, selection bg)
class SettingsWidget : public QWidget {
    Q_OBJECT

public:
    explicit SettingsWidget(TrackTimelineWidget* timeline,
                            BlockStudioWidget* block_studio,
                            QWidget* parent = nullptr);

    // Pull latest values from live widgets, TooltipManager, and UiThemeManager.
    void syncFromWidgets();

    QDoubleSpinBox* tooltipDelaySpin() const noexcept { return tooltip_delay_spin_; }
    QLineEdit* fxPresetDirEdit() const noexcept { return fx_preset_dir_edit_; }
    QCheckBox* pianoRollRememberLengthCheck() const noexcept { return pr_remember_len_check_; }
    QSlider* metronomeVolumeSlider() const noexcept { return metronome_vol_slider_; }
    QSpinBox* metronomeVolumeSpin() const noexcept { return metronome_vol_spin_; }
    void setMetronomeVolumePercent(int pct);
    QComboBox* countInCombo() const noexcept { return count_in_combo_; }
    void setCountInBars(int bars);
    QCheckBox* hybridSynthsAutoDumpCheck() const noexcept { return hs_auto_dump_check_; }
    QCheckBox* hybridSynthsAutoRestoreCheck() const noexcept { return hs_auto_restore_check_; }
    void setHybridSynthsAutoDump(bool enabled);
    void setHybridSynthsAutoRestore(bool enabled);
    QSpinBox* fxRackFontSpin() const noexcept { return fx_rack_font_spin_; }
    QSpinBox* fxHelpFontSpin() const noexcept { return fx_help_font_spin_; }
    QSpinBox* markerFontSpin() const noexcept { return marker_font_spin_; }
    QSpinBox* overviewBoxWidthSpin() const noexcept { return overview_box_width_spin_; }
    QCheckBox* overviewShowClipsCheck() const noexcept { return overview_show_clips_check_; }
    QSlider* spotlightDimSlider() const noexcept { return spotlight_dim_slider_; }
    QSpinBox* spotlightDimSpin() const noexcept { return spotlight_dim_spin_; }
    QSlider* markerFillOpacitySlider() const noexcept { return marker_fill_opacity_slider_; }
    QSpinBox* markerFillOpacitySpin() const noexcept { return marker_fill_opacity_spin_; }
    QPushButton* overviewBoxColorButton() const noexcept { return overview_box_color_btn_; }
    QPushButton* focusAccentColorButton() const noexcept { return focus_accent_color_btn_; }
    QPushButton* selectionBgColorButton() const noexcept { return selection_bg_color_btn_; }

signals:
    void metronomeVolumeChanged(int pct);
    void countInBarsChanged(int bars);
    void hybridSynthsAutoDumpChanged(bool enabled);
    void hybridSynthsAutoRestoreChanged(bool enabled);

private:
    void buildUi();
    void updateColorButtons();
    void pickColorForButton(const QString& title,
                            const QColor& current,
                            const std::function<void(const QColor&)>& apply_fn);
    void resetFontsAndZoom();

    TrackTimelineWidget* timeline_ = nullptr;
    BlockStudioWidget* block_studio_ = nullptr;

    // General & Tooltips
    QDoubleSpinBox* tooltip_delay_spin_ = nullptr;
    QLineEdit* fx_preset_dir_edit_ = nullptr;
    QPushButton* fx_preset_browse_btn_ = nullptr;
    QPushButton* fx_preset_reset_btn_ = nullptr;
    QCheckBox* pr_remember_len_check_ = nullptr;
    QSlider* metronome_vol_slider_ = nullptr;
    QSpinBox* metronome_vol_spin_ = nullptr;
    QComboBox* count_in_combo_ = nullptr;
    QCheckBox* hs_auto_dump_check_ = nullptr;
    QCheckBox* hs_auto_restore_check_ = nullptr;

    // Fonts & Zoom (Tracks)
    QSpinBox* tracks_table_font_spin_ = nullptr;
    QComboBox* timeline_zoom_combo_ = nullptr;
    QSpinBox* clip_lib_font_spin_ = nullptr;
    QComboBox* tracks_pr_zoom_combo_ = nullptr;
    QSpinBox* tracks_tracker_font_spin_ = nullptr;
    QSpinBox* marker_font_spin_ = nullptr;

    // Fonts & Zoom (Blocks)
    QSpinBox* block_pool_font_spin_ = nullptr;
    QSpinBox* fx_rack_font_spin_ = nullptr;
    QSpinBox* fx_help_font_spin_ = nullptr;
    QComboBox* blocks_pr_zoom_combo_ = nullptr;
    QSpinBox* blocks_tracker_font_spin_ = nullptr;

    // Fonts & Zoom (Shared)
    QSpinBox* event_list_font_spin_ = nullptr;

    // Appearance & Colors
    QPushButton* overview_box_color_btn_ = nullptr;
    QSpinBox* overview_box_width_spin_ = nullptr;
    QCheckBox* overview_show_clips_check_ = nullptr;
    QSlider* spotlight_dim_slider_ = nullptr;
    QSpinBox* spotlight_dim_spin_ = nullptr;
    QSlider* marker_fill_opacity_slider_ = nullptr;
    QSpinBox* marker_fill_opacity_spin_ = nullptr;
    QPushButton* focus_accent_color_btn_ = nullptr;
    QPushButton* selection_bg_color_btn_ = nullptr;
};

}  // namespace midiseq::gui
