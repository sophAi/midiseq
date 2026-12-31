#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class QLocalSocket;
class QTimer;

namespace midiseq::gui {

// Non-blocking Qt6 QLocalSocket client for HybridSynths control.sock (NDJSON IPC v1.1).
// All RPCs are strictly signal-driven with per-request timeouts and cancellation guards;
// the GUI thread never calls waitForReadyRead().
class HybridSynthsClient : public QObject {
    Q_OBJECT

public:
    static constexpr qint64 kMaxMessageBytes = 64LL * 1024LL * 1024LL;  // 64 MiB

    struct PingResult {
        bool ok = false;
        bool running = false;
        bool starting = false;
        bool restarting = false;
        QString client_name;
        QString alsa_port;
        int instances = 0;
        QStringList engines;
        QString code;
        QString error;
    };

    struct EnsureRunningResult {
        bool ok = false;
        bool running = false;
        QString client_name;
        QString alsa_port;
        QString code;
        QString error;
    };

    struct DumpStateResult {
        bool ok = false;
        bool running = false;
        std::string state_json;
        QString code;
        QString error;
    };

    struct ApplyStateResult {
        bool ok = false;
        bool restarted = false;
        QString client_name;
        QString alsa_port;
        bool has_vst_async_load = false;
        bool vst_ready = false;
        QStringList vst_errors;
        QString code;
        QString error;
    };

    explicit HybridSynthsClient(QObject* parent = nullptr);
    ~HybridSynthsClient() override;

    static QString socketPath();
    static QString findExecutable();

    bool isLaunching() const noexcept { return launching_; }
    bool hasActiveRequests() const noexcept { return !active_requests_.empty() || launching_; }

    void ping(std::function<void(const PingResult&)> cb, int timeout_ms = 1500);
    void ensureRunning(bool raise_window,
                       std::function<void(const EnsureRunningResult&)> cb,
                       int timeout_ms = 20000);
    void dumpState(bool capture_live_vst,
                   std::function<void(const DumpStateResult&)> cb,
                   int timeout_ms = 10000);
    void applyState(const std::string& state_json,
                    const QString& source_label,
                    bool wait_vst_ready,
                    std::function<void(const ApplyStateResult&)> cb,
                    int timeout_ms = 25000);

    // Launches HybridSynths detached (with --no-autostart for cold Format-F1 project restore)
    // and polls control.sock every 250 ms until ping succeeds or timeout expires.
    void launchAndWaitForSocket(bool no_autostart,
                                std::function<void(bool ok, const QString& error)> cb,
                                int timeout_ms = 20000);

    void cancelAll();

private:
    struct PendingRequest {
        uint64_t id = 0;
        uint64_t cancel_gen = 0;
        QLocalSocket* socket = nullptr;
        QTimer* timer = nullptr;
        QByteArray out_bytes;
        QByteArray in_buf;
        bool finished = false;
        std::function<void(bool transport_ok, const QByteArray& line, const QString& err_code, const QString& err_msg)> on_raw;
    };

    void sendRawJson(const QByteArray& payload_with_newline,
                     int timeout_ms,
                     std::function<void(bool transport_ok, const QByteArray& line, const QString& err_code, const QString& err_msg)> on_raw);
    void finishRequest(const std::shared_ptr<PendingRequest>& req,
                       bool transport_ok,
                       const QByteArray& line,
                       const QString& err_code,
                       const QString& err_msg);
    void removeRequest(uint64_t id);
    void scheduleLaunchPollTick();

    uint64_t next_req_id_ = 1;
    uint64_t cancel_gen_ = 1;
    std::vector<std::shared_ptr<PendingRequest>> active_requests_;

    bool launching_ = false;
    bool launch_poll_in_flight_ = false;
    uint64_t launch_gen_ = 0;
    qint64 launch_deadline_ms_ = 0;
    QTimer* launch_poll_timer_ = nullptr;
    std::function<void(bool ok, const QString& error)> launch_cb_;
};

}  // namespace midiseq::gui
