#pragma once

#include <QColor>
#include <QObject>

class QSettings;

namespace midiseq::gui {

// Centralized UI appearance/theme manager persisted via QSettings.
// Controls overview viewport box color/thickness and active window focus/selection colors.
class UiThemeManager final : public QObject {
    Q_OBJECT

public:
    static UiThemeManager& instance();

    static constexpr int kMinOverviewBoxWidth = 1;
    static constexpr int kMaxOverviewBoxWidth = 5;
    static constexpr int kDefaultOverviewBoxWidth = 2;
    static constexpr bool kDefaultShowOverviewClips = true;
    static constexpr int kMinSpotlightDimPct = 20;
    static constexpr int kMaxSpotlightDimPct = 95;
    static constexpr int kDefaultSpotlightDimPct = 82;
    static constexpr int kMinMarkerFillOpacityPct = 10;
    static constexpr int kMaxMarkerFillOpacityPct = 100;
    static constexpr int kDefaultMarkerFillOpacityPct = 35;

    static inline const QColor kDefaultOverviewBoxColor{255, 87, 34};   // #ff5722
    static inline const QColor kDefaultFocusAccentColor{79, 195, 247};   // #4fc3f7 (Aqua Blue)
    static inline const QColor kDefaultSelectionBgColor{47, 79, 111};    // #2f4f6f
    static inline const QColor kInactiveFrameColor{58, 65, 77};          // #3a414d

    QColor overviewBoxColor() const noexcept { return overview_box_color_; }
    QColor overviewBoxFillColor() const noexcept;
    QColor overviewBoxGripColor() const noexcept;
    int overviewBoxLineWidth() const noexcept { return overview_box_line_width_; }
    bool showOverviewClips() const noexcept { return show_overview_clips_; }
    int spotlightDimPercent() const noexcept { return spotlight_dim_pct_; }
    int spotlightDimAlpha() const noexcept;
    int markerFillOpacityPercent() const noexcept { return marker_fill_opacity_pct_; }
    int markerFillAlpha() const noexcept;

    QColor focusAccentColor() const noexcept { return focus_accent_color_; }
    QColor selectionBgColor() const noexcept { return selection_bg_color_; }
    QColor inactiveFrameColor() const noexcept { return kInactiveFrameColor; }
    QString scrollBarStyleSheet() const;

    void setOverviewBoxColor(const QColor& color, bool persist = true);
    void setOverviewBoxLineWidth(int width_px, bool persist = true);
    void setShowOverviewClips(bool show, bool persist = true);
    void setSpotlightDimPercent(int pct, bool persist = true);
    void setMarkerFillOpacityPercent(int pct, bool persist = true);
    void setFocusAccentColor(const QColor& color, bool persist = true);
    void setSelectionBgColor(const QColor& color, bool persist = true);
    void applyPreset(const QColor& overview_box,
                     int box_width,
                     const QColor& focus_accent,
                     const QColor& selection_bg,
                     bool persist = true);
    void resetToDefaults(bool persist = true);

    void saveToSettings(QSettings& settings) const;
    void loadFromSettings(QSettings& settings);

signals:
    void themeChanged();

private:
    explicit UiThemeManager(QObject* parent = nullptr);

    void persistIfRequested(bool persist) const;

    QColor overview_box_color_ = kDefaultOverviewBoxColor;
    int overview_box_line_width_ = kDefaultOverviewBoxWidth;
    bool show_overview_clips_ = kDefaultShowOverviewClips;
    int spotlight_dim_pct_ = kDefaultSpotlightDimPct;
    int marker_fill_opacity_pct_ = kDefaultMarkerFillOpacityPct;
    QColor focus_accent_color_ = kDefaultFocusAccentColor;
    QColor selection_bg_color_ = kDefaultSelectionBgColor;
};

}  // namespace midiseq::gui
