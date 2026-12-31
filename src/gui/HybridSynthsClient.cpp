#include "HybridSynthsClient.hpp"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <cstdlib>

#if defined(__unix__) || defined(__linux__)
#include <unistd.h>
#endif

namespace midiseq::gui {

namespace {

bool isExecutableFile(const QString& path) {
    if (path.isEmpty()) {
        return false;
    }
    const QFileInfo fi(path);
    return fi.exists() && fi.isFile() && fi.isExecutable();
}

QByteArray makeCompactJsonLine(const QJsonObject& obj) {
    QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    line.append('\n');
    return line;
}

bool parseJsonObjectLine(const QByteArray& line, QJsonObject& out_obj, QString& err_out) {
    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(line.trimmed(), &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        err_out = QStringLiteral("Invalid JSON response from HybridSynths: %1").arg(perr.errorString());
        return false;
    }
    out_obj = doc.object();
    return true;
}

}  // namespace

HybridSynthsClient::HybridSynthsClient(QObject* parent)
    : QObject(parent) {
    launch_poll_timer_ = new QTimer(this);
    launch_poll_timer_->setSingleShot(true);
    connect(launch_poll_timer_, &QTimer::timeout, this, &HybridSynthsClient::scheduleLaunchPollTick);
}

HybridSynthsClient::~HybridSynthsClient() {
    cancelAll();
}

QString HybridSynthsClient::socketPath() {
    if (const char* override_sock = std::getenv("HYBRIDSYNTHS_CONTROL_SOCK");
        override_sock && *override_sock != '\0') {
        return QString::fromLocal8Bit(override_sock);
    }
    if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && *xdg != '\0') {
        return QString::fromLocal8Bit(xdg) + QStringLiteral("/hybridsynths/control.sock");
    }
#if defined(__unix__) || defined(__linux__)
    return QStringLiteral("/tmp/hybridsynths-%1/control.sock").arg(static_cast<unsigned long>(::getuid()));
#else
    return QStringLiteral("/tmp/hybridsynths/control.sock");
#endif
}

QString HybridSynthsClient::findExecutable() {
    if (const char* env_bin = std::getenv("HYBRIDSYNTHS_BIN"); env_bin && *env_bin != '\0') {
        const QString p = QString::fromLocal8Bit(env_bin);
        if (isExecutableFile(p)) {
            return p;
        }
    }
    const QString from_path = QStandardPaths::findExecutable(QStringLiteral("hybridsynths"));
    if (!from_path.isEmpty() && isExecutableFile(from_path)) {
        return from_path;
    }
    const QString usr_bin = QStringLiteral("/usr/bin/hybridsynths");
    if (isExecutableFile(usr_bin)) {
        return usr_bin;
    }
    const QString usr_local = QStringLiteral("/usr/local/bin/hybridsynths");
    if (isExecutableFile(usr_local)) {
        return usr_local;
    }
    return QString();
}

void HybridSynthsClient::cancelAll() {
    ++cancel_gen_;
    if (launch_poll_timer_) {
        launch_poll_timer_->stop();
    }
    launching_ = false;
    launch_poll_in_flight_ = false;
    launch_cb_ = nullptr;

    auto copy = std::move(active_requests_);
    active_requests_.clear();
    for (auto& req : copy) {
        req->finished = true;
        if (req->timer) {
            req->timer->stop();
            req->timer->deleteLater();
            req->timer = nullptr;
        }
        if (req->socket) {
            req->socket->disconnect(this);
            req->socket->abort();
            req->socket->deleteLater();
            req->socket = nullptr;
        }
    }
}

void HybridSynthsClient::removeRequest(uint64_t id) {
    active_requests_.erase(
        std::remove_if(active_requests_.begin(), active_requests_.end(),
                       [id](const std::shared_ptr<PendingRequest>& r) { return r->id == id; }),
        active_requests_.end());
}

void HybridSynthsClient::finishRequest(const std::shared_ptr<PendingRequest>& req,
                                       bool transport_ok,
                                       const QByteArray& line,
                                       const QString& err_code,
                                       const QString& err_msg) {
    if (!req || req->finished) {
        return;
    }
    req->finished = true;
    const bool stale = (req->cancel_gen != cancel_gen_);
    auto cb = std::move(req->on_raw);
    if (req->timer) {
        req->timer->stop();
        req->timer->deleteLater();
        req->timer = nullptr;
    }
    if (req->socket) {
        req->socket->disconnect(this);
        req->socket->abort();
        req->socket->deleteLater();
        req->socket = nullptr;
    }
    removeRequest(req->id);
    if (!stale && cb) {
        cb(transport_ok, line, err_code, err_msg);
    }
}

void HybridSynthsClient::sendRawJson(
    const QByteArray& payload_with_newline,
    int timeout_ms,
    std::function<void(bool, const QByteArray&, const QString&, const QString&)> on_raw) {
    if (payload_with_newline.size() > kMaxMessageBytes) {
        if (on_raw) {
            on_raw(false, QByteArray(), QStringLiteral("INVALID_STATE"),
                   QStringLiteral("IPC payload exceeds 64 MiB limit."));
        }
        return;
    }

    auto req = std::make_shared<PendingRequest>();
    req->id = next_req_id_++;
    req->cancel_gen = cancel_gen_;
    req->out_bytes = payload_with_newline;
    req->on_raw = std::move(on_raw);
    req->socket = new QLocalSocket(this);
    req->timer = new QTimer(this);
    req->timer->setSingleShot(true);
    active_requests_.push_back(req);

    connect(req->timer, &QTimer::timeout, this, [this, req] {
        finishRequest(req, false, QByteArray(), QStringLiteral("TIMEOUT"),
                      QStringLiteral("HybridSynths IPC request timed out."));
    });

    connect(req->socket, &QLocalSocket::connected, this, [this, req] {
        if (req->finished || !req->socket) {
            return;
        }
        req->socket->write(req->out_bytes);
        req->socket->flush();
    });

    connect(req->socket, &QLocalSocket::readyRead, this, [this, req] {
        if (req->finished || !req->socket) {
            return;
        }
        req->in_buf.append(req->socket->readAll());
        if (req->in_buf.size() > kMaxMessageBytes) {
            finishRequest(req, false, QByteArray(), QStringLiteral("INTERNAL"),
                          QStringLiteral("HybridSynths IPC response exceeded 64 MiB limit."));
            return;
        }
        const int nl = req->in_buf.indexOf('\n');
        if (nl >= 0) {
            const QByteArray line = req->in_buf.left(nl);
            finishRequest(req, true, line, QString(), QString());
        }
    });

    connect(req->socket, &QLocalSocket::disconnected, this, [this, req] {
        if (req->finished) {
            return;
        }
        if (req->socket) {
            req->in_buf.append(req->socket->readAll());
        }
        const QByteArray trimmed = req->in_buf.trimmed();
        if (!trimmed.isEmpty()) {
            finishRequest(req, true, trimmed, QString(), QString());
        } else {
            finishRequest(req, false, QByteArray(), QStringLiteral("CONNECT_FAILED"),
                          QStringLiteral("HybridSynths closed the IPC socket without replying."));
        }
    });

    connect(req->socket, &QLocalSocket::errorOccurred, this, [this, req](QLocalSocket::LocalSocketError) {
        if (req->finished || !req->socket) {
            return;
        }
        if (req->socket->bytesAvailable() > 0 || !req->in_buf.trimmed().isEmpty()) {
            return;
        }
        finishRequest(req, false, QByteArray(), QStringLiteral("CONNECT_FAILED"),
                      req->socket->errorString());
    });

    req->timer->start(std::max(100, timeout_ms));
    req->socket->connectToServer(socketPath(), QIODevice::ReadWrite);
}

void HybridSynthsClient::ping(std::function<void(const PingResult&)> cb, int timeout_ms) {
    QJsonObject req;
    req[QStringLiteral("cmd")] = QStringLiteral("ping");
    req[QStringLiteral("version")] = 1;
    sendRawJson(makeCompactJsonLine(req), timeout_ms,
                [cb = std::move(cb)](bool ok, const QByteArray& line,
                                     const QString& code, const QString& err) {
                    PingResult res;
                    if (!ok) {
                        res.code = code;
                        res.error = err;
                        if (cb) cb(res);
                        return;
                    }
                    QJsonObject obj;
                    QString perr;
                    if (!parseJsonObjectLine(line, obj, perr)) {
                        res.code = QStringLiteral("INTERNAL");
                        res.error = perr;
                        if (cb) cb(res);
                        return;
                    }
                    res.ok = obj.value(QStringLiteral("ok")).toBool(false);
                    res.running = obj.value(QStringLiteral("running")).toBool(false);
                    res.starting = obj.value(QStringLiteral("starting")).toBool(false);
                    res.restarting = obj.value(QStringLiteral("restarting")).toBool(false);
                    res.client_name = obj.value(QStringLiteral("clientName")).toString();
                    res.alsa_port = obj.value(QStringLiteral("alsaPort")).toString();
                    res.instances = obj.value(QStringLiteral("instances")).toInt(0);
                    const QJsonArray engs = obj.value(QStringLiteral("engines")).toArray();
                    for (const auto& e : engs) {
                        res.engines.append(e.toString());
                    }
                    res.code = obj.value(QStringLiteral("code")).toString();
                    res.error = obj.value(QStringLiteral("error")).toString();
                    if (cb) cb(res);
                });
}

void HybridSynthsClient::ensureRunning(bool raise_window,
                                       std::function<void(const EnsureRunningResult&)> cb,
                                       int timeout_ms) {
    QJsonObject req;
    req[QStringLiteral("cmd")] = QStringLiteral("ensure_running");
    req[QStringLiteral("raiseWindow")] = raise_window;
    sendRawJson(makeCompactJsonLine(req), timeout_ms,
                [cb = std::move(cb)](bool ok, const QByteArray& line,
                                     const QString& code, const QString& err) {
                    EnsureRunningResult res;
                    if (!ok) {
                        res.code = code;
                        res.error = err;
                        if (cb) cb(res);
                        return;
                    }
                    QJsonObject obj;
                    QString perr;
                    if (!parseJsonObjectLine(line, obj, perr)) {
                        res.code = QStringLiteral("INTERNAL");
                        res.error = perr;
                        if (cb) cb(res);
                        return;
                    }
                    res.ok = obj.value(QStringLiteral("ok")).toBool(false);
                    res.running = obj.value(QStringLiteral("running")).toBool(false);
                    res.client_name = obj.value(QStringLiteral("clientName")).toString();
                    res.alsa_port = obj.value(QStringLiteral("alsaPort")).toString();
                    res.code = obj.value(QStringLiteral("code")).toString();
                    res.error = obj.value(QStringLiteral("error")).toString();
                    if (cb) cb(res);
                });
}

void HybridSynthsClient::dumpState(bool capture_live_vst,
                                   std::function<void(const DumpStateResult&)> cb,
                                   int timeout_ms) {
    QJsonObject req;
    req[QStringLiteral("cmd")] = QStringLiteral("dump_state");
    req[QStringLiteral("captureLiveVst")] = capture_live_vst;
    sendRawJson(makeCompactJsonLine(req), timeout_ms,
                [cb = std::move(cb)](bool ok, const QByteArray& line,
                                     const QString& code, const QString& err) {
                    DumpStateResult res;
                    if (!ok) {
                        res.code = code;
                        res.error = err;
                        if (cb) cb(res);
                        return;
                    }
                    QJsonObject obj;
                    QString perr;
                    if (!parseJsonObjectLine(line, obj, perr)) {
                        res.code = QStringLiteral("INTERNAL");
                        res.error = perr;
                        if (cb) cb(res);
                        return;
                    }
                    res.ok = obj.value(QStringLiteral("ok")).toBool(false);
                    res.running = obj.value(QStringLiteral("running")).toBool(false);
                    res.code = obj.value(QStringLiteral("code")).toString();
                    res.error = obj.value(QStringLiteral("error")).toString();
                    if (res.ok) {
                        const QJsonValue state_val = obj.value(QStringLiteral("state"));
                        if (state_val.isObject()) {
                            res.state_json = QJsonDocument(state_val.toObject())
                                                 .toJson(QJsonDocument::Compact)
                                                 .toStdString();
                        } else {
                            res.ok = false;
                            res.code = QStringLiteral("INVALID_STATE");
                            res.error = QStringLiteral("HybridSynths dump_state returned non-object state.");
                        }
                    }
                    if (cb) cb(res);
                });
}

void HybridSynthsClient::applyState(const std::string& state_json,
                                    const QString& source_label,
                                    bool wait_vst_ready,
                                    std::function<void(const ApplyStateResult&)> cb,
                                    int timeout_ms) {
    QJsonObject header;
    header[QStringLiteral("cmd")] = QStringLiteral("apply_state");
    header[QStringLiteral("sourceLabel")] = source_label;
    header[QStringLiteral("waitVstReady")] = wait_vst_ready;
    QByteArray line = QJsonDocument(header).toJson(QJsonDocument::Compact);
    if (line.size() < 2 || !line.endsWith('}')) {
        ApplyStateResult res;
        res.code = QStringLiteral("INTERNAL");
        res.error = QStringLiteral("Failed to build apply_state JSON envelope.");
        if (cb) cb(res);
        return;
    }
    line.chop(1);
    line.append(",\"state\":");
    line.append(QByteArray::fromStdString(state_json));
    line.append("}\n");

    sendRawJson(line, timeout_ms,
                [cb = std::move(cb)](bool ok, const QByteArray& resp_line,
                                     const QString& code, const QString& err) {
                    ApplyStateResult res;
                    if (!ok) {
                        res.code = code;
                        res.error = err;
                        if (cb) cb(res);
                        return;
                    }
                    QJsonObject obj;
                    QString perr;
                    if (!parseJsonObjectLine(resp_line, obj, perr)) {
                        res.code = QStringLiteral("INTERNAL");
                        res.error = perr;
                        if (cb) cb(res);
                        return;
                    }
                    res.ok = obj.value(QStringLiteral("ok")).toBool(false);
                    res.restarted = obj.value(QStringLiteral("restarted")).toBool(false);
                    res.client_name = obj.value(QStringLiteral("clientName")).toString();
                    res.alsa_port = obj.value(QStringLiteral("alsaPort")).toString();
                    res.has_vst_async_load = obj.value(QStringLiteral("hasVstAsyncLoad")).toBool(false);
                    res.vst_ready = obj.value(QStringLiteral("vstReady")).toBool(res.ok && !res.has_vst_async_load);
                    const QJsonArray errs = obj.value(QStringLiteral("vstErrors")).toArray();
                    for (const auto& e : errs) {
                        res.vst_errors.append(e.toString());
                    }
                    res.code = obj.value(QStringLiteral("code")).toString();
                    res.error = obj.value(QStringLiteral("error")).toString();
                    if (cb) cb(res);
                });
}

void HybridSynthsClient::launchAndWaitForSocket(bool no_autostart,
                                                std::function<void(bool, const QString&)> cb,
                                                int timeout_ms) {
    if (launching_) {
        if (cb) {
            cb(false, QStringLiteral("HybridSynths is already starting."));
        }
        return;
    }
    const QString exe = findExecutable();
    if (exe.isEmpty()) {
        if (cb) {
            cb(false, QStringLiteral("HybridSynths is not installed (checked $HYBRIDSYNTHS_BIN, PATH, /usr/bin, /usr/local/bin)."));
        }
        return;
    }

    QStringList args;
    if (no_autostart) {
        args.append(QStringLiteral("--no-autostart"));
    }
    if (!QProcess::startDetached(exe, args)) {
        if (cb) {
            cb(false, QStringLiteral("Failed to launch HybridSynths: %1").arg(exe));
        }
        return;
    }

    launching_ = true;
    launch_poll_in_flight_ = false;
    launch_gen_ = cancel_gen_;
    launch_deadline_ms_ = QDateTime::currentMSecsSinceEpoch() + std::max(500, timeout_ms);
    launch_cb_ = std::move(cb);
    launch_poll_timer_->start(250);
}

void HybridSynthsClient::scheduleLaunchPollTick() {
    if (!launching_ || launch_gen_ != cancel_gen_) {
        return;
    }
    if (QDateTime::currentMSecsSinceEpoch() >= launch_deadline_ms_) {
        auto cb = std::move(launch_cb_);
        launching_ = false;
        launch_poll_in_flight_ = false;
        if (cb) {
            cb(false, QStringLiteral("Timed out waiting for HybridSynths control socket."));
        }
        return;
    }
    if (launch_poll_in_flight_) {
        launch_poll_timer_->start(250);
        return;
    }
    launch_poll_in_flight_ = true;
    const uint64_t expected_gen = launch_gen_;
    ping([this, expected_gen](const PingResult& res) {
        if (!launching_ || expected_gen != cancel_gen_) {
            return;
        }
        launch_poll_in_flight_ = false;
        if (res.ok) {
            auto cb = std::move(launch_cb_);
            launching_ = false;
            if (launch_poll_timer_) {
                launch_poll_timer_->stop();
            }
            if (cb) {
                cb(true, QString());
            }
            return;
        }
        if (QDateTime::currentMSecsSinceEpoch() >= launch_deadline_ms_) {
            auto cb = std::move(launch_cb_);
            launching_ = false;
            if (cb) {
                cb(false, QStringLiteral("Timed out waiting for HybridSynths control socket."));
            }
            return;
        }
        if (launch_poll_timer_) {
            launch_poll_timer_->start(250);
        }
    }, 600);
}

}  // namespace midiseq::gui
