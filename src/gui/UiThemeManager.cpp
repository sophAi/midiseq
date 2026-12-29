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
                               (spotlight_dim_pct_ != kDefaultSpotlightDimPct);
    show_overview_clips_ = kDefaultShowOverviewClips;
    spotlight_dim_pct_ = kDefaultSpotlightDimPct;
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
    const QColor next_accent = loadColor(settings, kFocusAccentColorKey, kDefaultFocusAccentColor);
    const QColor next_sel_bg = loadColor(settings, kSelectionBgColorKey, kDefaultSelectionBgColor);
    const bool extra_changed = (next_show_clips != show_overview_clips_) ||
                               (next_dim_pct != spotlight_dim_pct_);
    show_overview_clips_ = next_show_clips;
    spotlight_dim_pct_ = next_dim_pct;
    applyPreset(next_box, next_w, next_accent, next_sel_bg, false);
    if (extra_changed) {
        emit themeChanged();
    }
}

}  // namespace midiseq::gui
