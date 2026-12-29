#include "TooltipManager.hpp"

#include <QApplication>
#include <QEvent>
#include <QProxyStyle>
#include <QSettings>
#include <QStyle>
#include <QStyleFactory>
#include <QToolTip>

#include <algorithm>
#include <cmath>

namespace midiseq::gui {

namespace {

constexpr const char* kSettingsKey = "ui/tooltip_delay_sec";

class TooltipDelayProxyStyle final : public QProxyStyle {
public:
    explicit TooltipDelayProxyStyle(QStyle* base_style) : QProxyStyle(base_style) {}

    int styleHint(StyleHint hint,
                  const QStyleOption* option = nullptr,
                  const QWidget* widget = nullptr,
                  QStyleHintReturn* returnData = nullptr) const override {
        if (hint == QStyle::SH_ToolTip_WakeUpDelay) {
            return TooltipManager::instance().wakeUpDelayMs();
        }
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
};

}  // namespace

TooltipManager::TooltipManager(QObject* parent) : QObject(parent) {}

TooltipManager& TooltipManager::instance() {
    static TooltipManager mgr;
    return mgr;
}

void TooltipManager::installOnApplication(QApplication* app) {
    if (!app) {
        return;
    }
    if (installed_app_ != app) {
        if (installed_app_ && filter_installed_) {
            installed_app_->removeEventFilter(this);
        }
        installed_app_ = app;
        style_installed_ = false;
        filter_installed_ = false;
        connect(app, &QObject::destroyed, this, [this] {
            installed_app_ = nullptr;
            style_installed_ = false;
            filter_installed_ = false;
        });
        connect(app, &QCoreApplication::aboutToQuit, this, [this] {
            if (installed_app_ && filter_installed_) {
                installed_app_->removeEventFilter(this);
                filter_installed_ = false;
            }
        });
    }
    if (!style_installed_) {
        QStyle* base = nullptr;
        if (app->style()) {
            const QString sname = app->style()->objectName();
            if (!sname.isEmpty()) {
                base = QStyleFactory::create(sname);
            }
        }
        app->setStyle(new TooltipDelayProxyStyle(base));
        style_installed_ = true;
    }
    if (!filter_installed_) {
        app->installEventFilter(this);
        filter_installed_ = true;
    }
}

int TooltipManager::wakeUpDelayMs() const noexcept {
    if (delay_sec_ <= 0.0) {
        return 1000000;
    }
    return std::max(50, static_cast<int>(std::llround(delay_sec_ * 1000.0)));
}

void TooltipManager::setDelaySeconds(double sec, bool persist) {
    const double clamped = std::clamp(sec, kMinDelaySec, kMaxDelaySec);
    const double rounded = std::round(clamped * 10.0) / 10.0;
    const bool changed = (std::fabs(rounded - delay_sec_) > 1e-6);
    delay_sec_ = rounded;
    if (delay_sec_ <= 0.0) {
        QToolTip::hideText();
    }
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveToSettings(settings);
    }
    if (changed) {
        emit delaySecondsChanged(delay_sec_);
    }
}

void TooltipManager::saveToSettings(QSettings& settings) const {
    settings.setValue(QString::fromLatin1(kSettingsKey), delay_sec_);
}

void TooltipManager::loadFromSettings(QSettings& settings) {
    const double saved = settings.value(QString::fromLatin1(kSettingsKey), kDefaultDelaySec).toDouble();
    const double clamped = std::clamp(saved, kMinDelaySec, kMaxDelaySec);
    delay_sec_ = std::round(clamped * 10.0) / 10.0;
}

bool TooltipManager::eventFilter(QObject* watched, QEvent* event) {
    if (event && event->type() == QEvent::ToolTip && isDisabled()) {
        QToolTip::hideText();
        event->accept();
        return true;
    }
    return QObject::eventFilter(watched, event);
}

}  // namespace midiseq::gui
