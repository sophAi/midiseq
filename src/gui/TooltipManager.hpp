#pragma once

#include <QObject>
#include <QPointer>

class QApplication;
class QEvent;
class QSettings;

namespace midiseq::gui {

// Application-wide tooltip controller (Scheme A):
// - Uses a QProxyStyle overriding QStyle::SH_ToolTip_WakeUpDelay for delay seconds.
// - Installs a global QEvent::ToolTip event filter to suppress ALL tooltips when delay == 0.
// - Persists user preference under QSettings key "ui/tooltip_delay_sec" only on explicit change.
class TooltipManager : public QObject {
    Q_OBJECT

public:
    static constexpr double kMinDelaySec = 0.0;
    static constexpr double kMaxDelaySec = 5.0;
    static constexpr double kDefaultDelaySec = 0.5;

    static TooltipManager& instance();

    void installOnApplication(QApplication* app);
    double delaySeconds() const noexcept { return delay_sec_; }
    int wakeUpDelayMs() const noexcept;
    bool isDisabled() const noexcept { return delay_sec_ <= 0.0; }

    void setDelaySeconds(double sec, bool persist = false);
    void saveToSettings(QSettings& settings) const;
    void loadFromSettings(QSettings& settings);

signals:
    void delaySecondsChanged(double sec);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    explicit TooltipManager(QObject* parent = nullptr);

    double delay_sec_ = kDefaultDelaySec;
    QPointer<QApplication> installed_app_;
    bool filter_installed_ = false;
    bool style_installed_ = false;
};

}  // namespace midiseq::gui
