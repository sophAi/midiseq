#include "UiThemeManager.hpp"

#include <QSettings>

#include <algorithm>
#include <cmath>

namespace midiseq::gui {

namespace {

constexpr const char* kOverviewBoxColorKey = "ui/theme_overview_box_color";
constexpr const char* kOverviewBoxWidthKey = "ui/theme_overview_box_width";
constexpr const char* kOverviewShowClipsKey = "ui/theme_overview_show_clips";
constexpr const char* kSpotlightDimPctKey = "ui/theme_spotlight_dim_pct";
constexpr const char* kMarkerFillOpacityPctKey = "ui/theme_marker_fill_opacity_pct";
constexpr const char* kFocusAccentColorKey = "ui/theme_focus_accent_color";
constexpr const char* kSelectionBgColorKey = "ui/theme_selection_bg_color";

QColor loadColor(QSettings& settings, const char* key, const QColor& fallback) {
    const QString raw = settings.value(QString::fromLatin1(key)).toString();
    if (raw.isEmpty()) {
        return fallback;
    }
    const QColor parsed(raw);
    return parsed.isValid() ? parsed : fallback;
}

}  // namespace

UiThemeManager::UiThemeManager(QObject* parent) : QObject(parent) {}

UiThemeManager& UiThemeManager::instance() {
    static UiThemeManager mgr;
    return mgr;
}

QColor UiThemeManager::overviewBoxFillColor() const noexcept {
    QColor c = overview_box_color_;
    c.setAlpha(48);
    return c;
}

QColor UiThemeManager::overviewBoxGripColor() const noexcept {
    QColor c = overview_box_color_.lighter(130);
    c.setAlpha(245);
    return c;
}

int UiThemeManager::spotlightDimAlpha() const noexcept {
    return std::clamp(static_cast<int>(std::llround(spotlight_dim_pct_ * 255.0 / 100.0)), 0, 255);
}

int UiThemeManager::markerFillAlpha() const noexcept {
    return std::clamp(static_cast<int>(std::llround(marker_fill_opacity_pct_ * 255.0 / 100.0)), 0, 255);
}

QString UiThemeManager::scrollBarStyleSheet() const {
    auto blend = [](const QColor& a, const QColor& b, double t) {
        return QColor(
            std::clamp(static_cast<int>(std::llround(a.red() * (1.0 - t) + b.red() * t)), 0, 255),
            std::clamp(static_cast<int>(std::llround(a.green() * (1.0 - t) + b.green() * t)), 0, 255),
            std::clamp(static_cast<int>(std::llround(a.blue() * (1.0 - t) + b.blue() * t)), 0, 255));
    };
    const QColor handle_normal = blend(selection_bg_color_, focus_accent_color_, 0.48);
    const QColor handle_hover = blend(selection_bg_color_, focus_accent_color_, 0.78);
    const QColor handle_pressed = focus_accent_color_;

    return QStringLiteral(
               "QScrollBar:vertical { background: #1e242d; width: 12px; margin: 0px; "
               "border: 1px solid #2d3644; border-radius: 4px; }"
               "QScrollBar::handle:vertical { background: %1; min-height: 28px; "
               "margin: 1px; border-radius: 4px; }"
               "QScrollBar::handle:vertical:hover { background: %2; }"
               "QScrollBar::handle:vertical:pressed { background: %3; }"
               "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { "
               "height: 0px; width: 0px; border: none; background: none; }"
               "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
               "QScrollBar:horizontal { background: #1e242d; height: 12px; margin: 0px; "
               "border: 1px solid #2d3644; border-radius: 4px; }"
               "QScrollBar::handle:horizontal { background: %1; min-width: 28px; "
               "margin: 1px; border-radius: 4px; }"
               "QScrollBar::handle:horizontal:hover { background: %2; }"
               "QScrollBar::handle:horizontal:pressed { background: %3; }"
               "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { "
               "width: 0px; height: 0px; border: none; background: none; }"
               "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
               "QAbstractScrollArea::corner { background: #1e242d; border: none; }")
        .arg(handle_normal.name(QColor::HexRgb),
             handle_hover.name(QColor::HexRgb),
             handle_pressed.name(QColor::HexRgb));
}

void UiThemeManager::persistIfRequested(bool persist) const {
    if (!persist) {
        return;
    }
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    saveToSettings(settings);
}

void UiThemeManager::setOverviewBoxColor(const QColor& color, bool persist) {
    if (!color.isValid()) {
        return;
    }
    const QColor clean = color.toRgb();
    QColor opaque(clean.red(), clean.green(), clean.blue(), 255);
    const bool changed = (opaque != overview_box_color_);
    overview_box_color_ = opaque;
    persistIfRequested(persist);
    if (changed) {
        emit themeChanged();
    }
}

void UiThemeManager::setOverviewBoxLineWidth(int width_px, bool persist) {
    const int clamped = std::clamp(width_px, kMinOverviewBoxWidth, kMaxOverviewBoxWidth);
    const bool changed = (clamped != overview_box_line_width_);
    overview_box_line_width_ = clamped;
    persistIfRequested(persist);
    if (changed) {
        emit themeChanged();
    }
}

void UiThemeManager::setShowOverviewClips(bool show, bool persist) {
    const bool changed = (show != show_overview_clips_);
    show_overview_clips_ = show;
    persistIfRequested(persist);
    if (changed) {
        emit themeChanged();
    }
}

void UiThemeManager::setSpotlightDimPercent(int pct, bool persist) {
    const int clamped = std::clamp(pct, kMinSpotlightDimPct, kMaxSpotlightDimPct);
    const bool changed = (clamped != spotlight_dim_pct_);
    spotlight_dim_pct_ = clamped;
    persistIfRequested(persist);
    if (changed) {
        emit themeChanged();
    }
}

void UiThemeManager::setMarkerFillOpacityPercent(int pct, bool persist) {
    const int clamped = std::clamp(pct, kMinMarkerFillOpacityPct, kMaxMarkerFillOpacityPct);
    const bool changed = (clamped != marker_fill_opacity_pct_);
    marker_fill_opacity_pct_ = clamped;
    persistIfRequested(persist);
    if (changed) {
        emit themeChanged();
    }
}

void UiThemeManager::setFocusAccentColor(const QColor& color, bool persist) {
    if (!color.isValid()) {
        return;
    }
    const QColor clean = color.toRgb();
    QColor opaque(clean.red(), clean.green(), clean.blue(), 255);
    const bool changed = (opaque != focus_accent_color_);
    focus_accent_color_ = opaque;
    persistIfRequested(persist);
    if (changed) {
        emit themeChanged();
    }
}

void UiThemeManager::setSelectionBgColor(const QColor& color, bool persist) {
    if (!color.isValid()) {
        return;
    }
    const QColor clean = color.toRgb();
    QColor opaque(clean.red(), clean.green(), clean.blue(), 255);
    const bool changed = (opaque != selection_bg_color_);
    selection_bg_color_ = opaque;
    persistIfRequested(persist);
    if (changed) {
        emit themeChanged();
    }
}

void UiThemeManager::applyPreset(const QColor& overview_box,
                                 int box_width,
                                 const QColor& focus_accent,
                                 const QColor& selection_bg,
                                 bool persist) {
    bool changed = false;
    if (overview_box.isValid()) {
        const QColor c(overview_box.red(), overview_box.green(), overview_box.blue(), 255);
        changed = changed || (c != overview_box_color_);
        overview_box_color_ = c;
    }
    const int clamped_w = std::clamp(box_width, kMinOverviewBoxWidth, kMaxOverviewBoxWidth);
    changed = changed || (clamped_w != overview_box_line_width_);
    overview_box_line_width_ = clamped_w;
    if (focus_accent.isValid()) {
        const QColor c(focus_accent.red(), focus_accent.green(), focus_accent.blue(), 255);
        changed = changed || (c != focus_accent_color_);
        focus_accent_color_ = c;
    }
    if (selection_bg.isValid()) {
        const QColor c(selection_bg.red(), selection_bg.green(), selection_bg.blue(), 255);
        changed = changed || (c != selection_bg_color_);
        selection_bg_color_ = c;
    }
    persistIfRequested(persist);
    if (changed) {
        emit themeChanged();
    }
}

void UiThemeManager::resetToDefaults(bool persist) {
    const bool extra_changed = (show_overview_clips_ != kDefaultShowOverviewClips) ||
                               (spotlight_dim_pct_ != kDefaultSpotlightDimPct) ||
                               (marker_fill_opacity_pct_ != kDefaultMarkerFillOpacityPct);
    show_overview_clips_ = kDefaultShowOverviewClips;
    spotlight_dim_pct_ = kDefaultSpotlightDimPct;
    marker_fill_opacity_pct_ = kDefaultMarkerFillOpacityPct;
    applyPreset(kDefaultOverviewBoxColor,
                kDefaultOverviewBoxWidth,
                kDefaultFocusAccentColor,
                kDefaultSelectionBgColor,
                false);
    persistIfRequested(persist);
    if (extra_changed) {
        emit themeChanged();
    }
}

void UiThemeManager::saveToSettings(QSettings& settings) const {
    settings.setValue(QString::fromLatin1(kOverviewBoxColorKey),
                      overview_box_color_.name(QColor::HexRgb));
    settings.setValue(QString::fromLatin1(kOverviewBoxWidthKey), overview_box_line_width_);
    settings.setValue(QString::fromLatin1(kOverviewShowClipsKey), show_overview_clips_);
    settings.setValue(QString::fromLatin1(kSpotlightDimPctKey), spotlight_dim_pct_);
    settings.setValue(QString::fromLatin1(kMarkerFillOpacityPctKey), marker_fill_opacity_pct_);
    settings.setValue(QString::fromLatin1(kFocusAccentColorKey),
                      focus_accent_color_.name(QColor::HexRgb));
    settings.setValue(QString::fromLatin1(kSelectionBgColorKey),
                      selection_bg_color_.name(QColor::HexRgb));
}

void UiThemeManager::loadFromSettings(QSettings& settings) {
    const QColor next_box = loadColor(settings, kOverviewBoxColorKey, kDefaultOverviewBoxColor);
    const int next_w = std::clamp(
        settings.value(QString::fromLatin1(kOverviewBoxWidthKey), kDefaultOverviewBoxWidth).toInt(),
        kMinOverviewBoxWidth, kMaxOverviewBoxWidth);
    const bool next_show_clips = settings.value(QString::fromLatin1(kOverviewShowClipsKey),
                                                kDefaultShowOverviewClips).toBool();
    const int next_dim_pct = std::clamp(
        settings.value(QString::fromLatin1(kSpotlightDimPctKey), kDefaultSpotlightDimPct).toInt(),
        kMinSpotlightDimPct, kMaxSpotlightDimPct);
    const int next_marker_op = std::clamp(
        settings.value(QString::fromLatin1(kMarkerFillOpacityPctKey), kDefaultMarkerFillOpacityPct).toInt(),
        kMinMarkerFillOpacityPct, kMaxMarkerFillOpacityPct);
    const QColor next_accent = loadColor(settings, kFocusAccentColorKey, kDefaultFocusAccentColor);
    const QColor next_sel_bg = loadColor(settings, kSelectionBgColorKey, kDefaultSelectionBgColor);
    const bool extra_changed = (next_show_clips != show_overview_clips_) ||
                               (next_dim_pct != spotlight_dim_pct_) ||
                               (next_marker_op != marker_fill_opacity_pct_);
    show_overview_clips_ = next_show_clips;
    spotlight_dim_pct_ = next_dim_pct;
    marker_fill_opacity_pct_ = next_marker_op;
    applyPreset(next_box, next_w, next_accent, next_sel_bg, false);
    if (extra_changed) {
        emit themeChanged();
    }
}

}  // namespace midiseq::gui
