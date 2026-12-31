#include "MainWindow.hpp"

#include "BlockStudioWidget.hpp"
#include "EventListWidget.hpp"
#include "GlobalAutomationWidget.hpp"
#include "HybridSynthsClient.hpp"
#include "MidiPortsDialog.hpp"
#include "PianoRollWidget.hpp"
#include "SettingsWidget.hpp"
#include "SongOverviewWidget.hpp"
#include "TooltipManager.hpp"
#include "TrackTimelineWidget.hpp"
#include "TrackerEditorWidget.hpp"
#include "UiThemeManager.hpp"
#include "UndoCommands.hpp"

#include "midiseq/DemoSong.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/ProjectSerializer.hpp"
#include "midiseq/SmfIo.hpp"
#include "midiseq/Types.hpp"

#include <QAbstractSpinBox>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QInputDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPolygonF>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QTableWidget>
#include <QSettings>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStatusBar>
#include <QTextEdit>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUndoStack>

#include <algorithm>
#include <cerrno>
#include <memory>

namespace midiseq::gui {

namespace {

bool isSyxgV1Packet(const std::vector<uint8_t>& pkt) noexcept {
    return pkt.size() >= 9 &&
           pkt[0] == 0xF0 && pkt[1] == 0x7D &&
           pkt[2] == 0x53 && pkt[3] == 0x59 &&
           pkt[4] == 0x58 && pkt[5] == 0x47 &&
           pkt[6] == 0x01 && pkt.back() == 0xF7;
}

bool isSyxgEndBatch(const std::vector<uint8_t>& pkt) noexcept {
    return isSyxgV1Packet(pkt) && pkt[7] == 0x7F;
}

bool isSyxgVstCommand(const std::vector<uint8_t>& pkt) noexcept {
    if (!isSyxgV1Packet(pkt)) {
        return false;
    }
    const uint8_t cmd = pkt[7];
    return cmd == 0x0F || cmd == 0x11 || cmd == 0x12 || cmd == 0x14;
}

bool isSyxgEngineConfigCommand(const std::vector<uint8_t>& pkt) noexcept {
    return isSyxgV1Packet(pkt) && pkt[7] == 0x0B;
}

int computeSysExPacketDelayMs(int base_pacing_ms, size_t pkt_size) noexcept {
    const int base_ms = std::clamp(base_pacing_ms, 1, 50);
    const int extra = (pkt_size > 256)
                          ? std::min(5, static_cast<int>((pkt_size + 255) / 512))
                          : 0;
    // Cap large chunk pacing at 8-10 ms so 75-chunk VST3 projects restore quickly.
    return (base_ms <= 10) ? std::min(10, base_ms + extra) : base_ms;
}

QIcon makePlayIcon() {
    QPixmap pm(20, 20);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(46, 204, 113));
    QPolygonF tri;
    tri << QPointF(5.0, 3.0) << QPointF(16.5, 10.0) << QPointF(5.0, 17.0);
    p.drawPolygon(tri);
    return QIcon(pm);
}

QIcon makePauseIcon() {
    QPixmap pm(20, 20);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(243, 156, 18));
    p.drawRoundedRect(QRectF(4.0, 3.0, 4.5, 14.0), 1.0, 1.0);
    p.drawRoundedRect(QRectF(11.5, 3.0, 4.5, 14.0), 1.0, 1.0);
    return QIcon(pm);
}

QIcon makeRewindStartIcon() {
    QPixmap pm(20, 20);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(207, 216, 220));
    p.drawRoundedRect(QRectF(3.5, 4.0, 2.6, 12.0), 0.8, 0.8);
    QPolygonF tri;
    tri << QPointF(16.0, 4.0) << QPointF(7.2, 10.0) << QPointF(16.0, 16.0);
    p.drawPolygon(tri);
    return QIcon(pm);
}

QIcon makeBackwardIcon() {
    QPixmap pm(20, 20);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(207, 216, 220));
    QPolygonF t1;
    t1 << QPointF(10.0, 4.0) << QPointF(2.5, 10.0) << QPointF(10.0, 16.0);
    QPolygonF t2;
    t2 << QPointF(17.5, 4.0) << QPointF(10.0, 10.0) << QPointF(17.5, 16.0);
    p.drawPolygon(t1);
    p.drawPolygon(t2);
    return QIcon(pm);
}

QIcon makeForwardIcon() {
    QPixmap pm(20, 20);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(207, 216, 220));
    QPolygonF t1;
    t1 << QPointF(2.5, 4.0) << QPointF(10.0, 10.0) << QPointF(2.5, 16.0);
    QPolygonF t2;
    t2 << QPointF(10.0, 4.0) << QPointF(17.5, 10.0) << QPointF(10.0, 16.0);
    p.drawPolygon(t1);
    p.drawPolygon(t2);
    return QIcon(pm);
}

QIcon makePanicIcon() {
    QPixmap pm(20, 20);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(QColor(142, 20, 20), 1.0));
    p.setBrush(QColor(211, 47, 47));
    p.drawRoundedRect(QRectF(1.5, 1.5, 17.0, 17.0), 4.0, 4.0);
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::white);
    p.drawRoundedRect(QRectF(8.6, 3.8, 2.8, 8.2), 1.2, 1.2);
    p.drawEllipse(QPointF(10.0, 14.8), 1.6, 1.6);
    return QIcon(pm);
}

QString describeMidiMessageShort(const MidiMessage& msg) {
    switch (msg.type) {
        case MidiEventType::NoteOn:
            return QStringLiteral("NoteOn ch%1 n%2 v%3")
                .arg(msg.channel + 1)
                .arg(msg.data1)
                .arg(msg.data2);
        case MidiEventType::NoteOff:
            return QStringLiteral("NoteOff ch%1 n%2")
                .arg(msg.channel + 1)
                .arg(msg.data1);
        case MidiEventType::ControlChange:
            return QStringLiteral("CC ch%1 #%2=%3")
                .arg(msg.channel + 1)
                .arg(msg.data1)
                .arg(msg.data2);
        case MidiEventType::ProgramChange:
            return QStringLiteral("PC ch%1 %2")
                .arg(msg.channel + 1)
                .arg(msg.data1);
        case MidiEventType::PitchBend:
            return QStringLiteral("PB ch%1 %2")
                .arg(msg.channel + 1)
                .arg(msg.pitch_bend);
        case MidiEventType::ChannelPressure:
            return QStringLiteral("CP ch%1 %2")
                .arg(msg.channel + 1)
                .arg(msg.data1);
        default:
            return QStringLiteral("Sys");
    }
}

}  // namespace

// Scheme A: Hold-to-peek Focus Spotlight Overlay (dims non-focused panes,
// keeps active pane clear with a glowing accent frame and high-contrast badge).
class FocusSpotlightOverlay final : public QWidget {
public:
    explicit FocusSpotlightOverlay(QWidget* parent = nullptr) : QWidget(parent) {
        setObjectName(QStringLiteral("focusSpotlightOverlay"));
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setFocusPolicy(Qt::NoFocus);
        connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
                this, [this] { update(); });
        hide();
    }

    void setSpotlight(const QRect& target_rect, const QString& label) {
        target_rect_ = target_rect;
        label_ = label;
        update();
    }

    QString label() const { return label_; }
    QRect targetRect() const noexcept { return target_rect_; }

protected:
    void paintEvent(QPaintEvent*) override {
        if (!target_rect_.isValid() || width() <= 0 || height() <= 0) {
            return;
        }
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QColor accent = UiThemeManager::instance().focusAccentColor();
        const QRect safe_target = target_rect_.intersected(rect());

        // 1. Dark spotlight cutout leaving active pane bright
        QPainterPath dim_path;
        dim_path.setFillRule(Qt::OddEvenFill);
        dim_path.addRect(QRectF(rect()));
        dim_path.addRoundedRect(QRectF(safe_target), 4.0, 4.0);
        p.fillPath(dim_path, QColor(4, 7, 12, UiThemeManager::instance().spotlightDimAlpha()));

        // 2. High-contrast glowing outer accent border + crisp inner white border
        p.setBrush(Qt::NoBrush);
        QColor outer_glow = accent;
        outer_glow.setAlpha(110);
        p.setPen(QPen(outer_glow, 8.0));
        p.drawRoundedRect(QRectF(safe_target).adjusted(-2.0, -2.0, 2.0, 2.0), 6.0, 6.0);
        p.setPen(QPen(accent, 4.0));
        p.drawRoundedRect(QRectF(safe_target), 4.0, 4.0);
        p.setPen(QPen(QColor(255, 255, 255, 235), 1.5));
        p.drawRoundedRect(QRectF(safe_target).adjusted(2.0, 2.0, -2.0, -2.0), 3.0, 3.0);

        // 3. Large readable pill badge centered in pane (or below thin strips like Overview)
        QFont title_f = p.font();
        title_f.setPointSize(18);
        title_f.setBold(true);
        QFont sub_f = p.font();
        sub_f.setPointSize(12);
        sub_f.setBold(false);

        const QFontMetrics tfm(title_f);
        const QFontMetrics sfm(sub_f);
        const QString sub_text = QStringLiteral("Arrows / WASD: Switch Pane  |  Esc: Cancel  |  Release Tab to confirm");
        const int pad_x = 28;
        const int pad_y = 16;
        const int badge_w = std::max(tfm.horizontalAdvance(label_), sfm.horizontalAdvance(sub_text)) + pad_x * 2;
        const int badge_h = tfm.height() + sfm.height() + pad_y * 2 + 6;

        int bx = safe_target.center().x() - badge_w / 2;
        int by = safe_target.center().y() - badge_h / 2;
        if (safe_target.height() < badge_h + 16) {
            by = safe_target.bottom() + 10;
            if (by + badge_h > height() - 8) {
                by = safe_target.top() - badge_h - 10;
            }
        }
        bx = std::clamp(bx, 8, std::max(8, width() - badge_w - 8));
        by = std::clamp(by, 8, std::max(8, height() - badge_h - 8));
        const QRectF badge_rect(bx, by, badge_w, badge_h);

        p.setBrush(QColor(15, 22, 32, 240));
        p.setPen(QPen(accent, 3.0));
        p.drawRoundedRect(badge_rect, 12.0, 12.0);

        p.setFont(title_f);
        p.setPen(Qt::white);
        p.drawText(QRectF(bx + pad_x, by + pad_y, badge_w - pad_x * 2, tfm.height()),
                   Qt::AlignCenter, label_);

        p.setFont(sub_f);
        p.setPen(QColor(186, 204, 224));
        p.drawText(QRectF(bx + pad_x, by + pad_y + tfm.height() + 6, badge_w - pad_x * 2, sfm.height()),
                   Qt::AlignCenter, sub_text);
    }

private:
    QRect target_rect_;
    QString label_;
};

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent),
      engine_(backend_),
      song_(buildDefaultDemoSong(120.0)),
      undo_stack_(new QUndoStack(this)) {
    undo_stack_->setUndoLimit(200);
    setWindowTitle(QStringLiteral("midiseq — 16ch ALSA MIDI Sequencer (Cakewalk PA9 × Tracker)"));
    setMinimumSize(720, 480);
    if (QScreen* scr = QGuiApplication::primaryScreen()) {
        const QRect avail = scr->availableGeometry();
        if (avail.isValid() && avail.width() > 320 && avail.height() > 240) {
            const int w = std::min(1420, std::max(720, avail.width() - 24));
            const int h = std::min(780, std::max(480, avail.height() - 48));
            resize(w, h);
            move(avail.x() + (avail.width() - w) / 2, avail.y() + (avail.height() - h) / 2);
        } else {
            resize(1420, 780);
        }
    } else {
        resize(1420, 780);
    }

    // Hide bottom statusBar to save vertical space (status labels live in top Transport toolbar, Option T1)
    statusBar()->hide();
    statusBar()->setMaximumHeight(0);

    transient_status_timer_ = new QTimer(this);
    transient_status_timer_->setSingleShot(true);
    connect(transient_status_timer_, &QTimer::timeout,
            this, &MainWindow::clearTransientStatusMessage);

    TooltipManager::instance().installOnApplication(qApp);
    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        TooltipManager::instance().loadFromSettings(settings);
        UiThemeManager::instance().loadFromSettings(settings);
    }
    if (qApp) {
        qApp->setStyleSheet(UiThemeManager::instance().scrollBarStyleSheet());
    }
    connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
            this, [] {
                if (qApp) {
                    qApp->setStyleSheet(UiThemeManager::instance().scrollBarStyleSheet());
                }
            });

    setupTransportToolBar();

    std::string err;
    if (backend_.open("midiseq_gui", &err)) {
        restoreMidiPortSettings();
        updateAlsaStatusMessage();
    } else {
        const QString warn = QStringLiteral("ALSA init warning: %1").arg(QString::fromStdString(err));
        if (alsa_ports_btn_) {
            alsa_ports_btn_->setToolTip(warn);
        }
        showTransientStatusMessage(warn, 5000, true);
    }

    setupWorkspace();
    setupMenus();
    hs_client_ = new HybridSynthsClient(this);
    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        loadMetronomeSettings(settings);
        loadMidiClockSettings(settings);
        loadHybridSynthsSettings(settings);
    }

    connect(qApp, &QApplication::focusChanged, this, &MainWindow::onAppFocusChanged);
    spotlight_overlay_ = new FocusSpotlightOverlay(this);
    spotlight_overlay_->hide();
    if (qApp) {
        qApp->installEventFilter(this);
    }

    syncing_ui_ = true;
    bpm_spin_->setValue(song_.bpm);
    key_combo_->setCurrentIndex(song_.root_key % 12);
    const int sc_idx = scale_combo_->findData(static_cast<int>(song_.scale));
    scale_combo_->setCurrentIndex(sc_idx >= 0 ? sc_idx : 1);
    syncing_ui_ = false;

    engine_.setLiveInputEnabled(true);
    engine_.setMidiThru(true);
    engine_.setLiveProcessorChain(nullptr);

    async_compiler_.setResultCallback(
        [this](uint64_t, SequenceData&& seq, const Song::CompileStats&) {
            engine_.setSequence(seq);
        });
    async_compiler_.start();

    recompile_debounce_timer_ = new QTimer(this);
    recompile_debounce_timer_->setSingleShot(true);
    recompile_debounce_timer_->setInterval(20);
    connect(recompile_debounce_timer_, &QTimer::timeout,
            this, &MainWindow::onRecompileDebounceTimeout);

    recompileSongToEngine(true);
    engine_.startThread();
    syncPositionToViews(0);
    updateActiveBlockStatusLabel();
    if (track_timeline_) {
        track_timeline_->notifyViewportChanged();
    }
    if (song_overview_) {
        song_overview_->refreshFromSong();
    }
    QTimer::singleShot(0, this, [this] {
        if (track_timeline_) {
            track_timeline_->notifyViewportChanged();
        }
        if (song_overview_) {
            song_overview_->refreshFromSong();
        }
    });

    telemetry_timer_ = new QTimer(this);
    telemetry_timer_->setInterval(33);
    connect(telemetry_timer_, &QTimer::timeout, this, &MainWindow::onPollTelemetry);
    telemetry_timer_->start();

    sysex_timer_ = new QTimer(this);
    sysex_timer_->setSingleShot(true);
    connect(sysex_timer_, &QTimer::timeout, this, &MainWindow::onSendNextSysExPacket);

    sysex_cooldown_timer_ = new QTimer(this);
    sysex_cooldown_timer_->setSingleShot(true);
    connect(sysex_cooldown_timer_, &QTimer::timeout, this, &MainWindow::onSysExCooldownFinished);
}

MainWindow::~MainWindow() {
    destroying_ = true;
    if (telemetry_timer_) {
        telemetry_timer_->stop();
    }
    cancelSysExSend();
    cancelHybridSynthsRestore();
    if (recompile_debounce_timer_) {
        recompile_debounce_timer_->stop();
    }
    recompile_trailing_pending_ = false;
    async_compiler_.stop();
    if (qApp) {
        qApp->disconnect(this);
        qApp->removeEventFilter(this);
    }
    if (mdi_area_) {
        mdi_area_->disconnect(this);
    }
    if (track_timeline_) {
        track_timeline_->disconnect(this);
    }
    if (block_studio_) {
        block_studio_->disconnect(this);
    }
    engine_.stop();
    engine_.stopThread();
    backend_.close();

    // Destroy child widgets referencing song_ BEFORE MainWindow member song_ is destroyed.
    if (QWidget* central = takeCentralWidget()) {
        delete central;
    }
    mdi_area_ = nullptr;
    track_timeline_ = nullptr;
    block_studio_ = nullptr;
    piano_roll_ = nullptr;
    tracker_editor_ = nullptr;
    timeline_subwindow_ = nullptr;
    block_studio_subwindow_ = nullptr;
    piano_roll_subwindow_ = nullptr;
    tracker_subwindow_ = nullptr;
    song_overview_ = nullptr;
    position_edit_ = nullptr;
    position_prefix_label_ = nullptr;
    delete undo_stack_;
    undo_stack_ = nullptr;
}

void MainWindow::setupMenus() {
    auto* file_menu = menuBar()->addMenu(QStringLiteral("&File"));
    auto* new_act = file_menu->addAction(QStringLiteral("&New Song"));
    new_act->setShortcut(QKeySequence::New);
    connect(new_act, &QAction::triggered, this, &MainWindow::onNewSong);

    auto* open_act = file_menu->addAction(QStringLiteral("&Open Project (.msq.json)..."));
    open_act->setShortcut(QKeySequence::Open);
    connect(open_act, &QAction::triggered, this, &MainWindow::onOpenProject);

    auto* save_act = file_menu->addAction(QStringLiteral("&Save Project"));
    save_act->setShortcut(QKeySequence::Save);
    connect(save_act, &QAction::triggered, this, &MainWindow::onSaveProject);

    auto* save_as_act = file_menu->addAction(QStringLiteral("Save Project &As..."));
    save_as_act->setShortcut(QKeySequence::SaveAs);
    connect(save_as_act, &QAction::triggered, this, &MainWindow::onSaveProjectAs);

    file_menu->addSeparator();
    auto* import_mid_act = file_menu->addAction(QStringLiteral("Import MIDI (.mid)..."));
    connect(import_mid_act, &QAction::triggered, this, &MainWindow::onImportMidi);
    auto* export_mid_act = file_menu->addAction(QStringLiteral("Export MIDI (.mid)..."));
    connect(export_mid_act, &QAction::triggered, this, &MainWindow::onExportMidi);

    file_menu->addSeparator();
    auto* reload_act = file_menu->addAction(QStringLiteral("Reload Demo Song"));
    connect(reload_act, &QAction::triggered, this, &MainWindow::onReloadDemoSong);
    file_menu->addSeparator();
    auto* quit_act = file_menu->addAction(QStringLiteral("&Quit"));
    quit_act->setShortcut(QKeySequence::Quit);
    connect(quit_act, &QAction::triggered, this, &QWidget::close);

    auto* edit_menu = menuBar()->addMenu(QStringLiteral("&Edit"));
    QAction* undo_act = undo_stack_->createUndoAction(this, QStringLiteral("&Undo"));
    undo_act->setShortcut(QKeySequence::Undo);
    QAction* redo_act = undo_stack_->createRedoAction(this, QStringLiteral("&Redo"));
    redo_act->setShortcut(QKeySequence::Redo);
    edit_menu->addAction(undo_act);
    edit_menu->addAction(redo_act);
    edit_menu->addSeparator();
    auto* open_bs_act = edit_menu->addAction(QStringLiteral("Open Blocks"));
    connect(open_bs_act, &QAction::triggered, this, [this] {
        openBlockStudio(track_timeline_->selectedBlockId());
    });
    auto* open_tl_act = edit_menu->addAction(QStringLiteral("Open Tracks"));
    connect(open_tl_act, &QAction::triggered, this, &MainWindow::openTrackTimeline);
    auto* open_pr_act = edit_menu->addAction(QStringLiteral("Open Piano Roll"));
    open_pr_act->setShortcut(QKeySequence(Qt::Key_F5));
    connect(open_pr_act, &QAction::triggered, this, &MainWindow::openPianoRollForSelected);
    auto* open_trk_act = edit_menu->addAction(QStringLiteral("Open Tracker Editor"));
    open_trk_act->setShortcut(QKeySequence(Qt::Key_F6));
    connect(open_trk_act, &QAction::triggered, this, &MainWindow::openTrackerForSelected);

    auto* transport_menu = menuBar()->addMenu(QStringLiteral("&Transport"));
    transport_menu->addAction(rewind_action_);
    transport_menu->addAction(backward_action_);
    transport_menu->addAction(play_pause_action_);
    transport_menu->addAction(forward_action_);
    transport_menu->addSeparator();
    transport_menu->addAction(panic_action_);

    auto* midi_menu = menuBar()->addMenu(QStringLiteral("&MIDI"));
    auto* ports_act = midi_menu->addAction(QStringLiteral("ALSA Ports..."));
    connect(ports_act, &QAction::triggered, this, &MainWindow::onOpenMidiPorts);
    midi_menu->addSeparator();

    auto* imp_syx_act = midi_menu->addAction(QStringLiteral("Import .syx into Project (HybridSynths)..."));
    connect(imp_syx_act, &QAction::triggered, this, &MainWindow::onImportSyxToProject);
    auto* exp_syx_act = midi_menu->addAction(QStringLiteral("Export Project SysEx (.syx)..."));
    connect(exp_syx_act, &QAction::triggered, this, &MainWindow::onExportProjectSyx);
    auto* send_syx_act = midi_menu->addAction(QStringLiteral("Send Project SysEx Now"));
    connect(send_syx_act, &QAction::triggered, this, &MainWindow::sendProjectSysExNow);
    auto* clr_syx_act = midi_menu->addAction(QStringLiteral("Clear Project SysEx"));
    connect(clr_syx_act, &QAction::triggered, this, &MainWindow::onClearProjectSyx);
    auto_send_sysex_action_ = midi_menu->addAction(QStringLiteral("Auto-Send Project SysEx on Load"));
    auto_send_sysex_action_->setCheckable(true);
    auto_send_sysex_action_->setChecked(song_.auto_send_startup_sysex);
    connect(auto_send_sysex_action_, &QAction::toggled, this, [this](bool checked) {
        song_.auto_send_startup_sysex = checked;
    });
    midi_menu->addSeparator();

    auto* gm_reset_act = midi_menu->addAction(QStringLiteral("Send GM System On (SysEx)"));
    connect(gm_reset_act, &QAction::triggered, this, [this] { onSendSysExReset(SysExResetType::GM); });
    auto* gs_reset_act = midi_menu->addAction(QStringLiteral("Send Roland GS Reset (SysEx)"));
    connect(gs_reset_act, &QAction::triggered, this, [this] { onSendSysExReset(SysExResetType::GS); });
    auto* xg_reset_act = midi_menu->addAction(QStringLiteral("Send Yamaha XG System On (SysEx)"));
    connect(xg_reset_act, &QAction::triggered, this, [this] { onSendSysExReset(SysExResetType::XG); });
    auto* custom_syx_act = midi_menu->addAction(QStringLiteral("Send Custom SysEx (Hex)..."));
    connect(custom_syx_act, &QAction::triggered, this, &MainWindow::onSendCustomSysEx);
    midi_menu->addSeparator();

    send_clock_action_ = midi_menu->addAction(QStringLiteral("Send MIDI Clock (24 PPQ)"));
    send_clock_action_->setCheckable(true);
    send_clock_action_->setChecked(false);
    connect(send_clock_action_, &QAction::toggled, this, &MainWindow::onSendClockToggled);

    auto* view_menu = menuBar()->addMenu(QStringLiteral("&View"));
    auto* show_bs_act = view_menu->addAction(QStringLiteral("Blocks"));
    connect(show_bs_act, &QAction::triggered, this, [this] {
        openBlockStudio(QString());
    });
    auto* show_track_act = view_menu->addAction(QStringLiteral("Tracks"));
    connect(show_track_act, &QAction::triggered, this, &MainWindow::openTrackTimeline);
    auto* show_settings_act = view_menu->addAction(QStringLiteral("Settings..."));
    connect(show_settings_act, &QAction::triggered, this, &MainWindow::openSettings);
    switch_workspace_action_ = view_menu->addAction(QStringLiteral("Switch Tracks / Blocks"));
    switch_workspace_action_->setShortcuts(
        {QKeySequence(Qt::CTRL | Qt::Key_QuoteLeft), QKeySequence(Qt::CTRL | Qt::Key_Tab)});
    switch_workspace_action_->setShortcutContext(Qt::WindowShortcut);
    connect(switch_workspace_action_, &QAction::triggered, this, &MainWindow::toggleWorkspaceTab);
    auto* quick_focus_menu = view_menu->addMenu(QStringLiteral("Quick Focus Pane"));
    const std::array<QString, 6> slot_labels = {
        QStringLiteral("Tracks Table / Insert FX Rack"),
        QStringLiteral("Clip Timeline (Tracks)"),
        QStringLiteral("Piano Roll"),
        QStringLiteral("Tracker"),
        QStringLiteral("Events"),
        QStringLiteral("Clip Library / Block Pool"),
    };
    const std::array<Qt::Key, 6> slot_keys = {
        Qt::Key_1, Qt::Key_2, Qt::Key_3, Qt::Key_4, Qt::Key_5, Qt::Key_6
    };
    for (size_t i = 0; i < 6; ++i) {
        QAction* act = quick_focus_menu->addAction(slot_labels[i]);
        act->setShortcut(QKeySequence(Qt::CTRL | slot_keys[i]));
        act->setShortcutContext(Qt::WindowShortcut);
        const int slot = static_cast<int>(i) + 1;
        connect(act, &QAction::triggered, this, [this, slot] { focusWorkspacePaneBySlot(slot); });
        focus_pane_actions_[i] = act;
    }
    auto* show_pr_act = view_menu->addAction(QStringLiteral("Piano Roll Editor (F5)"));
    connect(show_pr_act, &QAction::triggered, this, &MainWindow::openPianoRollForSelected);
    auto* show_trk_act = view_menu->addAction(QStringLiteral("Tracker Editor (F6)"));
    connect(show_trk_act, &QAction::triggered, this, &MainWindow::openTrackerForSelected);
    view_menu->addSeparator();
    tabbed_view_action_ = view_menu->addAction(QStringLiteral("Tabbed Focus Mode"));
    tabbed_view_action_->setCheckable(true);
    tabbed_view_action_->setChecked(true);
    connect(tabbed_view_action_, &QAction::toggled, this, [this](bool tabbed) {
        mdi_area_->setViewMode(tabbed ? QMdiArea::TabbedView : QMdiArea::SubWindowView);
        mdi_area_->setDocumentMode(tabbed);
        if (tabbed) {
            mdi_area_->setTabsClosable(false);
        }
    });
    view_menu->addSeparator();
    auto* tile_act = view_menu->addAction(QStringLiteral("Tile Windows"));
    connect(tile_act, &QAction::triggered, mdi_area_, &QMdiArea::tileSubWindows);
    auto* cascade_act = view_menu->addAction(QStringLiteral("Cascade Windows"));
    connect(cascade_act, &QAction::triggered, mdi_area_, &QMdiArea::cascadeSubWindows);
}

void MainWindow::setupTransportToolBar() {
    auto* tb = addToolBar(QStringLiteral("Transport"));
    tb->setMovable(false);
    tb->setToolButtonStyle(Qt::ToolButtonIconOnly);
    tb->setIconSize(QSize(20, 20));

    play_icon_ = makePlayIcon();
    pause_icon_ = makePauseIcon();

    rewind_action_ = new QAction(makeRewindStartIcon(), QStringLiteral("Rewind to Start"), this);
    rewind_action_->setShortcut(QKeySequence(Qt::Key_W));
    rewind_action_->setShortcutContext(Qt::WindowShortcut);
    rewind_action_->setToolTip(QStringLiteral("Rewind to Start (W)"));
    addAction(rewind_action_);

    backward_action_ = new QAction(makeBackwardIcon(), QStringLiteral("Backward"), this);
    backward_action_->setShortcut(QKeySequence(Qt::Key_Comma));
    backward_action_->setShortcutContext(Qt::WindowShortcut);
    backward_action_->setToolTip(QStringLiteral("Backward by Bar resolution (,)  |  4 Bars (Ctrl+,)"));
    addAction(backward_action_);

    backward_4bars_action_ = new QAction(QStringLiteral("Backward 4 Bars"), this);
    backward_4bars_action_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma));
    backward_4bars_action_->setShortcutContext(Qt::WindowShortcut);
    addAction(backward_4bars_action_);

    play_pause_action_ = new QAction(play_icon_, QStringLiteral("Play / Pause"), this);
    play_pause_action_->setShortcut(QKeySequence(Qt::Key_Space));
    play_pause_action_->setShortcutContext(Qt::WindowShortcut);
    play_pause_action_->setToolTip(QStringLiteral("Play / Pause (Space)"));
    addAction(play_pause_action_);

    forward_action_ = new QAction(makeForwardIcon(), QStringLiteral("Forward"), this);
    forward_action_->setShortcut(QKeySequence(Qt::Key_Period));
    forward_action_->setShortcutContext(Qt::WindowShortcut);
    forward_action_->setToolTip(QStringLiteral("Forward by Bar resolution (.)  |  4 Bars (Ctrl+.)"));
    addAction(forward_action_);

    forward_4bars_action_ = new QAction(QStringLiteral("Forward 4 Bars"), this);
    forward_4bars_action_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Period));
    forward_4bars_action_->setShortcutContext(Qt::WindowShortcut);
    addAction(forward_4bars_action_);

    panic_action_ = new QAction(makePanicIcon(), QStringLiteral("Panic (!)"), this);
    panic_action_->setToolTip(QStringLiteral("Panic — All Notes Off / Reset MIDI"));
    addAction(panic_action_);

    connect(rewind_action_, &QAction::triggered, this, &MainWindow::onRewindToStart);
    connect(backward_action_, &QAction::triggered, this, &MainWindow::onStepBackward);
    connect(backward_4bars_action_, &QAction::triggered, this, &MainWindow::onStepBackward4Bars);
    connect(play_pause_action_, &QAction::triggered, this, &MainWindow::onTogglePlay);
    connect(forward_action_, &QAction::triggered, this, &MainWindow::onStepForward);
    connect(forward_4bars_action_, &QAction::triggered, this, &MainWindow::onStepForward4Bars);
    connect(panic_action_, &QAction::triggered, this, &MainWindow::onPanic);

    tb->addWidget(new QLabel(QStringLiteral(" BPM: "), tb));
    bpm_spin_ = new QDoubleSpinBox(tb);
    bpm_spin_->setRange(20.0, 400.0);
    bpm_spin_->setDecimals(1);
    bpm_spin_->setValue(song_.bpm);
    bpm_spin_->setToolTip(QStringLiteral("Song tempo in BPM (20-400)"));
    connect(bpm_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, &MainWindow::onBpmChanged);
    tb->addWidget(bpm_spin_);

    tb->addSeparator();
    tb->addWidget(new QLabel(QStringLiteral(" Key: "), tb));
    key_combo_ = new QComboBox(tb);
    key_combo_->setToolTip(QStringLiteral("Song root key (used by scale highlight and live/block algorithms)"));
    key_combo_->addItems({
        QStringLiteral("C"),  QStringLiteral("C#"), QStringLiteral("D"),  QStringLiteral("D#"),
        QStringLiteral("E"),  QStringLiteral("F"),  QStringLiteral("F#"), QStringLiteral("G"),
        QStringLiteral("G#"), QStringLiteral("A"),  QStringLiteral("A#"), QStringLiteral("B"),
    });
    tb->addWidget(key_combo_);

    scale_combo_ = new QComboBox(tb);
    scale_combo_->setToolTip(QStringLiteral("Song scale mode (used by scale highlight and live/block algorithms)"));
    scale_combo_->addItem(QStringLiteral("Chromatic"), static_cast<int>(ScaleType::Chromatic));
    scale_combo_->addItem(QStringLiteral("Major"), static_cast<int>(ScaleType::Major));
    scale_combo_->addItem(QStringLiteral("Natural Minor"), static_cast<int>(ScaleType::NaturalMinor));
    scale_combo_->addItem(QStringLiteral("Harmonic Minor"), static_cast<int>(ScaleType::HarmonicMinor));
    scale_combo_->addItem(QStringLiteral("Dorian"), static_cast<int>(ScaleType::Dorian));
    scale_combo_->addItem(QStringLiteral("Mixolydian"), static_cast<int>(ScaleType::Mixolydian));
    scale_combo_->addItem(QStringLiteral("Pentatonic Major"), static_cast<int>(ScaleType::PentatonicMajor));
    scale_combo_->addItem(QStringLiteral("Pentatonic Minor"), static_cast<int>(ScaleType::PentatonicMinor));
    scale_combo_->addItem(QStringLiteral("Blues"), static_cast<int>(ScaleType::Blues));
    tb->addWidget(scale_combo_);

    connect(key_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onKeyScaleChanged);
    connect(scale_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onKeyScaleChanged);

    focus_position_action_ = new QAction(QStringLiteral("Jump to Position"), this);
    focus_position_action_->setShortcut(QKeySequence(Qt::Key_Semicolon));
    focus_position_action_->setShortcutContext(Qt::WindowShortcut);
    connect(focus_position_action_, &QAction::triggered, this, &MainWindow::onFocusPositionEdit);
    addAction(focus_position_action_);

    focus_loop_start_action_ = new QAction(QStringLiteral("Edit Loop Start Bar"), this);
    focus_loop_start_action_->setShortcut(QKeySequence(Qt::Key_BracketLeft));
    focus_loop_start_action_->setShortcutContext(Qt::WindowShortcut);
    connect(focus_loop_start_action_, &QAction::triggered, this, &MainWindow::onFocusLoopStartEdit);
    addAction(focus_loop_start_action_);

    focus_loop_end_action_ = new QAction(QStringLiteral("Edit Loop End Bar"), this);
    focus_loop_end_action_->setShortcut(QKeySequence(Qt::Key_BracketRight));
    focus_loop_end_action_->setShortcutContext(Qt::WindowShortcut);
    connect(focus_loop_end_action_, &QAction::triggered, this, &MainWindow::onFocusLoopEndEdit);
    addAction(focus_loop_end_action_);

    zoom_in_action_ = new QAction(QStringLiteral("Zoom / Font In"), this);
    zoom_in_action_->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Equal),
                                   QKeySequence(Qt::CTRL | Qt::Key_Plus)});
    zoom_in_action_->setShortcutContext(Qt::WindowShortcut);
    connect(zoom_in_action_, &QAction::triggered, this, [this] { handleContextualZoom(1, true); });
    addAction(zoom_in_action_);

    zoom_out_action_ = new QAction(QStringLiteral("Zoom / Font Out"), this);
    zoom_out_action_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Minus));
    zoom_out_action_->setShortcutContext(Qt::WindowShortcut);
    connect(zoom_out_action_, &QAction::triggered, this, [this] { handleContextualZoom(-1, true); });
    addAction(zoom_out_action_);

    zoom_reset_action_ = new QAction(QStringLiteral("Reset Zoom / Font"), this);
    zoom_reset_action_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_0));
    zoom_reset_action_->setShortcutContext(Qt::WindowShortcut);
    connect(zoom_reset_action_, &QAction::triggered, this, [this] { handleContextualZoom(0, true); });
    addAction(zoom_reset_action_);

    tb->addSeparator();
    auto* status_host = new QWidget(tb);
    status_host->setObjectName(QStringLiteral("topStatusHost"));
    status_host->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    status_host->setMinimumWidth(0);
    auto* slay = new QHBoxLayout(status_host);
    slay->setContentsMargins(6, 0, 6, 0);
    slay->setSpacing(6);

    auto makeVLine = [status_host]() {
        auto* sep = new QFrame(status_host);
        sep->setFrameShape(QFrame::VLine);
        sep->setFrameShadow(QFrame::Sunken);
        sep->setFixedHeight(16);
        return sep;
    };

    cached_block_status_text_ = QStringLiteral("Block: (none)");
    active_block_status_label_ = new QLabel(cached_block_status_text_, status_host);
    active_block_status_label_->setObjectName(QStringLiteral("activeBlockStatusLabel"));
    active_block_status_label_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    active_block_status_label_->setStyleSheet(QStringLiteral("font-weight: bold; padding: 0 4px;"));
    active_block_status_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    active_block_status_label_->setMinimumWidth(0);
    slay->addWidget(active_block_status_label_, 2);

    slay->addWidget(makeVLine());

    midi_in_label_ = new QLabel(QStringLiteral("MIDI In: (idle)"), status_host);
    midi_in_label_->setObjectName(QStringLiteral("midiInStatusLabel"));
    midi_in_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    midi_in_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    midi_in_label_->setMinimumWidth(0);
    midi_in_label_->setStyleSheet(QStringLiteral("font-family: monospace; color: #444; padding: 0 4px;"));
    midi_in_label_->setToolTip(QStringLiteral("Most recent incoming MIDI message"));
    slay->addWidget(midi_in_label_, 1);

    tb->addWidget(status_host);

    alsa_ports_btn_ = new QPushButton(QStringLiteral("ALSA Ports..."), tb);
    alsa_ports_btn_->setObjectName(QStringLiteral("alsaPortsButton"));
    alsa_ports_btn_->setToolTip(QStringLiteral("Configure ALSA MIDI In / Out port connections"));
    connect(alsa_ports_btn_, &QPushButton::clicked, this, &MainWindow::onOpenMidiPorts);
    tb->addWidget(alsa_ports_btn_);
}

void MainWindow::setupWorkspace() {
    mdi_area_ = new QMdiArea(this);
    mdi_area_->setMinimumSize(640, 420);
    mdi_area_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    mdi_area_->setViewMode(QMdiArea::TabbedView);
    mdi_area_->setTabPosition(QTabWidget::West);
    mdi_area_->setDocumentMode(true);
    mdi_area_->setTabsClosable(false);
    setCentralWidget(mdi_area_);

    // Workspace 2: Tracks (16-Track Clip Timeline + Synced Melody Editor)
    track_timeline_ = new TrackTimelineWidget(
        song_, undo_stack_,
        {},  // songStructureChanged already connects to MainWindow::onSongModified()
        [this](const QString& bid) { onBlockEditedUnified(bid); },
        this);
    track_timeline_->setAttribute(Qt::WA_DeleteOnClose, false);
    song_overview_ = track_timeline_->songOverview();
    if (auto* tslot = track_timeline_->transportSlotLayout()) {
        QWidget* tparent = track_timeline_->topBarWidget() ? track_timeline_->topBarWidget()
                                                           : static_cast<QWidget*>(track_timeline_);
        position_prefix_label_ = new QLabel(QStringLiteral("Pos:"), tparent);
        position_prefix_label_->setCursor(Qt::PointingHandCursor);
        position_prefix_label_->setToolTip(
            QStringLiteral("Click or press ; to enter position (xx | xx:yy | xx:yy:zz)"));
        position_prefix_label_->setStyleSheet(QStringLiteral("font-family: monospace; font-weight: bold;"));
        position_prefix_label_->installEventFilter(this);
        tslot->addWidget(position_prefix_label_);

        position_edit_ = new QLineEdit(QStringLiteral("001:01:000"), tparent);
        position_edit_->setObjectName(QStringLiteral("transportPositionEdit"));
        QFont pos_font(QStringLiteral("monospace"));
        pos_font.setBold(true);
        position_edit_->setFont(pos_font);
        const int pos_w = std::max(
            132, QFontMetrics(pos_font).horizontalAdvance(QStringLiteral("0000:00:000")) + 24);
        position_edit_->setFixedWidth(pos_w);
        position_edit_->setAlignment(Qt::AlignCenter);
        position_edit_->setToolTip(
            QStringLiteral("Position (Bar:Beat:Tick) — Click or press ; to jump (xx | xx:yy | xx:yy:zz)"));
        position_edit_->setStyleSheet(
            QStringLiteral("font-family: monospace; font-weight: bold; padding: 1px 6px;"));
        position_edit_->installEventFilter(this);
        connect(position_edit_, &QLineEdit::returnPressed, this, &MainWindow::onPositionEditCommitted);
        tslot->addWidget(position_edit_);

        tslot->addSpacing(6);
        auto addTransportBtn = [tslot, tparent](QAction* act) {
            auto* btn = new QToolButton(tparent);
            btn->setDefaultAction(act);
            btn->setAutoRaise(true);
            btn->setIconSize(QSize(18, 18));
            btn->setToolButtonStyle(Qt::ToolButtonIconOnly);
            if (act && !act->toolTip().isEmpty()) {
                btn->setToolTip(act->toolTip());
            }
            tslot->addWidget(btn);
        };
        addTransportBtn(rewind_action_);
        addTransportBtn(backward_action_);
        addTransportBtn(play_pause_action_);
        addTransportBtn(forward_action_);
        addTransportBtn(panic_action_);
    }
    timeline_subwindow_ = mdi_area_->addSubWindow(track_timeline_);
    timeline_subwindow_->setAttribute(Qt::WA_DeleteOnClose, false);
    timeline_subwindow_->setWindowTitle(QStringLiteral("Tracks"));

    auto installLoopFilter = [this](QSpinBox* spin) {
        if (!spin) return;
        spin->installEventFilter(this);
        if (auto* le = spin->findChild<QLineEdit*>()) {
            le->installEventFilter(this);
        }
    };
    installLoopFilter(track_timeline_->loopStartSpin());
    installLoopFilter(track_timeline_->loopEndSpin());

    // Workspace 1 (F1): Blocks (Block Pool, Source Editor, Insert FX Rack)
    block_studio_ = new BlockStudioWidget(
        song_, undo_stack_,
        [this](const QString& bid) { onBlockEditedUnified(bid); },
        this);
    block_studio_->setAttribute(Qt::WA_DeleteOnClose, false);
    block_studio_subwindow_ = mdi_area_->addSubWindow(block_studio_);
    block_studio_subwindow_->setAttribute(Qt::WA_DeleteOnClose, false);
    block_studio_subwindow_->setWindowTitle(QStringLiteral("Blocks"));

    // Workspace 3 (West tab bottom): Settings (Tooltips, Fonts & Zoom, Colors)
    settings_widget_ = new SettingsWidget(track_timeline_, block_studio_, this);
    settings_widget_->setAttribute(Qt::WA_DeleteOnClose, false);
    settings_subwindow_ = mdi_area_->addSubWindow(settings_widget_);
    settings_subwindow_->setAttribute(Qt::WA_DeleteOnClose, false);
    settings_subwindow_->setWindowTitle(QStringLiteral("Settings"));

    if (track_timeline_->melodyEventList() && block_studio_->eventList()) {
        connect(track_timeline_->melodyEventList(), &EventListWidget::fontSizeChanged,
                block_studio_->eventList(), [this](int px) {
                    if (block_studio_ && block_studio_->eventList()) {
                        block_studio_->eventList()->setFontSizePx(px, false);
                    }
                });
        connect(block_studio_->eventList(), &EventListWidget::fontSizeChanged,
                track_timeline_->melodyEventList(), [this](int px) {
                    if (track_timeline_ && track_timeline_->melodyEventList()) {
                        track_timeline_->melodyEventList()->setFontSizePx(px, false);
                    }
                });
    }

    connect(mdi_area_, &QMdiArea::subWindowActivated,
            this, [this](QMdiSubWindow* sub) {
                if (sub && sub != last_active_subwindow_) {
                    if (engine_.isPlaying()) {
                        onStop();
                    }
                    last_active_subwindow_ = sub;
                    if (sub == block_studio_subwindow_ && block_studio_) {
                        block_studio_->setPlayheadTick(block_position_tick_);
                        const QString bid = block_studio_->selectedBlockId();
                        const MidiBlock* blk = bid.isEmpty() ? nullptr : song_.findBlock(bid.toStdString());
                        engine_.setRecordMonitorChannel(blk ? static_cast<int>(blk->default_channel & 0x0F) : 15);
                    } else if (sub == timeline_subwindow_) {
                        if (track_timeline_) {
                            engine_.setRecordMonitorChannel(track_timeline_->selectedTrack());
                        }
                        syncPositionToViews(ui_position_tick_);
                    }
                }
                if (sub == settings_subwindow_ && settings_widget_) {
                    settings_widget_->syncFromWidgets();
                    settings_widget_->setMetronomeVolumePercent(metronome_volume_pct_);
                    settings_widget_->setCountInBars(count_in_bars_);
                    settings_widget_->setHybridSynthsAutoDump(hs_auto_dump_on_save_);
                    settings_widget_->setHybridSynthsAutoRestore(hs_auto_restore_on_open_);
                }
                syncLiveRecordingToEngine();
                updateActiveBlockStatusLabel();
            });

    connect(settings_widget_, &SettingsWidget::hybridSynthsAutoDumpChanged,
            this, [this](bool enabled) {
                setHybridSynthsAutoDump(enabled, true);
            });
    connect(settings_widget_, &SettingsWidget::hybridSynthsAutoRestoreChanged,
            this, [this](bool enabled) {
                setHybridSynthsAutoRestore(enabled, true);
            });

    connect(track_timeline_, &TrackTimelineWidget::metronomeModeChanged,
            this, [this](int mode) {
                setMetronomeMode(static_cast<MetronomeMode>(mode), true);
            });
    connect(block_studio_, &BlockStudioWidget::metronomeModeChanged,
            this, [this](int mode) {
                setMetronomeMode(static_cast<MetronomeMode>(mode), true);
            });
    connect(settings_widget_, &SettingsWidget::metronomeVolumeChanged,
            this, [this](int pct) {
                setMetronomeVolumePercent(pct, true);
            });
    connect(settings_widget_, &SettingsWidget::countInBarsChanged,
            this, [this](int bars) {
                setCountInBars(bars, true);
            });
    connect(track_timeline_, &TrackTimelineWidget::liveRecordArmedChanged,
            this, [this](bool) { syncLiveRecordingToEngine(); });
    connect(block_studio_, &BlockStudioWidget::liveRecordArmedChanged,
            this, [this](bool) { syncLiveRecordingToEngine(); });

    connect(track_timeline_, &TrackTimelineWidget::trackMuteToggled,
            this, [this](int ch, bool muted) { engine_.setChannelMute(static_cast<uint8_t>(ch), muted); });
    connect(track_timeline_, &TrackTimelineWidget::trackMixImmediateRequested,
            this, [this](uint8_t ch, uint8_t cc_num, uint8_t value) {
                engine_.enqueueImmediateMidi(MidiMessage::cc(ch, cc_num, value));
            });
    connect(track_timeline_, &TrackTimelineWidget::trackSoloToggled,
            this, [this](int ch, bool soloed) { engine_.setChannelSolo(static_cast<uint8_t>(ch), soloed); });
    connect(track_timeline_, &TrackTimelineWidget::songStructureChanged,
            this, &MainWindow::onSongModified);
    connect(track_timeline_, &TrackTimelineWidget::seekRequested,
            this, [this](Tick tick) { seekToPosition(tick); });
    connect(track_timeline_, &TrackTimelineWidget::viewportChanged,
            this, [this](Tick st, Tick end, Tick total) {
                if (song_overview_ && !track_timeline_->isGlobalAutoVisible()) {
                    song_overview_->setViewportRange(st, end, total);
                }
            });
    if (song_overview_) {
        connect(song_overview_, &SongOverviewWidget::seekRequested,
                this, [this](Tick raw_tick) {
                    const Tick step = std::max<Tick>(
                        1, track_timeline_ ? track_timeline_->snapGridTicks() : (4 * kPPQ));
                    Tick snapped = track_timeline_
                                       ? track_timeline_->snapPositionTick(raw_tick)
                                       : raw_tick;
                    const Tick total_len = song_.totalLengthTicks();
                    if (total_len > 0 && snapped >= total_len) {
                        snapped = ((std::max<Tick>(1, total_len) - 1) / step) * step;
                    }
                    seekToPosition(snapped);
                });
    }
    connect(track_timeline_, &TrackTimelineWidget::loopRangeChanged,
            this, [this](bool en, Tick st, Tick end) {
                if (!auditioning_block_) {
                    engine_.setLoopRange(en, st, end);
                }
                if (song_overview_) {
                    song_overview_->refreshFromSong();
                }
                if (track_timeline_) {
                    track_timeline_->notifyViewportChanged();
                }
            });
    connect(track_timeline_, &TrackTimelineWidget::selectedTrackChanged,
            this, [this](int ch) {
                engine_.setRecordMonitorChannel(ch);
                updateActiveBlockStatusLabel();
            });
    connect(track_timeline_, &TrackTimelineWidget::clipSelected,
            this, [this](uint64_t, int, const QString&) { updateActiveBlockStatusLabel(); });
    connect(track_timeline_, &TrackTimelineWidget::previewNoteRequested,
            this, &MainWindow::onPreviewNote);
    connect(track_timeline_, &TrackTimelineWidget::openBlockStudioRequested,
            this, &MainWindow::openBlockStudio);
    connect(track_timeline_, &TrackTimelineWidget::openPianoRollRequested,
            this, &MainWindow::openPianoRollForClip);
    connect(track_timeline_, &TrackTimelineWidget::openTrackerRequested,
            this, &MainWindow::openTrackerForClip);

    // Populate Blocks workspace Transport buttons (mirrors Tracks transport actions)
    if (auto* bslot = block_studio_->transportSlotLayout()) {
        QWidget* bparent = block_studio_->transportBarWidget()
                               ? block_studio_->transportBarWidget()
                               : static_cast<QWidget*>(block_studio_);
        auto addBlockTransportBtn = [bslot, bparent](QAction* act) {
            auto* btn = new QToolButton(bparent);
            btn->setDefaultAction(act);
            btn->setAutoRaise(true);
            btn->setIconSize(QSize(18, 18));
            btn->setToolButtonStyle(Qt::ToolButtonIconOnly);
            if (act && !act->toolTip().isEmpty()) {
                btn->setToolTip(act->toolTip());
            }
            bslot->addWidget(btn);
        };
        addBlockTransportBtn(rewind_action_);
        addBlockTransportBtn(backward_action_);
        addBlockTransportBtn(play_pause_action_);
        addBlockTransportBtn(forward_action_);
        addBlockTransportBtn(panic_action_);
    }

    connect(block_studio_, &BlockStudioWidget::statusMessageRequested,
            this, [this](const QString& msg, int ms) { showTransientStatusMessage(msg, ms); });
    connect(block_studio_, &BlockStudioWidget::programChangeRequested,
            this, &MainWindow::onProgramChangeRequested);
    connect(block_studio_, &BlockStudioWidget::previewNoteRequested,
            this, &MainWindow::onPreviewNote);
    connect(block_studio_, &BlockStudioWidget::selectedBlockChanged,
            this, [this](const QString& bid) {
                if (isBlocksWorkspaceActive()) {
                    const MidiBlock* blk = bid.isEmpty() ? nullptr : song_.findBlock(bid.toStdString());
                    if (blk) {
                        engine_.setRecordMonitorChannel(static_cast<int>(blk->default_channel & 0x0F));
                    }
                }
                if (auditioning_block_) {
                    if (!bid.isEmpty() && bid != audition_block_id_ &&
                        song_.findBlock(bid.toStdString())) {
                        audition_block_id_ = bid;
                        block_position_tick_ = 0;
                        scheduleBlockAuditionRecompile(bid, true);
                        engine_.setPosition(0);
                        if (block_studio_) {
                            block_studio_->setPlayheadTick(0);
                        }
                    }
                } else {
                    block_position_tick_ = 0;
                    if (block_studio_ && isBlocksWorkspaceActive()) {
                        block_studio_->setPlayheadTick(0);
                    }
                }
                updateActiveBlockStatusLabel();
            });
    connect(block_studio_, &BlockStudioWidget::auditionLoopChanged,
            this, [this](bool looping) {
                if (auditioning_block_ && !audition_block_id_.isEmpty() &&
                    song_.findBlock(audition_block_id_.toStdString())) {
                    async_compiler_.applyWithOrderGuard([this, looping] {
                        engine_.setSequence(song_.compileBlockAuditionSequence(
                            audition_block_id_.toStdString(), looping));
                    });
                }
            });
    connect(block_studio_, &BlockStudioWidget::auditionBlockRequested,
            this, &MainWindow::onBlockAuditionRequested);
    connect(block_studio_, &BlockStudioWidget::blockPoolChanged,
            this, [this] {
                track_timeline_->refreshAll();
                if (!auditioning_block_) {
                    recompileSongToEngine();
                }
                updateActiveBlockStatusLabel();
            });
    connect(block_studio_, &BlockStudioWidget::blockRenamed,
            this, &MainWindow::onBlockRenamed);
    connect(block_studio_, &BlockStudioWidget::blockDeleted,
            this, &MainWindow::onBlockDeleted);

    showMdiSubWindow(settings_subwindow_);
    showMdiSubWindow(block_studio_subwindow_);
    showMdiSubWindow(timeline_subwindow_);
    last_active_subwindow_ = timeline_subwindow_;
    engine_.setRecordMonitorChannel(track_timeline_->selectedTrack());
}

QDoubleSpinBox* MainWindow::tooltipDelaySpin() const noexcept {
    return settings_widget_ ? settings_widget_->tooltipDelaySpin() : nullptr;
}

void MainWindow::showFocusSpotlight() {
    if (!spotlight_overlay_ || destroying_) {
        return;
    }
    if (mdi_area_ && mdi_area_->activeSubWindow() == settings_subwindow_) {
        hideFocusSpotlight();
        return;
    }
    QWidget* target_w = nullptr;
    QString label;
    if (isBlocksWorkspaceActive() && block_studio_) {
        target_w = block_studio_->activeFocusTargetWidget();
        label = block_studio_->activeFocusPaneLabel();
    } else if (track_timeline_) {
        target_w = track_timeline_->activeFocusTargetWidget();
        label = track_timeline_->activeFocusPaneLabel();
    }
    if (!target_w || !target_w->isVisible() || target_w->width() <= 0 || target_w->height() <= 0) {
        hideFocusSpotlight();
        return;
    }
    if (!isFocusSpotlightVisible()) {
        spotlight_origin_blocks_ = isBlocksWorkspaceActive();
        if (spotlight_origin_blocks_ && block_studio_) {
            spotlight_origin_pane_ = static_cast<int>(block_studio_->currentFocusPane());
            spotlight_origin_valid_ = true;
        } else if (track_timeline_) {
            spotlight_origin_pane_ = static_cast<int>(track_timeline_->currentFocusPane());
            spotlight_origin_valid_ = true;
        } else {
            spotlight_origin_valid_ = false;
        }
    }
    const QPoint top_left = target_w->mapTo(this, QPoint(0, 0));
    const QRect target_rect(top_left, target_w->size());
    spotlight_overlay_->setGeometry(rect());
    spotlight_overlay_->setSpotlight(target_rect, label);
    spotlight_overlay_->show();
    spotlight_overlay_->raise();
}

void MainWindow::hideFocusSpotlight() {
    spotlight_origin_valid_ = false;
    if (spotlight_overlay_ && spotlight_overlay_->isVisible()) {
        spotlight_overlay_->hide();
    }
}

void MainWindow::cancelFocusSpotlight() {
    if (spotlight_origin_valid_) {
        if (spotlight_origin_blocks_ && block_studio_) {
            block_studio_->focusPane(
                static_cast<BlockStudioWidget::FocusPane>(spotlight_origin_pane_));
        } else if (!spotlight_origin_blocks_ && track_timeline_) {
            track_timeline_->focusPane(
                static_cast<TrackTimelineWidget::FocusPane>(spotlight_origin_pane_));
        }
    }
    hideFocusSpotlight();
}

bool MainWindow::isFocusSpotlightVisible() const noexcept {
    return spotlight_overlay_ && spotlight_overlay_->isVisible();
}

QString MainWindow::focusSpotlightLabel() const {
    return spotlight_overlay_ ? spotlight_overlay_->label() : QString();
}

void MainWindow::openSettings() {
    if (!settings_subwindow_) {
        return;
    }
    if (settings_widget_) {
        settings_widget_->syncFromWidgets();
    }
    showMdiSubWindow(settings_subwindow_);
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event && event->type() == QEvent::WindowStateChange && !destroying_) {
        QTimer::singleShot(0, this, [this] {
            if (destroying_) {
                return;
            }
            if (isMaximized()) {
                if (QScreen* scr = screen()) {
                    const QRect avail = scr->availableGeometry();
                    if (avail.isValid() && (minimumWidth() > avail.width() || minimumHeight() > avail.height())) {
                        setMinimumSize(std::min(minimumWidth(), avail.width()),
                                       std::min(minimumHeight(), avail.height()));
                    }
                }
            }
            if (track_timeline_) {
                track_timeline_->syncLayoutAfterResize();
            }
            if (block_studio_ && block_studio_->pianoRoll()) {
                block_studio_->pianoRoll()->updateCanvasGeometry();
            }
            if (song_overview_) {
                song_overview_->refreshFromSong();
            }
        });
    }
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    if (spotlight_overlay_ && spotlight_overlay_->isVisible()) {
        spotlight_overlay_->setGeometry(rect());
        showFocusSpotlight();
    }
    if (!destroying_) {
        QTimer::singleShot(0, this, [this] {
            if (destroying_) {
                return;
            }
            if (track_timeline_) {
                track_timeline_->syncLayoutAfterResize();
            }
            if (block_studio_ && block_studio_->pianoRoll()) {
                block_studio_->pianoRoll()->updateCanvasGeometry();
            }
            if (song_overview_) {
                song_overview_->refreshFromSong();
            }
        });
    }
}

void MainWindow::openTrackTimeline() {
    if (timeline_subwindow_) {
        showMdiSubWindow(timeline_subwindow_);
        track_timeline_->refreshBlocksDrawer();
        track_timeline_->focusPane(track_timeline_->currentFocusPane());
    }
}

void MainWindow::openBlockStudio(const QString& block_id) {
    if (!block_studio_subwindow_) {
        return;
    }
    showMdiSubWindow(block_studio_subwindow_);
    block_studio_->refreshAll();
    if (!block_id.isEmpty() && song_.findBlock(block_id.toStdString())) {
        block_studio_->selectBlock(block_id);
        block_studio_->focusEditor();
    } else {
        block_studio_->focusPane(block_studio_->currentFocusPane());
    }
}

bool MainWindow::isBlocksWorkspaceActive() const noexcept {
    if (mdi_area_ && mdi_area_->activeSubWindow() == block_studio_subwindow_) {
        return true;
    }
    return block_studio_ && block_studio_->isVisible() &&
           (!track_timeline_ || !track_timeline_->isVisible());
}

void MainWindow::toggleWorkspaceTab() {
    if (mdi_area_ && mdi_area_->activeSubWindow() == settings_subwindow_) {
        openTrackTimeline();
        return;
    }
    if (isBlocksWorkspaceActive()) {
        openTrackTimeline();
    } else {
        openBlockStudio(QString());
    }
}

bool MainWindow::focusWorkspacePaneBySlot(int slot) {
    if (QApplication::activeModalWidget() != nullptr ||
        QApplication::activePopupWidget() != nullptr) {
        return false;
    }
    if (isBlocksWorkspaceActive()) {
        if (!block_studio_) {
            return false;
        }
        switch (slot) {
            case 1: block_studio_->focusPane(BlockStudioWidget::FocusPane::FxRack); return true;
            case 2: return false;
            case 3: block_studio_->focusPane(BlockStudioWidget::FocusPane::PianoRoll); return true;
            case 4: block_studio_->focusPane(BlockStudioWidget::FocusPane::Tracker); return true;
            case 5: block_studio_->focusPane(BlockStudioWidget::FocusPane::Events); return true;
            case 6: block_studio_->focusPane(BlockStudioWidget::FocusPane::BlockPool); return true;
            default: return false;
        }
    }
    if (!track_timeline_) {
        return false;
    }
    switch (slot) {
        case 1: track_timeline_->focusPane(TrackTimelineWidget::FocusPane::TrackTable); return true;
        case 2: track_timeline_->focusPane(TrackTimelineWidget::FocusPane::ClipTimeline); return true;
        case 3: track_timeline_->focusPane(TrackTimelineWidget::FocusPane::MelodyPianoRoll); return true;
        case 4: track_timeline_->focusPane(TrackTimelineWidget::FocusPane::MelodyTracker); return true;
        case 5: track_timeline_->focusPane(TrackTimelineWidget::FocusPane::MelodyEvents); return true;
        case 6: track_timeline_->focusPane(TrackTimelineWidget::FocusPane::ClipLibrary); return true;
        default: return false;
    }
}

void MainWindow::openPianoRollForSelected() {
    openPianoRollForClip(track_timeline_->selectedClipId(), track_timeline_->selectedBlockId());
}

void MainWindow::openTrackerForSelected() {
    openTrackerForClip(track_timeline_->selectedClipId(), track_timeline_->selectedBlockId());
}

void MainWindow::showMdiSubWindow(QMdiSubWindow* sub) {
    if (!sub) {
        return;
    }
    if (QWidget* w = sub->widget()) {
        w->show();
    }
    if (sub->isMinimized()) {
        sub->showNormal();
    } else {
        sub->show();
    }
    sub->raise();
    mdi_area_->setActiveSubWindow(sub);
}

void MainWindow::openPianoRollForClip(uint64_t, const QString& block_id) {
    if (block_id.isEmpty() || !song_.findBlock(block_id.toStdString())) {
        return;
    }

    if (!piano_roll_subwindow_) {
        piano_roll_ = new PianoRollWidget(
            song_, undo_stack_,
            [this](const QString& bid) { onBlockEditedUnified(bid); },
            this);
        piano_roll_->setAttribute(Qt::WA_DeleteOnClose, false);
        connect(piano_roll_, &PianoRollWidget::previewNoteRequested,
                this, &MainWindow::onPreviewNote);
        piano_roll_subwindow_ = mdi_area_->addSubWindow(piano_roll_);
        piano_roll_subwindow_->setAttribute(Qt::WA_DeleteOnClose, false);
        piano_roll_subwindow_->resize(820, 440);
        connect(piano_roll_, &PianoRollWidget::maximizeToggled,
                this, [this](bool maximized) {
                    if (!piano_roll_subwindow_) return;
                    if (mdi_area_->viewMode() == QMdiArea::SubWindowView) {
                        if (maximized) {
                            piano_roll_subwindow_->showMaximized();
                        } else {
                            piano_roll_subwindow_->showNormal();
                        }
                    }
                });
    }

    piano_roll_subwindow_->setWindowTitle(
        QStringLiteral("Piano Roll — %1").arg(block_id));
    showMdiSubWindow(piano_roll_subwindow_);
    piano_roll_->setContext(block_id, -1, -1);
}

void MainWindow::openTrackerForClip(uint64_t, const QString& block_id) {
    if (block_id.isEmpty() || !song_.findBlock(block_id.toStdString())) {
        return;
    }

    if (!tracker_subwindow_) {
        tracker_editor_ = new TrackerEditorWidget(
            song_, undo_stack_,
            [this](const QString& bid) { onBlockEditedUnified(bid); },
            this);
        tracker_editor_->setAttribute(Qt::WA_DeleteOnClose, false);
        connect(tracker_editor_, &TrackerEditorWidget::previewNoteRequested,
                this, &MainWindow::onPreviewNote);
        tracker_subwindow_ = mdi_area_->addSubWindow(tracker_editor_);
        tracker_subwindow_->setAttribute(Qt::WA_DeleteOnClose, false);
        tracker_subwindow_->resize(520, 460);
    }

    tracker_subwindow_->setWindowTitle(
        QStringLiteral("Tracker Editor — %1").arg(block_id));
    showMdiSubWindow(tracker_subwindow_);
    tracker_editor_->setBlock(block_id);
}

void MainWindow::onBlockEditedUnified(const QString& block_id) {
    track_timeline_->refreshBlocksDrawer();
    track_timeline_->refreshMelodyEditor();
    if (piano_roll_ && piano_roll_->blockId() == block_id) {
        piano_roll_->refreshFromBlock();
    }
    if (tracker_editor_ && tracker_editor_->blockId() == block_id) {
        tracker_editor_->refreshFromBlock();
    }
    if (block_studio_) {
        block_studio_->refreshFromBlock(block_id);
        if (isBlocksWorkspaceActive() && block_id == block_studio_->selectedBlockId()) {
            if (const MidiBlock* blk = song_.findBlock(block_id.toStdString())) {
                engine_.setRecordMonitorChannel(static_cast<int>(blk->default_channel & 0x0F));
            }
        }
    }
    if (auditioning_block_ && audition_block_id_ == block_id) {
        engine_.setBpm(song_.bpm);
        engine_.setSongKeyScale(song_.root_key, song_.scale);
        scheduleBlockAuditionRecompile(block_id, false);
    } else {
        recompileSongToEngine(false);
    }
    if (song_overview_) {
        song_overview_->refreshFromSong();
    }
    if (track_timeline_) {
        track_timeline_->notifyViewportChanged();
    }
    updateActiveBlockStatusLabel();
}

void MainWindow::flushPendingRecompile() {
    if (recompile_debounce_timer_ && recompile_debounce_timer_->isActive() &&
        recompile_trailing_pending_) {
        recompile_debounce_timer_->stop();
        recompile_trailing_pending_ = false;
        const bool was_aud = recompile_trailing_audition_;
        const QString aud_id = recompile_trailing_audition_id_;
        async_compiler_.applyWithOrderGuard([this, was_aud, aud_id] {
            if (was_aud && !aud_id.isEmpty() && song_.findBlock(aud_id.toStdString())) {
                const bool looping = block_studio_ ? block_studio_->isAuditionLoopEnabled() : true;
                engine_.setSequence(song_.compileBlockAuditionSequence(aud_id.toStdString(), looping));
            } else {
                engine_.setSequence(song_.compileToSequence(true));
            }
        });
        return;
    }
    async_compiler_.waitIdle();
}

void MainWindow::onRecompileDebounceTimeout() {
    if (!recompile_trailing_pending_) {
        return;
    }
    recompile_trailing_pending_ = false;
    if (recompile_trailing_audition_ && !recompile_trailing_audition_id_.isEmpty() &&
        song_.findBlock(recompile_trailing_audition_id_.toStdString())) {
        const bool looping = block_studio_ ? block_studio_->isAuditionLoopEnabled() : true;
        async_compiler_.submitBlockAudition(song_, recompile_trailing_audition_id_.toStdString(), looping);
    } else {
        async_compiler_.submitSong(song_, true);
    }
}

void MainWindow::scheduleBlockAuditionRecompile(const QString& block_id, bool immediate) {
    if (block_id.isEmpty() || !song_.findBlock(block_id.toStdString())) {
        return;
    }
    const bool looping = block_studio_ ? block_studio_->isAuditionLoopEnabled() : true;
    if (immediate || !recompile_debounce_timer_) {
        if (recompile_debounce_timer_) {
            recompile_debounce_timer_->stop();
        }
        recompile_trailing_pending_ = false;
        async_compiler_.applyWithOrderGuard([this, block_id, looping] {
            engine_.setSequence(song_.compileBlockAuditionSequence(block_id.toStdString(), looping));
        });
        return;
    }
    if (!recompile_debounce_timer_->isActive()) {
        recompile_trailing_pending_ = false;
        async_compiler_.submitBlockAudition(song_, block_id.toStdString(), looping);
        recompile_debounce_timer_->start(currentRecompileDebounceMs());
    } else {
        recompile_trailing_pending_ = true;
        recompile_trailing_audition_ = true;
        recompile_trailing_audition_id_ = block_id;
        recompile_debounce_timer_->start(currentRecompileDebounceMs());
    }
}

void MainWindow::recompileSongToEngine(bool immediate) {
    engine_.setBpm(song_.bpm);
    engine_.setSongKeyScale(song_.root_key, song_.scale);
    engine_.setLoopRange(song_.loop_range_enabled, song_.loop_start_tick, song_.loop_end_tick);
    syncMuteSoloToEngine();
    if (immediate || !recompile_debounce_timer_) {
        if (recompile_debounce_timer_) {
            recompile_debounce_timer_->stop();
        }
        recompile_trailing_pending_ = false;
        async_compiler_.applyWithOrderGuard([this] {
            engine_.setSequence(song_.compileToSequence(true));
        });
        return;
    }
    if (!recompile_debounce_timer_->isActive()) {
        recompile_trailing_pending_ = false;
        async_compiler_.submitSong(song_, true);
        recompile_debounce_timer_->start(currentRecompileDebounceMs());
    } else {
        recompile_trailing_pending_ = true;
        recompile_trailing_audition_ = false;
        recompile_trailing_audition_id_.clear();
        recompile_debounce_timer_->start(currentRecompileDebounceMs());
    }
}

void MainWindow::syncMuteSoloToEngine() {
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        engine_.setChannelMute(ch, song_.tracks[ch].mute);
        engine_.setChannelSolo(ch, song_.tracks[ch].solo);
    }
}

Tick MainWindow::computeEditorPlayheadTick(const QString& block_id, Tick song_tick) const noexcept {
    if (block_id.isEmpty() || song_tick < 0) {
        return -1;
    }
    const std::string bid = block_id.toStdString();
    const MidiBlock* blk = song_.findBlock(bid);
    if (!blk || blk->length_ticks <= 0) {
        return -1;
    }
    const Tick nat = blk->length_ticks;

    auto localForClip = [&](const TrackClip& c) -> Tick {
        const Tick eff = (c.length_ticks > 0) ? c.length_ticks : nat;
        if (song_tick >= c.start_tick && song_tick < c.start_tick + eff) {
            return (song_tick - c.start_tick) % nat;
        }
        return -1;
    };

    if (track_timeline_) {
        if (const auto* sel = song_.findClip(track_timeline_->selectedClipId())) {
            if (sel->block_id == bid) {
                const Tick local = localForClip(*sel);
                if (local >= 0) return local;
            }
        }
    }
    for (const auto& c : song_.clips) {
        if (c.block_id == bid) {
            const Tick local = localForClip(c);
            if (local >= 0) return local;
        }
    }
    return -1;
}

void MainWindow::saveMidiPortSettings() {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    saveMidiPortSettings(settings);
}

void MainWindow::restoreMidiPortSettings() {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    restoreMidiPortSettings(settings);
}

void MainWindow::saveMidiPortSettings(QSettings& settings) {
    if (!backend_.isOpen()) {
        return;
    }
    backend_.refreshConnectionsFromAlsa();

    QStringList out_clients;
    QStringList out_ports;
    const auto avail_outs = backend_.listOutputDestinations();
    for (const auto& [cid, pid] : backend_.connectedOutputs()) {
        for (const auto& info : avail_outs) {
            if (info.client_id == cid && info.port_id == pid) {
                out_clients.append(QString::fromStdString(info.client_name));
                out_ports.append(QString::fromStdString(info.port_name));
                break;
            }
        }
    }

    QStringList in_clients;
    QStringList in_ports;
    const auto avail_ins = backend_.listInputSources();
    for (const auto& [cid, pid] : backend_.connectedInputs()) {
        for (const auto& info : avail_ins) {
            if (info.client_id == cid && info.port_id == pid) {
                in_clients.append(QString::fromStdString(info.client_name));
                in_ports.append(QString::fromStdString(info.port_name));
                break;
            }
        }
    }

    settings.setValue(QStringLiteral("alsa/saved"), true);
    settings.setValue(QStringLiteral("alsa/last_out_clients"), out_clients);
    settings.setValue(QStringLiteral("alsa/last_out_ports"), out_ports);
    settings.setValue(QStringLiteral("alsa/last_in_clients"), in_clients);
    settings.setValue(QStringLiteral("alsa/last_in_ports"), in_ports);
    settings.sync();
}

void MainWindow::restoreMidiPortSettings(QSettings& settings) {
    if (!backend_.isOpen()) {
        return;
    }
    const bool has_saved = settings.value(QStringLiteral("alsa/saved"), false).toBool();
    const QStringList out_clients = settings.value(QStringLiteral("alsa/last_out_clients")).toStringList();
    const QStringList out_ports = settings.value(QStringLiteral("alsa/last_out_ports")).toStringList();
    const QStringList in_clients = settings.value(QStringLiteral("alsa/last_in_clients")).toStringList();
    const QStringList in_ports = settings.value(QStringLiteral("alsa/last_in_ports")).toStringList();

    bool connected_any_out = false;
    const auto avail_outs = backend_.listOutputDestinations();
    const int out_count = std::min(out_clients.size(), out_ports.size());
    for (int i = 0; i < out_count; ++i) {
        AlsaPortInfo matched;
        if (AlsaMidiBackend::findPortByName(avail_outs,
                                            out_clients[i].toStdString(),
                                            out_ports[i].toStdString(),
                                            matched)) {
            if (backend_.connectOutputTo(matched.client_id, matched.port_id)) {
                connected_any_out = true;
            }
        }
    }

    if (!connected_any_out && (!has_saved || !out_clients.isEmpty())) {
        backend_.connectDefaultOutput(kDefaultSynthClientName, kDefaultSynthPortName);
    }

    const auto avail_ins = backend_.listInputSources();
    const int in_count = std::min(in_clients.size(), in_ports.size());
    for (int i = 0; i < in_count; ++i) {
        AlsaPortInfo matched;
        if (AlsaMidiBackend::findPortByName(avail_ins,
                                            in_clients[i].toStdString(),
                                            in_ports[i].toStdString(),
                                            matched)) {
            backend_.connectInputFrom(matched.client_id, matched.port_id);
        }
    }
}

void MainWindow::setMetronomeMode(MetronomeMode mode, bool persist) {
    if (mode != MetronomeMode::Off &&
        mode != MetronomeMode::Audio &&
        mode != MetronomeMode::MidiCh10HiHat) {
        mode = MetronomeMode::Audio;
    }
    metronome_mode_ = mode;
    engine_.setMetronomeMode(mode);
    if (track_timeline_) {
        track_timeline_->setMetronomeMode(static_cast<int>(mode));
    }
    if (block_studio_) {
        block_studio_->setMetronomeMode(static_cast<int>(mode));
    }
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveMetronomeSettings(settings);
    }
}

void MainWindow::setMetronomeVolumePercent(int pct, bool persist) {
    const int clamped = std::clamp(pct, 0, 100);
    metronome_volume_pct_ = clamped;
    engine_.setMetronomeVolumePercent(clamped);
    if (settings_widget_) {
        settings_widget_->setMetronomeVolumePercent(clamped);
    }
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveMetronomeSettings(settings);
    }
}

void MainWindow::setCountInBars(int bars, bool persist) {
    const int clamped = std::clamp(bars, 0, 2);
    count_in_bars_ = clamped;
    engine_.setCountInBars(clamped);
    if (settings_widget_) {
        settings_widget_->setCountInBars(clamped);
    }
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveMetronomeSettings(settings);
    }
}

void MainWindow::saveMetronomeSettings(QSettings& settings) const {
    QString mode_str = QStringLiteral("audio");
    if (metronome_mode_ == MetronomeMode::Off) {
        mode_str = QStringLiteral("off");
    } else if (metronome_mode_ == MetronomeMode::MidiCh10HiHat) {
        mode_str = QStringLiteral("ch10_hh");
    }
    settings.setValue(QStringLiteral("audio/metronome_mode"), mode_str);
    settings.setValue(QStringLiteral("audio/metronome_volume_pct"), metronome_volume_pct_);
    settings.setValue(QStringLiteral("audio/count_in_bars"), count_in_bars_);
    settings.sync();
}

void MainWindow::loadMetronomeSettings(QSettings& settings) {
    MetronomeMode mode = MetronomeMode::Audio;
    const QVariant raw_mode = settings.value(QStringLiteral("audio/metronome_mode"));
    if (raw_mode.isValid()) {
        const QString s = raw_mode.toString().trimmed().toLower();
        if (s == QStringLiteral("off") || s == QStringLiteral("0")) {
            mode = MetronomeMode::Off;
        } else if (s == QStringLiteral("ch10_hh") || s == QStringLiteral("2")) {
            mode = MetronomeMode::MidiCh10HiHat;
        } else {
            mode = MetronomeMode::Audio;
        }
    }
    const int vol = settings.value(QStringLiteral("audio/metronome_volume_pct"),
                                   SequencerEngine::kDefaultMetronomeVolumePct).toInt();
    const int ci_bars = settings.value(QStringLiteral("audio/count_in_bars"),
                                       SequencerEngine::kDefaultCountInBars).toInt();
    setMetronomeMode(mode, false);
    setMetronomeVolumePercent(vol, false);
    setCountInBars(ci_bars, false);
}

void MainWindow::setSendMidiClock(bool enabled, bool persist) {
    engine_.setSendMidiClock(enabled);
    if (send_clock_action_) {
        QSignalBlocker block(send_clock_action_);
        send_clock_action_->setChecked(enabled);
    }
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveMidiClockSettings(settings);
    }
}

void MainWindow::saveMidiClockSettings(QSettings& settings) const {
    settings.setValue(QStringLiteral("midi/send_midi_clock"), engine_.sendMidiClock());
    settings.sync();
}

void MainWindow::loadMidiClockSettings(QSettings& settings) {
    const bool enabled = settings.value(QStringLiteral("midi/send_midi_clock"), false).toBool();
    setSendMidiClock(enabled, false);
}

void MainWindow::setHybridSynthsAutoDump(bool enabled, bool persist) {
    hs_auto_dump_on_save_ = enabled;
    if (settings_widget_) {
        settings_widget_->setHybridSynthsAutoDump(enabled);
    }
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveHybridSynthsSettings(settings);
    }
}

void MainWindow::setHybridSynthsAutoRestore(bool enabled, bool persist) {
    hs_auto_restore_on_open_ = enabled;
    if (settings_widget_) {
        settings_widget_->setHybridSynthsAutoRestore(enabled);
    }
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveHybridSynthsSettings(settings);
    }
}

void MainWindow::saveHybridSynthsSettings(QSettings& settings) const {
    settings.setValue(QStringLiteral("hybridsynths/auto_dump_on_save"), hs_auto_dump_on_save_);
    settings.setValue(QStringLiteral("hybridsynths/auto_restore_on_open"), hs_auto_restore_on_open_);
    settings.sync();
}

void MainWindow::loadHybridSynthsSettings(QSettings& settings) {
    const bool auto_dump =
        settings.value(QStringLiteral("hybridsynths/auto_dump_on_save"), true).toBool();
    const bool auto_restore =
        settings.value(QStringLiteral("hybridsynths/auto_restore_on_open"), true).toBool();
    setHybridSynthsAutoDump(auto_dump, false);
    setHybridSynthsAutoRestore(auto_restore, false);
}

void MainWindow::syncLiveRecordingToEngine() {
    bool armed = false;
    if (isBlocksWorkspaceActive()) {
        armed = block_studio_ && block_studio_->isLiveRecordArmed();
    } else if (mdi_area_ && mdi_area_->activeSubWindow() == timeline_subwindow_) {
        armed = track_timeline_ && track_timeline_->isLiveRecordArmed();
    }
    engine_.setLiveRecordingActive(armed);
}

void MainWindow::updateAlsaStatusMessage() {
    if (!backend_.isOpen()) {
        return;
    }
    backend_.refreshConnectionsFromAlsa();

    QString in_suffix;
    const auto connected_in = backend_.connectedInputs();
    if (!connected_in.empty()) {
        const auto ins = backend_.listInputSources();
        QStringList in_labels;
        for (const auto& [cid, pid] : connected_in) {
            QString label = QStringLiteral("%1:%2").arg(cid).arg(pid);
            for (const auto& info : ins) {
                if (info.client_id == cid && info.port_id == pid) {
                    label = QStringLiteral("%1 / %2 (%3)")
                                .arg(QString::fromStdString(info.client_name))
                                .arg(QString::fromStdString(info.port_name))
                                .arg(QString::fromStdString(info.address()));
                    break;
                }
            }
            in_labels.append(label);
        }
        in_suffix = QStringLiteral(" | In <- %1").arg(in_labels.join(QStringLiteral(", ")));
    }

    const auto connected = backend_.connectedOutputs();
    if (!connected.empty()) {
        const auto outs = backend_.listOutputDestinations();
        QStringList labels;
        for (const auto& [cid, pid] : connected) {
            QString label = QStringLiteral("%1:%2").arg(cid).arg(pid);
            for (const auto& info : outs) {
                if (info.client_id == cid && info.port_id == pid) {
                    label = QStringLiteral("%1 / %2 (%3)")
                                .arg(QString::fromStdString(info.client_name))
                                .arg(QString::fromStdString(info.port_name))
                                .arg(QString::fromStdString(info.address()));
                    break;
                }
            }
            labels.append(label);
        }
        if (alsa_ports_btn_) {
            const QString txt = QStringLiteral("Configure ALSA MIDI In / Out ports\nALSA Client %1 | Out -> %2%3")
                                    .arg(backend_.clientId())
                                    .arg(labels.join(QStringLiteral(", ")))
                                    .arg(in_suffix);
            alsa_ports_btn_->setToolTip(txt);
        }
    } else {
        if (alsa_ports_btn_) {
            const QString txt = QStringLiteral("Configure ALSA MIDI In / Out ports\nALSA Client %1 | Out: (none)%2")
                                    .arg(backend_.clientId())
                                    .arg(in_suffix);
            alsa_ports_btn_->setToolTip(txt);
        }
    }
}

void MainWindow::showTransientStatusMessage(const QString& message, int timeout_ms, bool highlight_warn) {
    if (destroying_ || !active_block_status_label_) {
        return;
    }
    transient_status_active_ = true;
    active_block_status_label_->setText(message);
    active_block_status_label_->setToolTip(message);
    active_block_status_label_->setStyleSheet(
        highlight_warn
            ? QStringLiteral("font-weight: bold; color: #b45309; padding: 0 4px;")
            : QStringLiteral("font-weight: bold; color: #1d4ed8; padding: 0 4px;"));
    if (transient_status_timer_) {
        if (timeout_ms > 0) {
            transient_status_timer_->start(timeout_ms);
        } else {
            transient_status_timer_->stop();
        }
    }
}

void MainWindow::clearTransientStatusMessage() {
    if (transient_status_timer_) {
        transient_status_timer_->stop();
    }
    transient_status_active_ = false;
    if (destroying_ || !active_block_status_label_) {
        return;
    }
    active_block_status_label_->setStyleSheet(QStringLiteral("font-weight: bold; padding: 0 4px;"));
    active_block_status_label_->setText(cached_block_status_text_);
    active_block_status_label_->setToolTip(cached_block_status_tooltip_);
}

void MainWindow::updateActiveBlockStatusLabel() {
    if (destroying_ || !active_block_status_label_) {
        return;
    }
    QString bid;
    QMdiSubWindow* active_sub = mdi_area_ ? mdi_area_->activeSubWindow() : nullptr;
    if (active_sub == block_studio_subwindow_ && block_studio_) {
        bid = block_studio_->selectedBlockId();
    } else if (active_sub == piano_roll_subwindow_ && piano_roll_) {
        bid = piano_roll_->blockId();
    } else if (active_sub == tracker_subwindow_ && tracker_editor_) {
        bid = tracker_editor_->blockId();
    } else if (track_timeline_) {
        bid = track_timeline_->selectedBlockId();
    }

    const MidiBlock* blk = !bid.isEmpty() ? song_.findBlock(bid.toStdString()) : nullptr;
    if (!blk) {
        const QString none_text = QStringLiteral("Block: (none)");
        const bool block_changed = (none_text != cached_block_status_text_);
        cached_block_status_text_ = none_text;
        cached_block_status_tooltip_.clear();
        if (transient_status_active_ && block_changed && !last_ui_counting_in_ && !isSendingSysEx()) {
            clearTransientStatusMessage();
            return;
        }
        if (!transient_status_active_) {
            active_block_status_label_->setText(cached_block_status_text_);
            active_block_status_label_->setToolTip(cached_block_status_tooltip_);
        }
        return;
    }

    const int disp_id = song_.displayIdForBlock(blk->id);
    const int lpb = std::clamp<int>(blk->lpb(), 1, 16);
    const int rows = (blk->length_ticks > 0) ? static_cast<int>((blk->length_ticks * lpb) / kPPQ) : 0;
    const QString id_prefix = (disp_id > 0) ? QStringLiteral("#%1  ").arg(disp_id) : QString();
    const QString text = QStringLiteral("%1%2 — %3  (%4 notes%5, LPB %6, %7 rows)")
                             .arg(id_prefix)
                             .arg(QString::fromStdString(blk->id))
                             .arg(QString::fromStdString(blk->name))
                             .arg(blk->notes().size())
                             .arg(blk->processors().empty() ? QString() : QStringLiteral(" +Alg"))
                             .arg(lpb)
                             .arg(rows);
    const bool block_changed = (text != cached_block_status_text_);
    cached_block_status_text_ = text;
    cached_block_status_tooltip_ = text;
    if (transient_status_active_ && block_changed && !last_ui_counting_in_ && !isSendingSysEx()) {
        clearTransientStatusMessage();
        return;
    }
    if (!transient_status_active_) {
        active_block_status_label_->setText(text);
        active_block_status_label_->setToolTip(text);
    }
}

void MainWindow::updateTransportPlayIcon(bool playing) {
    last_ui_playing_ = playing;
    if (play_pause_action_) {
        play_pause_action_->setIcon(playing ? pause_icon_ : play_icon_);
        play_pause_action_->setToolTip(playing ? QStringLiteral("Pause (Space)")
                                               : QStringLiteral("Play (Space)"));
    }
}

void MainWindow::syncPositionToViews(Tick display_tick) {
    const Tick safe_tick = std::max<Tick>(0, display_tick);
    if (position_edit_ && !position_edit_->hasFocus()) {
        position_edit_->setText(QString::fromStdString(formatBarBeatTick(safe_tick)));
    }
    if (song_overview_) {
        song_overview_->setPlayheadTick(safe_tick);
    }

    const Tick song_tick = !auditioning_block_ ? safe_tick : -1;
    if (track_timeline_) {
        track_timeline_->updateLiveTelemetry(engine_.activeChannelMask(), song_tick);
    }

    if (block_studio_) {
        Tick bs_tick = -1;
        if (auditioning_block_ && !audition_block_id_.isEmpty()) {
            if (const auto* blk = song_.findBlock(audition_block_id_.toStdString())) {
                bs_tick = (blk->length_ticks > 0) ? (safe_tick % blk->length_ticks) : safe_tick;
            }
        } else if (isBlocksWorkspaceActive()) {
            bs_tick = block_position_tick_;
        }
        block_studio_->setPlayheadTick(bs_tick);
    }

    if (piano_roll_) {
        piano_roll_->setPlayheadTick(
            song_tick >= 0 ? computeEditorPlayheadTick(piano_roll_->blockId(), song_tick) : -1);
    }

    if (tracker_editor_) {
        tracker_editor_->setPlayheadTick(
            song_tick >= 0 ? computeEditorPlayheadTick(tracker_editor_->blockId(), song_tick) : -1);
    }
}

void MainWindow::seekToPosition(Tick tick) {
    Tick target = std::max<Tick>(0, tick);
    Tick seek_limit = song_.totalLengthTicks();
    for (const auto& m : song_.markers) {
        seek_limit = std::max<Tick>(seek_limit, m.tick + 1);
    }
    if (seek_limit > 0 && target >= seek_limit) {
        target = seek_limit - 1;
    }
    ui_position_tick_ = target;
    last_synced_tick_ = -1;
    engine_.setPosition(target);
    syncPositionToViews(target);
}

void MainWindow::togglePlayPause() {
    onTogglePlay();
}

void MainWindow::rewindToStart() {
    onRewindToStart();
}

Tick MainWindow::blockStepTicks() const {
    if (!block_studio_) {
        return kPPQ;
    }
    const MidiBlock* blk = song_.findBlock(block_studio_->selectedBlockId().toStdString());
    return (blk && blk->length_ticks > 4 * kPPQ) ? (4 * kPPQ) : kPPQ;
}

void MainWindow::seekBlockPosition(Tick tick) {
    if (!block_studio_) {
        return;
    }
    const MidiBlock* blk = song_.findBlock(block_studio_->selectedBlockId().toStdString());
    if (!blk || blk->length_ticks <= 0) {
        block_position_tick_ = 0;
        block_studio_->setPlayheadTick(-1);
        return;
    }
    const Tick max_tick = std::max<Tick>(0, blk->length_ticks - 1);
    const Tick target = std::clamp<Tick>(tick, 0, max_tick);
    block_position_tick_ = target;
    if (auditioning_block_) {
        engine_.setPosition(target);
    }
    block_studio_->setPlayheadTick(target);
    block_studio_->moveEditorCursorToTick(target);
}

void MainWindow::startBlockPlayback() {
    if (isSendingSysEx() || isHybridSynthsRestoring()) {
        const QString msg = isHybridSynthsRestoring()
                                ? QStringLiteral("Restoring HybridSynths state — playback paused until ready (press Panic to cancel).")
                                : QStringLiteral("Restoring synth SysEx — playback paused until ready (press Panic to cancel).");
        showTransientStatusMessage(msg, 2500, true);
        updateTransportPlayIcon(false);
        return;
    }
    if (track_timeline_) {
        track_timeline_->finalizeActiveLiveRecording();
    }
    if (block_studio_) {
        block_studio_->finalizeActiveLiveRecording();
    }
    if (!block_studio_) {
        return;
    }
    const QString bid = block_studio_->selectedBlockId();
    const MidiBlock* blk = bid.isEmpty() ? nullptr : song_.findBlock(bid.toStdString());
    if (!blk) {
        return;
    }
    const Tick blk_len = std::max<Tick>(kPPQ, blk->length_ticks);
    if (block_position_tick_ < 0 || block_position_tick_ >= blk_len) {
        block_position_tick_ = 0;
    }
    auditioning_block_ = true;
    audition_block_id_ = bid;
    engine_.setLoopRange(false, 0, 0);
    engine_.setBpm(song_.bpm);
    engine_.setSongKeyScale(song_.root_key, song_.scale);
    scheduleBlockAuditionRecompile(bid, true);
    engine_.setPosition(block_position_tick_);
    syncLiveRecordingToEngine();
    engine_.play();
    block_studio_->setAuditionActive(true);
    updateTransportPlayIcon(true);
    block_studio_->setPlayheadTick(block_position_tick_);
}

void MainWindow::onRewindToStart() {
    if (isBlocksWorkspaceActive()) {
        seekBlockPosition(0);
    } else {
        seekToPosition(0);
    }
}

void MainWindow::stepBackward() {
    onStepBackward();
}

void MainWindow::stepForward() {
    onStepForward();
}

void MainWindow::stepBackwardBars(int bars) {
    const Tick kBarTicks = 4 * kPPQ;
    const Tick delta = static_cast<Tick>(std::max(1, bars)) * kBarTicks;
    if (isBlocksWorkspaceActive()) {
        const Tick cur = auditioning_block_ && engine_.isPlaying()
                             ? engine_.currentTick()
                             : block_position_tick_;
        seekBlockPosition(std::max<Tick>(0, cur - delta));
        return;
    }
    const Tick cur = engine_.isPlaying() ? engine_.currentTick() : ui_position_tick_;
    seekToPosition(std::max<Tick>(0, cur - delta));
}

void MainWindow::stepForwardBars(int bars) {
    const Tick kBarTicks = 4 * kPPQ;
    const Tick delta = static_cast<Tick>(std::max(1, bars)) * kBarTicks;
    if (isBlocksWorkspaceActive()) {
        const Tick cur = auditioning_block_ && engine_.isPlaying()
                             ? engine_.currentTick()
                             : block_position_tick_;
        seekBlockPosition(cur + delta);
        return;
    }
    const Tick cur = engine_.isPlaying() ? engine_.currentTick() : ui_position_tick_;
    Tick target = cur + delta;
    const Tick total_len = song_.totalLengthTicks();
    if (total_len > 0 && target >= total_len) {
        const Tick last_bar_start = ((std::max<Tick>(1, total_len) - 1) / kBarTicks) * kBarTicks;
        target = (cur < last_bar_start) ? last_bar_start : (total_len - 1);
    }
    seekToPosition(target);
}

void MainWindow::onStepBackward4Bars() {
    stepBackwardBars(4);
}

void MainWindow::onStepForward4Bars() {
    stepForwardBars(4);
}

bool MainWindow::parsePositionText(const QString& text, Tick& out_tick, int beats_per_bar) {
    if (beats_per_bar <= 0) {
        return false;
    }
    QString s = text.trimmed();
    if (s.startsWith(QStringLiteral("pos:"), Qt::CaseInsensitive)) {
        s = s.mid(4).trimmed();
    }
    if (s.isEmpty()) {
        return false;
    }

    const QStringList parts = s.split(QLatin1Char(':'), Qt::KeepEmptyParts);
    if (parts.size() < 1 || parts.size() > 3) {
        return false;
    }

    auto parseNonNegInt = [](const QString& part, bool allow_empty, int64_t& value) -> bool {
        const QString p = part.trimmed();
        if (p.isEmpty()) {
            if (!allow_empty) {
                return false;
            }
            value = 0;
            return true;
        }
        for (const QChar ch : p) {
            if (!ch.isDigit()) {
                return false;
            }
        }
        bool ok = false;
        const qlonglong parsed = p.toLongLong(&ok);
        if (!ok || parsed < 0) {
            return false;
        }
        value = static_cast<int64_t>(parsed);
        return true;
    };

    int64_t bar = 1;
    int64_t beat = 0;
    int64_t sub_tick = 0;
    if (!parseNonNegInt(parts[0], false, bar)) {
        return false;
    }
    if (parts.size() >= 2 && !parseNonNegInt(parts[1], true, beat)) {
        return false;
    }
    if (parts.size() >= 3 && !parseNonNegInt(parts[2], true, sub_tick)) {
        return false;
    }

    const int64_t bar_idx = std::max<int64_t>(1, bar) - 1;
    const int64_t beat_idx = (parts.size() >= 2 && beat > 1)
                                 ? std::clamp<int64_t>(beat - 1, 0, beats_per_bar - 1)
                                 : 0;
    const int64_t tick_in_beat = (parts.size() >= 3)
                                     ? std::clamp<int64_t>(sub_tick, 0, kPPQ - 1)
                                     : 0;
    out_tick = (bar_idx * beats_per_bar + beat_idx) * kPPQ + tick_in_beat;
    return true;
}

bool MainWindow::isLoopEditorWidget(QWidget* w) const noexcept {
    if (!w || !track_timeline_) {
        return false;
    }
    auto matchesSpin = [w](QSpinBox* spin) {
        if (!spin) return false;
        return w == spin || spin->isAncestorOf(w);
    };
    return matchesSpin(track_timeline_->loopStartSpin()) ||
           matchesSpin(track_timeline_->loopEndSpin());
}

QMdiSubWindow* MainWindow::subWindowForWidget(QWidget* w) const noexcept {
    if (w) {
        auto owns = [w](QMdiSubWindow* sub) {
            return sub && (w == sub || sub->isAncestorOf(w));
        };
        if (owns(block_studio_subwindow_)) return block_studio_subwindow_;
        if (owns(timeline_subwindow_)) return timeline_subwindow_;
        if (owns(settings_subwindow_)) return settings_subwindow_;
        if (owns(piano_roll_subwindow_)) return piano_roll_subwindow_;
        if (owns(tracker_subwindow_)) return tracker_subwindow_;
    }
    return mdi_area_ ? mdi_area_->activeSubWindow() : nullptr;
}

void MainWindow::onAppFocusChanged(QWidget* old_w, QWidget* now_w) {
    if (suppress_focus_tracking_) {
        return;
    }
    if (now_w && now_w != position_edit_ && mdi_area_ && mdi_area_->isAncestorOf(now_w) &&
        !isLoopEditorWidget(now_w)) {
        last_workspace_focus_widget_ = now_w;
        last_workspace_subwindow_ = subWindowForWidget(now_w);
    }
    const bool entering_pos = (position_edit_ && now_w == position_edit_);
    const bool entering_loop = isLoopEditorWidget(now_w);
    if ((entering_pos || entering_loop) && !pos_return_focus_widget_) {
        if (old_w && old_w != position_edit_ && !isLoopEditorWidget(old_w) &&
            mdi_area_ && mdi_area_->isAncestorOf(old_w)) {
            pos_return_focus_widget_ = old_w;
            pos_return_subwindow_ = subWindowForWidget(old_w);
        } else if (last_workspace_focus_widget_) {
            pos_return_focus_widget_ = last_workspace_focus_widget_;
            pos_return_subwindow_ = last_workspace_subwindow_;
        }
    }
}

void MainWindow::onFocusLoopStartEdit() {
    if (track_timeline_) {
        focusLoopSpinBox(track_timeline_->loopStartSpin());
    }
}

void MainWindow::onFocusLoopEndEdit() {
    if (track_timeline_) {
        focusLoopSpinBox(track_timeline_->loopEndSpin());
    }
}

bool MainWindow::handleContextualZoom(int delta, bool persist) {
    QWidget* fw = QApplication::focusWidget();
    auto inside = [fw](QWidget* container) {
        return fw && container && (fw == container || container->isAncestorOf(fw));
    };

    if (track_timeline_) {
        if (auto* ga = track_timeline_->globalAutoWidget(); inside(ga)) {
            ga->stepZoom(delta);
            return true;
        }
        if (auto* ov = track_timeline_->songOverview(); inside(ov)) {
            if (track_timeline_->isGlobalAutoVisible() && track_timeline_->globalAutoWidget()) {
                track_timeline_->globalAutoWidget()->stepZoom(delta);
            } else if (delta == 0) {
                track_timeline_->resetZoom(persist);
            } else {
                track_timeline_->stepZoom(delta, persist);
            }
            return true;
        }
        if (auto* pr = track_timeline_->melodyPianoRoll(); inside(pr)) {
            if (delta == 0) pr->resetZoom(persist);
            else pr->stepZoom(delta, persist);
            return true;
        }
        if (auto* trk = track_timeline_->melodyTrackerEditor(); inside(trk)) {
            if (delta == 0) trk->resetFontSize(persist);
            else trk->setFontSizePx(trk->fontSizePx() + delta, persist);
            return true;
        }
        if (auto* evt = track_timeline_->melodyEventList(); inside(evt)) {
            if (delta == 0) evt->resetFontSize(persist);
            else evt->setFontSizePx(evt->fontSizePx() + delta, persist);
            return true;
        }
        if (inside(track_timeline_->drawerPanelWidget())) {
            if (delta == 0) track_timeline_->setDrawerFontSizePx(TrackTimelineWidget::kDefaultDrawerFontPx, persist);
            else track_timeline_->setDrawerFontSizePx(track_timeline_->drawerFontSizePx() + delta, persist);
            return true;
        }
        if (inside(track_timeline_->trackTableWidget())) {
            if (delta == 0) track_timeline_->resetTrackTableFontSize(persist);
            else track_timeline_->setTrackTableFontSizePx(track_timeline_->trackTableFontSizePx() + delta, persist);
            return true;
        }
        if (inside(track_timeline_->timelineScrollArea())) {
            if (delta == 0) track_timeline_->resetZoom(persist);
            else track_timeline_->stepZoom(delta, persist);
            return true;
        }
    }

    if (block_studio_) {
        if (inside(block_studio_->poolPaneWidget())) {
            if (delta == 0) block_studio_->resetPoolFontSize(persist);
            else block_studio_->setPoolFontSizePx(block_studio_->poolFontSizePx() + delta, persist);
            return true;
        }
        if (inside(block_studio_->fxPaneWidget())) {
            if (delta == 0) block_studio_->resetFxFontSize(persist);
            else block_studio_->setFxFontSizePx(block_studio_->fxFontSizePx() + delta, persist);
            return true;
        }
        if (auto* pr = block_studio_->pianoRoll(); inside(pr)) {
            if (delta == 0) pr->resetZoom(persist);
            else pr->stepZoom(delta, persist);
            return true;
        }
        if (auto* trk = block_studio_->trackerEditor(); inside(trk)) {
            if (delta == 0) trk->resetFontSize(persist);
            else trk->setFontSizePx(trk->fontSizePx() + delta, persist);
            return true;
        }
        if (auto* evt = block_studio_->eventList(); inside(evt)) {
            if (delta == 0) evt->resetFontSize(persist);
            else evt->setFontSizePx(evt->fontSizePx() + delta, persist);
            return true;
        }
    }

    if (piano_roll_ && inside(piano_roll_)) {
        if (delta == 0) piano_roll_->resetZoom(persist);
        else piano_roll_->stepZoom(delta, persist);
        return true;
    }
    if (tracker_editor_ && inside(tracker_editor_)) {
        if (delta == 0) tracker_editor_->resetFontSize(persist);
        else tracker_editor_->setFontSizePx(tracker_editor_->fontSizePx() + delta, persist);
        return true;
    }
    return false;
}

void MainWindow::focusLoopSpinBox(QSpinBox* spin) {
    if (!spin) {
        return;
    }
    QWidget* fw = QApplication::focusWidget();
    if (fw && fw != position_edit_ && !isLoopEditorWidget(fw)) {
        if (qobject_cast<QLineEdit*>(fw) ||
            qobject_cast<QAbstractSpinBox*>(fw) ||
            qobject_cast<QTextEdit*>(fw) ||
            qobject_cast<QPlainTextEdit*>(fw)) {
            return;
        }
        if (mdi_area_ && mdi_area_->isAncestorOf(fw)) {
            pos_return_focus_widget_ = fw;
            pos_return_subwindow_ = subWindowForWidget(fw);
            last_workspace_focus_widget_ = fw;
            last_workspace_subwindow_ = pos_return_subwindow_;
        }
    }
    if (!pos_return_focus_widget_ && last_workspace_focus_widget_) {
        pos_return_focus_widget_ = last_workspace_focus_widget_;
        pos_return_subwindow_ = last_workspace_subwindow_;
    }
    suppress_focus_tracking_ = true;
    if (!spin->isVisible() && timeline_subwindow_) {
        showMdiSubWindow(timeline_subwindow_);
    }
    active_loop_spin_ = spin;
    spin->setFocus(Qt::ShortcutFocusReason);
    spin->selectAll();
    suppress_focus_tracking_ = false;
}

void MainWindow::focusPositionEdit() {
    onFocusPositionEdit();
}

void MainWindow::onFocusPositionEdit() {
    if (!position_edit_) {
        return;
    }
    QWidget* fw = QApplication::focusWidget();
    if (fw && fw != position_edit_) {
        if (qobject_cast<QLineEdit*>(fw) ||
            qobject_cast<QAbstractSpinBox*>(fw) ||
            qobject_cast<QTextEdit*>(fw) ||
            qobject_cast<QPlainTextEdit*>(fw)) {
            return;
        }
        if (mdi_area_ && mdi_area_->isAncestorOf(fw)) {
            pos_return_focus_widget_ = fw;
            pos_return_subwindow_ = subWindowForWidget(fw);
            last_workspace_focus_widget_ = fw;
            last_workspace_subwindow_ = pos_return_subwindow_;
        }
    }
    if (!pos_return_focus_widget_ && last_workspace_focus_widget_) {
        pos_return_focus_widget_ = last_workspace_focus_widget_;
        pos_return_subwindow_ = last_workspace_subwindow_;
    }
    suppress_focus_tracking_ = true;
    if (!position_edit_->isVisible() && timeline_subwindow_) {
        showMdiSubWindow(timeline_subwindow_);
    }
    position_edit_->setFocus(Qt::ShortcutFocusReason);
    position_edit_->selectAll();
    suppress_focus_tracking_ = false;
}

void MainWindow::onPositionEditCommitted() {
    if (!position_edit_) {
        return;
    }
    Tick target = 0;
    if (parsePositionText(position_edit_->text(), target)) {
        seekToPosition(target);
        const Tick actual_tick = ui_position_tick_;
        QMdiSubWindow* target_sub = pos_return_subwindow_
                                        ? pos_return_subwindow_.data()
                                        : last_workspace_subwindow_.data();

        if (track_timeline_) {
            track_timeline_->moveSelectionCursorToSongTick(actual_tick);
        }
        if (target_sub == block_studio_subwindow_ && block_studio_) {
            block_studio_->moveEditorCursorToTick(actual_tick);
        }
        if (target_sub == piano_roll_subwindow_ && piano_roll_) {
            Tick local = computeEditorPlayheadTick(piano_roll_->blockId(), actual_tick);
            if (local < 0) {
                if (const auto* blk = song_.findBlock(piano_roll_->blockId().toStdString());
                    blk && blk->length_ticks > 0) {
                    local = actual_tick % blk->length_ticks;
                }
            }
            if (local >= 0) {
                piano_roll_->setKeyboardCursor(local, piano_roll_->cursorPitch());
            }
        }
        if (target_sub == tracker_subwindow_ && tracker_editor_) {
            Tick local = computeEditorPlayheadTick(tracker_editor_->blockId(), actual_tick);
            if (local < 0) {
                if (const auto* blk = song_.findBlock(tracker_editor_->blockId().toStdString());
                    blk && blk->length_ticks > 0) {
                    local = actual_tick % blk->length_ticks;
                }
            }
            if (local >= 0) {
                tracker_editor_->setCursorFromTick(local);
            }
        }
    }
    restoreFocusAfterPositionEdit();
}

void MainWindow::restoreFocusAfterPositionEdit() {
    if (!position_edit_) {
        return;
    }
    pos_select_all_on_release_ = false;
    loop_select_all_on_release_ = false;
    active_loop_spin_.clear();
    QPointer<QWidget> target_w = pos_return_focus_widget_
                                     ? pos_return_focus_widget_
                                     : last_workspace_focus_widget_;
    QPointer<QMdiSubWindow> target_sub = pos_return_subwindow_
                                             ? pos_return_subwindow_
                                             : last_workspace_subwindow_;
    pos_return_focus_widget_.clear();
    pos_return_subwindow_.clear();

    position_edit_->clearFocus();
    if (track_timeline_) {
        if (auto* ls = track_timeline_->loopStartSpin()) ls->clearFocus();
        if (auto* le = track_timeline_->loopEndSpin()) le->clearFocus();
    }
    position_edit_->setText(QString::fromStdString(formatBarBeatTick(std::max<Tick>(0, ui_position_tick_))));

    if (mdi_area_ && target_sub && mdi_area_->activeSubWindow() != target_sub) {
        showMdiSubWindow(target_sub);
    }
    if (target_w && target_w->isVisible()) {
        target_w->setFocus(Qt::OtherFocusReason);
    }
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (destroying_) {
        return false;
    }
    if (event->type() == QEvent::WindowDeactivate ||
        event->type() == QEvent::ApplicationDeactivate) {
        hideFocusSpotlight();
        return false;
    }
    if (spotlight_overlay_ && spotlight_overlay_->isVisible() &&
        QApplication::activeModalWidget() != nullptr) {
        hideFocusSpotlight();
    }
    // Hold-to-peek Focus Spotlight on Tab (Tracks & Blocks only); block Tab/Ctrl+Tab/Shift+Tab cycling
    if (event->type() == QEvent::ShortcutOverride ||
        event->type() == QEvent::KeyPress ||
        event->type() == QEvent::KeyRelease) {
        auto* ke = static_cast<QKeyEvent*>(event);
        const auto mods = ke->modifiers();
        const bool is_tab_key = (ke->key() == Qt::Key_Tab || ke->key() == Qt::Key_Backtab);
        const bool is_slash_key =
            (ke->key() == Qt::Key_Slash &&
             !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::KeypadModifier)));
        if (is_tab_key || (is_slash_key && event->type() != QEvent::KeyRelease)) {
            if (is_tab_key && event->type() == QEvent::KeyRelease) {
                if (isFocusSpotlightVisible()) {
                    if (!ke->isAutoRepeat()) {
                        hideFocusSpotlight();
                    }
                    ke->accept();
                    return true;
                }
            } else {
                auto* ww = qobject_cast<QWidget*>(watched);
                const bool inside_win = ww && (ww == this || isAncestorOf(ww));
                const bool no_modal =
                    QApplication::activeModalWidget() == nullptr &&
                    QApplication::activePopupWidget() == nullptr;
                const auto nav_mods = mods &
                                      (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
                // Global Ctrl+Tab toggles Tracks / Blocks (matches Ctrl+`; intercepts QMdiArea NextChild)
                if (is_tab_key && inside_win && no_modal && ke->key() == Qt::Key_Tab &&
                    nav_mods == Qt::ControlModifier) {
                    if (event->type() == QEvent::ShortcutOverride) {
                        ke->accept();
                        return true;
                    }
                    if (!ke->isAutoRepeat()) {
                        hideFocusSpotlight();
                        toggleWorkspaceTab();
                    }
                    ke->accept();
                    return true;
                }
                const bool on_settings = mdi_area_ && mdi_area_->activeSubWindow() == settings_subwindow_;
                QWidget* fw = QApplication::focusWidget();
                const bool in_text =
                    qobject_cast<QLineEdit*>(fw) != nullptr ||
                    qobject_cast<QAbstractSpinBox*>(fw) != nullptr ||
                    qobject_cast<QTextEdit*>(fw) != nullptr ||
                    qobject_cast<QPlainTextEdit*>(fw) != nullptr;
                const bool in_inline_editor =
                    fw != nullptr &&
                    ((track_timeline_ && track_timeline_->trackTable() &&
                      track_timeline_->trackTable()->viewport() &&
                      track_timeline_->trackTable()->viewport()->isAncestorOf(fw)) ||
                     (track_timeline_ && track_timeline_->melodyEventList() &&
                      track_timeline_->melodyEventList()->tableWidget() &&
                      track_timeline_->melodyEventList()->tableWidget()->viewport() &&
                      track_timeline_->melodyEventList()->tableWidget()->viewport()->isAncestorOf(fw)) ||
                     (block_studio_ && block_studio_->eventList() &&
                      block_studio_->eventList()->tableWidget() &&
                      block_studio_->eventList()->tableWidget()->viewport() &&
                      block_studio_->eventList()->tableWidget()->viewport()->isAncestorOf(fw)));
                const bool eligible =
                    inside_win && !on_settings && !in_text && !in_inline_editor && no_modal;
                if (is_slash_key) {
                    if (eligible && !isBlocksWorkspaceActive() && !isFocusSpotlightVisible() &&
                        track_timeline_ != nullptr) {
                        if (event->type() == QEvent::ShortcutOverride) {
                            ke->accept();
                            return true;
                        }
                        if (!ke->isAutoRepeat()) {
                            track_timeline_->focusMarkerSearchCombo();
                        }
                        ke->accept();
                        return true;
                    }
                } else if (eligible) {
                    const bool plain_tab = (ke->key() == Qt::Key_Tab && nav_mods == Qt::NoModifier);
                    const bool blocked_tab_combo = (ke->key() == Qt::Key_Backtab);
                    if (plain_tab) {
                        if (event->type() == QEvent::ShortcutOverride) {
                            ke->accept();
                            return true;
                        }
                        if (!ke->isAutoRepeat()) {
                            showFocusSpotlight();
                        }
                        ke->accept();
                        return true;
                    }
                    if (blocked_tab_combo) {
                        ke->accept();
                        return true;
                    }
                }
            }
        }
        // Spatial arrow-key / WASD pane navigation & Esc cancel while Focus Spotlight is active
        if (isFocusSpotlightVisible() &&
            (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
            if (ke->key() == Qt::Key_Escape) {
                if (event->type() == QEvent::KeyPress) {
                    cancelFocusSpotlight();
                }
                ke->accept();
                return true;
            }
            if (!(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
                const bool keypad = (mods & Qt::KeypadModifier) != 0;
                int dx = 0;
                int dy = 0;
                if (ke->key() == Qt::Key_Left || ke->key() == Qt::Key_A ||
                    (keypad && ke->key() == Qt::Key_4)) {
                    dx = -1;
                } else if (ke->key() == Qt::Key_Right || ke->key() == Qt::Key_D ||
                           (keypad && ke->key() == Qt::Key_6)) {
                    dx = 1;
                } else if (ke->key() == Qt::Key_Up || ke->key() == Qt::Key_W ||
                           (keypad && ke->key() == Qt::Key_8)) {
                    dy = -1;
                } else if (ke->key() == Qt::Key_Down || ke->key() == Qt::Key_S ||
                           (keypad && ke->key() == Qt::Key_2)) {
                    dy = 1;
                }
                if (dx != 0 || dy != 0) {
                    if (event->type() == QEvent::KeyPress) {
                        bool moved = false;
                        if (isBlocksWorkspaceActive() && block_studio_) {
                            moved = block_studio_->navigateFocusSpatial(dx, dy);
                        } else if (track_timeline_) {
                            moved = track_timeline_->navigateFocusSpatial(dx, dy);
                        }
                        if (moved) {
                            showFocusSpotlight();
                        }
                    }
                    ke->accept();
                    return true;
                }
            }
        }
    }
    if (watched == position_prefix_label_ && event->type() == QEvent::MouseButtonPress) {
        onFocusPositionEdit();
        return true;
    }
    if (watched == position_edit_) {
        if (event->type() == QEvent::FocusIn) {
            auto* fe = static_cast<QFocusEvent*>(event);
            if (fe->reason() == Qt::MouseFocusReason) {
                pos_select_all_on_release_ = true;
            } else {
                position_edit_->selectAll();
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            if (pos_select_all_on_release_) {
                pos_select_all_on_release_ = false;
                position_edit_->selectAll();
            }
        } else if (event->type() == QEvent::FocusOut) {
            pos_select_all_on_release_ = false;
            position_edit_->setText(
                QString::fromStdString(formatBarBeatTick(std::max<Tick>(0, ui_position_tick_))));
        } else if (event->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(event);
            if (ke->key() == Qt::Key_Escape) {
                restoreFocusAfterPositionEdit();
                return true;
            }
        }
    }
    if (track_timeline_) {
        auto handleLoopSpinEvent = [this, watched, event](QSpinBox* spin) -> bool {
            if (!spin) return false;
            auto* inner = spin->findChild<QLineEdit*>();
            if (watched != spin && watched != inner) return false;

            if (event->type() == QEvent::FocusIn) {
                active_loop_spin_ = spin;
                auto* fe = static_cast<QFocusEvent*>(event);
                if (fe->reason() == Qt::MouseFocusReason) {
                    loop_select_all_on_release_ = true;
                } else {
                    spin->selectAll();
                }
            } else if (event->type() == QEvent::MouseButtonRelease) {
                if (loop_select_all_on_release_) {
                    loop_select_all_on_release_ = false;
                    spin->selectAll();
                }
            } else if (event->type() == QEvent::KeyPress) {
                auto* ke = static_cast<QKeyEvent*>(event);
                if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
                    spin->interpretText();
                    restoreFocusAfterPositionEdit();
                    return true;
                }
                if (ke->key() == Qt::Key_Escape) {
                    track_timeline_->revertLoopRangeControls();
                    restoreFocusAfterPositionEdit();
                    return true;
                }
            }
            return false;
        };
        if (handleLoopSpinEvent(track_timeline_->loopStartSpin()) ||
            handleLoopSpinEvent(track_timeline_->loopEndSpin())) {
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::onStepBackward() {
    if (isBlocksWorkspaceActive()) {
        const Tick step = std::max<Tick>(1, blockStepTicks());
        const Tick cur = auditioning_block_ && engine_.isPlaying()
                             ? engine_.currentTick()
                             : block_position_tick_;
        Tick target = 0;
        if (cur > 0) {
            target = (cur % step == 0) ? std::max<Tick>(0, cur - step) : ((cur / step) * step);
        }
        seekBlockPosition(target);
        return;
    }
    const Tick step = std::max<Tick>(1, track_timeline_ ? track_timeline_->snapGridTicks() : (4 * kPPQ));
    const Tick cur = engine_.isPlaying() ? engine_.currentTick() : ui_position_tick_;
    Tick target = 0;
    if (cur > 0) {
        target = (cur % step == 0) ? std::max<Tick>(0, cur - step) : ((cur / step) * step);
    }
    seekToPosition(target);
}

void MainWindow::onStepForward() {
    if (isBlocksWorkspaceActive()) {
        const Tick step = std::max<Tick>(1, blockStepTicks());
        const Tick cur = auditioning_block_ && engine_.isPlaying()
                             ? engine_.currentTick()
                             : block_position_tick_;
        const Tick target = ((cur / step) + 1) * step;
        seekBlockPosition(target);
        return;
    }
    const Tick step = std::max<Tick>(1, track_timeline_ ? track_timeline_->snapGridTicks() : (4 * kPPQ));
    const Tick cur = engine_.isPlaying() ? engine_.currentTick() : ui_position_tick_;
    Tick target = ((cur / step) + 1) * step;
    const Tick total_len = song_.totalLengthTicks();
    if (total_len > 0) {
        const Tick max_aligned = ((std::max<Tick>(1, total_len) - 1) / step) * step;
        target = std::min<Tick>(target, max_aligned);
    }
    seekToPosition(target);
}

void MainWindow::onPlay() {
    if (isSendingSysEx() || isHybridSynthsRestoring()) {
        const QString msg = isHybridSynthsRestoring()
                                ? QStringLiteral("Restoring HybridSynths state — playback paused until ready (press Panic to cancel).")
                                : QStringLiteral("Restoring synth SysEx — playback paused until ready (press Panic to cancel).");
        showTransientStatusMessage(msg, 2500, true);
        updateTransportPlayIcon(false);
        return;
    }
    if (block_studio_) {
        block_studio_->finalizeActiveLiveRecording();
    }
    if (auditioning_block_) {
        auditioning_block_ = false;
        audition_block_id_.clear();
        if (block_studio_) {
            block_studio_->setAuditionActive(false);
        }
        recompileSongToEngine(true);
        engine_.setPosition(ui_position_tick_);
    } else {
        flushPendingRecompile();
    }
    syncLiveRecordingToEngine();
    engine_.play();
    updateTransportPlayIcon(true);
}

void MainWindow::onStop() {
    if (track_timeline_) {
        track_timeline_->finalizeActiveLiveRecording();
    }
    if (block_studio_) {
        block_studio_->finalizeActiveLiveRecording();
    }
    if (auditioning_block_) {
        Tick cur = engine_.currentTick();
        if (const auto* blk = song_.findBlock(audition_block_id_.toStdString());
            blk && blk->length_ticks > 0) {
            cur = std::clamp<Tick>(cur, 0, blk->length_ticks - 1);
        } else {
            cur = 0;
        }
        block_position_tick_ = cur;
        auditioning_block_ = false;
        audition_block_id_.clear();
        engine_.stop();
        if (block_studio_) {
            block_studio_->setAuditionActive(false);
            block_studio_->setPlayheadTick(block_position_tick_);
        }
        recompileSongToEngine(true);
        engine_.setPosition(ui_position_tick_);
        updateTransportPlayIcon(false);
        return;
    }
    ui_position_tick_ = engine_.currentTick();
    last_synced_tick_ = -1;
    engine_.stop();
    updateTransportPlayIcon(false);
    syncPositionToViews(ui_position_tick_);
}

void MainWindow::onTogglePlay() {
    if (engine_.isPlaying()) {
        onStop();
    } else if (isBlocksWorkspaceActive()) {
        startBlockPlayback();
    } else {
        onPlay();
    }
}

void MainWindow::onPanic() {
    const bool cancelled_sysex = isSendingSysEx();
    if (cancelled_sysex) {
        cancelSysExSend();
    }
    const bool cancelled_hs = isHybridSynthsRestoring();
    if (cancelled_hs) {
        cancelHybridSynthsRestore();
    }
    if (track_timeline_) {
        track_timeline_->finalizeActiveLiveRecording();
    }
    if (block_studio_) {
        block_studio_->finalizeActiveLiveRecording();
    }
    if (auditioning_block_) {
        auditioning_block_ = false;
        audition_block_id_.clear();
        if (block_studio_) {
            block_studio_->setAuditionActive(false);
        }
    }
    engine_.panic();
    updateTransportPlayIcon(false);
    if (cancelled_hs) {
        showTransientStatusMessage(
            QStringLiteral("Cancelled HybridSynths restore and sent Panic."), 3000, true);
    } else if (cancelled_sysex) {
        showTransientStatusMessage(
            QStringLiteral("Cancelled SysEx restore and sent Panic."), 3000, true);
    }
}

void MainWindow::onBpmChanged(double bpm) {
    if (syncing_ui_) {
        return;
    }
    song_.bpm = bpm;
    engine_.setBpm(bpm);
}

void MainWindow::onKeyScaleChanged() {
    if (syncing_ui_) {
        return;
    }
    song_.root_key = static_cast<uint8_t>(key_combo_->currentIndex());
    song_.scale = static_cast<ScaleType>(scale_combo_->currentData().toInt());
    recompileSongToEngine();
    if (track_timeline_) {
        track_timeline_->refreshMelodyEditor();
    }
    if (piano_roll_) {
        piano_roll_->refreshFromBlock();
    }
    if (block_studio_) {
        block_studio_->refreshFromBlock(block_studio_->selectedBlockId());
    }
}

void MainWindow::onOpenMidiPorts() {
    MidiPortsDialog dlg(
        backend_, this,
        [this](std::function<void(bool ok, const QString& status)> cb) {
            connectHybridSynthsInteractive(std::move(cb));
        });
    dlg.exec();
    if (dlg.wasModified()) {
        saveMidiPortSettings();
    }
    updateAlsaStatusMessage();
}

bool MainWindow::connectHybridSynthsExclusiveByPort(const QString& alsa_port,
                                                    QString* matched_desc) {
    if (!backend_.isOpen()) {
        return false;
    }
    int c = -1;
    int p = -1;
    if (!alsa_port.isEmpty() && alsa_port != QStringLiteral("--") &&
        AlsaMidiBackend::parsePortAddress(alsa_port.toStdString(), c, p)) {
        std::string err;
        if (backend_.connectOutputExclusive(c, p, &err)) {
            if (matched_desc) {
                *matched_desc = QStringLiteral("%1 / %2 (%3)")
                                    .arg(QString::fromLatin1(kDefaultSynthClientName))
                                    .arg(QString::fromLatin1(kDefaultSynthPortName))
                                    .arg(alsa_port);
            }
            return true;
        }
    }
    AlsaPortInfo matched;
    if (backend_.connectDefaultOutputExclusive(kDefaultSynthClientName, kDefaultSynthPortName, &matched)) {
        if (matched_desc) {
            *matched_desc = QStringLiteral("%1 / %2 (%3)")
                                .arg(QString::fromStdString(matched.client_name))
                                .arg(QString::fromStdString(matched.port_name))
                                .arg(QString::fromStdString(matched.address()));
        }
        return true;
    }
    return false;
}

void MainWindow::connectHybridSynthsInteractive(
    std::function<void(bool ok, const QString& status)> cb) {
    if (!hs_client_) {
        if (cb) cb(false, QStringLiteral("HybridSynths IPC client unavailable."));
        return;
    }
    showTransientStatusMessage(QStringLiteral("Checking HybridSynths..."), 0);
    auto finishConnect = [this, cb](bool ok, const QString& port, const QString& err_msg) {
        if (!ok) {
            showTransientStatusMessage(err_msg, 5000, true);
            if (cb) cb(false, err_msg);
            return;
        }
        QString desc;
        if (connectHybridSynthsExclusiveByPort(port, &desc)) {
            saveMidiPortSettings();
            updateAlsaStatusMessage();
            const QString msg = QStringLiteral("Exclusively connected MIDI Out -> %1.").arg(desc);
            showTransientStatusMessage(msg, 4000);
            if (cb) cb(true, msg);
            return;
        }
        const QString msg = QStringLiteral(
            "HybridSynths is running, but ALSA port '%1 / %2' was not found yet.")
                                .arg(QString::fromLatin1(kDefaultSynthClientName))
                                .arg(QString::fromLatin1(kDefaultSynthPortName));
        showTransientStatusMessage(msg, 5000, true);
        if (cb) cb(false, msg);
    };

    auto ensureAndConnect = [this, finishConnect]() {
        showTransientStatusMessage(QStringLiteral("Waiting for HybridSynths engine..."), 0);
        hs_client_->ensureRunning(false, [finishConnect](const HybridSynthsClient::EnsureRunningResult& eres) {
            if (!eres.ok) {
                const QString msg = eres.code.isEmpty()
                                        ? eres.error
                                        : QStringLiteral("[%1] %2").arg(eres.code, eres.error);
                finishConnect(false, QString(), QStringLiteral("Failed to start HybridSynths: %1").arg(msg));
                return;
            }
            finishConnect(true, eres.alsa_port, QString());
        });
    };

    hs_client_->ping([this, finishConnect, ensureAndConnect](const HybridSynthsClient::PingResult& pres) {
        if (pres.ok) {
            if (pres.running && !pres.alsa_port.isEmpty() && pres.alsa_port != QStringLiteral("--")) {
                finishConnect(true, pres.alsa_port, QString());
            } else {
                ensureAndConnect();
            }
            return;
        }
        showTransientStatusMessage(QStringLiteral("Launching HybridSynths..."), 0);
        hs_client_->launchAndWaitForSocket(
            false,
            [ensureAndConnect, finishConnect](bool launch_ok, const QString& launch_err) {
                if (!launch_ok) {
                    finishConnect(false, QString(), launch_err);
                    return;
                }
                ensureAndConnect();
            },
            20000);
    });
}

void MainWindow::cancelHybridSynthsRestore() {
    ++hs_restore_gen_;
    hs_restore_active_ = false;
    if (hs_client_) {
        hs_client_->cancelAll();
    }
}

void MainWindow::startHybridSynthsRestore(const std::string& state_json,
                                          const QString& source_label,
                                          bool chain_startup_sysex) {
    if (!hs_client_) {
        if (chain_startup_sysex) {
            sendProjectSysExNow();
        }
        return;
    }
    cancelHybridSynthsRestore();
    engine_.stop();
    updateTransportPlayIcon(false);
    hs_restore_active_ = true;
    const uint64_t my_gen = hs_restore_gen_;
    showTransientStatusMessage(QStringLiteral("Restoring HybridSynths state..."), 0);

    auto doApply = [this, my_gen, state_json, source_label, chain_startup_sysex]() {
        if (my_gen != hs_restore_gen_ || !hs_restore_active_) {
            return;
        }
        showTransientStatusMessage(QStringLiteral("Applying HybridSynths project state..."), 0);
        hs_client_->applyState(
            state_json,
            source_label,
            /*wait_vst_ready=*/true,
            [this, my_gen, chain_startup_sysex](const HybridSynthsClient::ApplyStateResult& ares) {
                if (my_gen != hs_restore_gen_) {
                    return;
                }
                hs_restore_active_ = false;
                if (!ares.ok) {
                    const QString detail = ares.code.isEmpty()
                                               ? ares.error
                                               : QStringLiteral("[%1] %2").arg(ares.code, ares.error);
                    showTransientStatusMessage(
                        QStringLiteral("HybridSynths restore failed: %1").arg(detail), 6000, true);
                    if (chain_startup_sysex) {
                        sendProjectSysExNow();
                    }
                    return;
                }
                QString desc;
                if (connectHybridSynthsExclusiveByPort(ares.alsa_port, &desc)) {
                    saveMidiPortSettings();
                    updateAlsaStatusMessage();
                }
                if (!ares.vst_ready || !ares.vst_errors.isEmpty()) {
                    const QString err_summary = ares.vst_errors.isEmpty()
                                                    ? QStringLiteral("some VST plugin(s) still initializing")
                                                    : ares.vst_errors.join(QStringLiteral("; "));
                    showTransientStatusMessage(
                        QStringLiteral("HybridSynths restored with VST warning: %1").arg(err_summary),
                        6000, true);
                } else {
                    showTransientStatusMessage(
                        QStringLiteral("HybridSynths state restored (%1).")
                            .arg(ares.restarted ? QStringLiteral("engine restarted") : QStringLiteral("live update")),
                        4000);
                }
                if (chain_startup_sysex) {
                    sendProjectSysExNow();
                }
            },
            25000);
    };

    hs_client_->ping([this, my_gen, doApply, chain_startup_sysex](const HybridSynthsClient::PingResult& pres) {
        if (my_gen != hs_restore_gen_ || !hs_restore_active_) {
            return;
        }
        if (pres.ok) {
            doApply();
            return;
        }
        showTransientStatusMessage(
            QStringLiteral("Launching HybridSynths (--no-autostart)..."), 0);
        hs_client_->launchAndWaitForSocket(
            /*no_autostart=*/true,
            [this, my_gen, doApply, chain_startup_sysex](bool ok, const QString& err) {
                if (my_gen != hs_restore_gen_) {
                    return;
                }
                if (!ok) {
                    hs_restore_active_ = false;
                    showTransientStatusMessage(err, 6000, true);
                    if (chain_startup_sysex) {
                        sendProjectSysExNow();
                    }
                    return;
                }
                doApply();
            },
            20000);
    });
}

void MainWindow::applyLoadedSong(Song new_song, const QString& project_path, bool trigger_startup_sysex) {
    cancelSysExSend();
    cancelHybridSynthsRestore();
    if (recompile_debounce_timer_) {
        recompile_debounce_timer_->stop();
    }
    recompile_trailing_pending_ = false;
    async_compiler_.stop();
    if (track_timeline_) {
        track_timeline_->resetLiveRecordingState();
    }
    if (block_studio_) {
        block_studio_->resetLiveRecordingState();
    }
    engine_.stop();
    undo_stack_->clear();
    last_synced_tick_ = -1;
    song_ = std::move(new_song);
    current_project_path_ = project_path;

    syncing_ui_ = true;
    bpm_spin_->setValue(song_.bpm);
    key_combo_->setCurrentIndex(song_.root_key % 12);
    const int sc_idx = scale_combo_->findData(static_cast<int>(song_.scale));
    scale_combo_->setCurrentIndex(sc_idx >= 0 ? sc_idx : 1);
    if (auto_send_sysex_action_) {
        auto_send_sysex_action_->setChecked(song_.auto_send_startup_sysex);
    }
    syncing_ui_ = false;

    track_timeline_->refreshAll();
    engine_.setRecordMonitorChannel(track_timeline_->selectedTrack());
    syncLiveRecordingToEngine();
    const QString sel = track_timeline_->selectedBlockId();
    if (piano_roll_) {
        piano_roll_->setContext(sel, -1, -1);
    }
    if (tracker_editor_) {
        tracker_editor_->setBlock(sel);
    }
    if (block_studio_) {
        block_studio_->setAuditionActive(false);
        block_studio_->refreshAll();
    }
    auditioning_block_ = false;
    audition_block_id_.clear();
    recompileSongToEngine(true);
    seekToPosition(0);
    if (track_timeline_) {
        track_timeline_->notifyViewportChanged();
    }
    if (song_overview_) {
        song_overview_->refreshFromSong();
    }
    updateActiveBlockStatusLabel();

    const bool has_syx = trigger_startup_sysex && song_.auto_send_startup_sysex && song_.hasStartupSysEx();
    if (trigger_startup_sysex && hs_auto_restore_on_open_ && song_.hasHybridSynthsState()) {
        const QString src_label = project_path.isEmpty()
                                      ? QStringLiteral("project.msq.json")
                                      : QFileInfo(project_path).fileName();
        startHybridSynthsRestore(song_.hybridSynthsStateJson(), src_label, has_syx);
    } else if (has_syx) {
        sendProjectSysExNow();
    }
}

void MainWindow::onNewSong() {
    Song empty;
    empty.bpm = 120.0;
    empty.root_key = 0;
    empty.scale = ScaleType::Major;
    const size_t s0 = empty.addStep(4 * 4 * kPPQ, "Intro");
    auto& blk = empty.createBlock("B01", "Block 1", 15, 4 * kPPQ, 4);  // Default MIDI Ch 16
    blk.addNote(0, 4 * kPPQ - 40, 60, 96);
    empty.setCell(s0, 0, "B01");
    empty.syncClipsFromSteps();
    applyLoadedSong(std::move(empty), QString());
    showTransientStatusMessage(QStringLiteral("Created new project."), 3000);
}

void MainWindow::onOpenProject() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Open midiseq Project"), QString(),
        QStringLiteral("midiseq Project (*.msq.json *.json);;All Files (*)"));
    if (path.isEmpty()) {
        return;
    }
    Song loaded;
    std::string err;
    if (!ProjectSerializer::loadFromFile(path.toStdString(), loaded, &err)) {
        QMessageBox::warning(this, QStringLiteral("Open Project Failed"), QString::fromStdString(err));
        return;
    }
    applyLoadedSong(std::move(loaded), path, true);
    if (!isSendingSysEx() && !isHybridSynthsRestoring()) {
        showTransientStatusMessage(QStringLiteral("Loaded project: %1").arg(path), 4000);
    }
}

void MainWindow::finishSaveProjectToPath(const QString& path,
                                         bool update_current_path,
                                         const QString& dump_warning) {
    saving_project_in_flight_ = false;
    std::string err;
    if (!ProjectSerializer::saveToFile(path.toStdString(), song_, &err)) {
        QMessageBox::warning(this, QStringLiteral("Save Project Failed"), QString::fromStdString(err));
        return;
    }
    if (update_current_path) {
        current_project_path_ = path;
    }
    if (!dump_warning.isEmpty()) {
        showTransientStatusMessage(
            QStringLiteral("Saved project: %1 (kept prior HybridSynths state: %2)")
                .arg(path, dump_warning),
            5500, true);
    } else {
        showTransientStatusMessage(QStringLiteral("Saved project: %1").arg(path), 4000);
    }
}

void MainWindow::saveProjectToPathAsync(const QString& path, bool update_current_path) {
    if (saving_project_in_flight_) {
        showTransientStatusMessage(QStringLiteral("Save already in progress..."), 2000, true);
        return;
    }
    const bool connected_to_hs =
        hs_auto_dump_on_save_ && hs_client_ &&
        backend_.isConnectedToOutput(kDefaultSynthClientName, kDefaultSynthPortName);
    if (!connected_to_hs) {
        finishSaveProjectToPath(path, update_current_path, QString());
        return;
    }

    saving_project_in_flight_ = true;
    showTransientStatusMessage(QStringLiteral("Dumping HybridSynths state..."), 0);
    hs_client_->ping([this, path, update_current_path](const HybridSynthsClient::PingResult& pres) {
        if (!pres.ok || !pres.running) {
            finishSaveProjectToPath(path, update_current_path, QString());
            return;
        }
        hs_client_->dumpState(
            true,
            [this, path, update_current_path](const HybridSynthsClient::DumpStateResult& dres) {
                if (dres.ok && !dres.state_json.empty()) {
                    song_.setHybridSynthsStateJson(dres.state_json);
                    finishSaveProjectToPath(path, update_current_path, QString());
                } else {
                    const QString warn = dres.code.isEmpty()
                                             ? dres.error
                                             : QStringLiteral("[%1] %2").arg(dres.code, dres.error);
                    finishSaveProjectToPath(path, update_current_path, warn);
                }
            },
            10000);
    });
}

void MainWindow::onSaveProject() {
    if (current_project_path_.isEmpty()) {
        onSaveProjectAs();
        return;
    }
    saveProjectToPathAsync(current_project_path_, false);
}

void MainWindow::onSaveProjectAs() {
    QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Save midiseq Project As"),
        current_project_path_.isEmpty() ? QStringLiteral("untitled.msq.json") : current_project_path_,
        QStringLiteral("midiseq Project (*.msq.json *.json);;All Files (*)"));
    if (path.isEmpty()) {
        return;
    }
    saveProjectToPathAsync(path, true);
}

void MainWindow::onImportMidi() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Import Standard MIDI File"), QString(),
        QStringLiteral("MIDI Files (*.mid *.midi *.smf);;All Files (*)"));
    if (path.isEmpty()) {
        return;
    }
    Song imported;
    std::string err;
    SmfImportOptions opts;
    opts.bars_per_step = 4;
    if (!SmfIo::importFileToSong(path.toStdString(), imported, opts, &err)) {
        QMessageBox::warning(this, QStringLiteral("Import MIDI Failed"), QString::fromStdString(err));
        return;
    }
    applyLoadedSong(std::move(imported), QString());
    showTransientStatusMessage(QStringLiteral("Imported SMF: %1").arg(path), 4000);
}

void MainWindow::onExportMidi() {
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Export Standard MIDI File (Type 1)"),
        QStringLiteral("export.mid"),
        QStringLiteral("MIDI Files (*.mid);;All Files (*)"));
    if (path.isEmpty()) {
        return;
    }
    std::string err;
    if (!SmfIo::exportSongToFile(path.toStdString(), song_, &err)) {
        QMessageBox::warning(this, QStringLiteral("Export MIDI Failed"), QString::fromStdString(err));
        return;
    }
    showTransientStatusMessage(QStringLiteral("Exported SMF Type 1: %1").arg(path), 4000);
}

void MainWindow::onImportSyxToProject() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Import .syx into Project"), QString(),
        QStringLiteral("SysEx Files (*.syx);;All Files (*)"));
    if (path.isEmpty()) {
        return;
    }
    std::vector<std::vector<uint8_t>> packets;
    std::string err;
    if (!loadSyxFile(path.toStdString(), packets, &err)) {
        QMessageBox::warning(this, QStringLiteral("Import .syx Failed"), QString::fromStdString(err));
        return;
    }
    size_t total_bytes = 0;
    for (const auto& p : packets) total_bytes += p.size();
    const size_t pkt_count = packets.size();
    song_.setStartupSysEx(std::move(packets));
    showTransientStatusMessage(
        QStringLiteral("Embedded %1 SysEx packets (%2 bytes) into project. Save .msq.json to persist.")
            .arg(pkt_count)
            .arg(total_bytes),
        5000);
}

void MainWindow::onExportProjectSyx() {
    if (!song_.hasStartupSysEx()) {
        showTransientStatusMessage(QStringLiteral("Project has no embedded startup SysEx."), 3000);
        return;
    }
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Export Project SysEx (.syx)"),
        QStringLiteral("project_setup.syx"),
        QStringLiteral("SysEx Files (*.syx);;All Files (*)"));
    if (path.isEmpty()) {
        return;
    }
    std::string err;
    if (!saveSyxFile(path.toStdString(), song_.startupSysEx(), &err)) {
        QMessageBox::warning(this, QStringLiteral("Export .syx Failed"), QString::fromStdString(err));
        return;
    }
    showTransientStatusMessage(QStringLiteral("Exported project SysEx: %1").arg(path), 4000);
}

void MainWindow::cancelSysExSend() {
    if (sysex_timer_) {
        sysex_timer_->stop();
    }
    if (sysex_cooldown_timer_) {
        sysex_cooldown_timer_->stop();
    }
    sysex_tx_queue_.reset();
    sysex_tx_index_ = 0;
    sysex_tx_bytes_ = 0;
    sysex_tx_drain_pending_ = false;
    sysex_tx_retry_count_ = 0;
    sysex_cooldown_active_ = false;
    sysex_tx_has_end_batch_ = false;
    sysex_tx_has_vst_ = false;
    sysex_tx_has_engine_cfg_ = false;
    sysex_tx_completed_packets_ = 0;
    sysex_tx_completed_bytes_ = 0;
}

void MainWindow::onClearProjectSyx() {
    cancelSysExSend();
    song_.clearStartupSysEx();
    showTransientStatusMessage(QStringLiteral("Cleared embedded project SysEx."), 3000);
}

void MainWindow::sendProjectSysExNow() {
    if (!backend_.isOpen()) {
        showTransientStatusMessage(QStringLiteral("ALSA backend is not open."), 3000);
        return;
    }
    if (!song_.hasStartupSysEx()) {
        showTransientStatusMessage(QStringLiteral("No embedded startup SysEx to send."), 3000);
        return;
    }
    // Always stop playback before transmitting large SysEx batches.
    cancelSysExSend();
    engine_.stop();
    updateTransportPlayIcon(false);
    sysex_tx_queue_ = song_.startup_sysex;
    for (const auto& pkt : *sysex_tx_queue_) {
        if (isSyxgEndBatch(pkt)) {
            sysex_tx_has_end_batch_ = true;
        }
        if (isSyxgVstCommand(pkt)) {
            sysex_tx_has_vst_ = true;
        }
        if (isSyxgEngineConfigCommand(pkt)) {
            sysex_tx_has_engine_cfg_ = true;
        }
    }
    showTransientStatusMessage(
        QStringLiteral("Sending project SysEx (0/%1)...").arg(sysex_tx_queue_->size()), 0);
    if (sysex_timer_) {
        sysex_timer_->start(0);
    }
}

void MainWindow::onSendNextSysExPacket() {
    if (!backend_.isOpen() || !sysex_tx_queue_ || sysex_tx_index_ >= sysex_tx_queue_->size()) {
        const size_t count = sysex_tx_queue_ ? sysex_tx_queue_->size() : 0;
        const size_t bytes = sysex_tx_bytes_;
        cancelSysExSend();
        if (count > 0) {
            showTransientStatusMessage(
                QStringLiteral("Project SysEx sent (%1 packets, %2 bytes).")
                    .arg(count)
                    .arg(bytes),
                5000);
        }
        return;
    }

    constexpr int kMaxNonBlockingRetries = 100;
    const auto& pkt = (*sysex_tx_queue_)[sysex_tx_index_];
    if (sysex_tx_drain_pending_) {
        const int rc = backend_.drainOutputStatus();
        if (rc > 0 || rc == -EAGAIN) {
            if (++sysex_tx_retry_count_ > kMaxNonBlockingRetries) {
                const size_t failed_at = sysex_tx_index_ + 1;
                cancelSysExSend();
                showTransientStatusMessage(
                    QStringLiteral("Timed out draining SysEx packet %1.").arg(failed_at),
                    5000, true);
                return;
            }
            if (sysex_timer_) {
                sysex_timer_->start(2);
            }
            return;
        }
        if (rc < 0) {
            const size_t failed_at = sysex_tx_index_ + 1;
            cancelSysExSend();
            showTransientStatusMessage(
                QStringLiteral("Failed draining SysEx packet %1.").arg(failed_at),
                5000, true);
            return;
        }
        sysex_tx_drain_pending_ = false;
        sysex_tx_retry_count_ = 0;
    } else {
        const SysExSendResult res = backend_.trySendSysEx(pkt, true);
        if (res == SysExSendResult::WouldBlock || res == SysExSendResult::DrainPending) {
            if (res == SysExSendResult::DrainPending) {
                sysex_tx_drain_pending_ = true;
            }
            if (++sysex_tx_retry_count_ > kMaxNonBlockingRetries) {
                const size_t failed_at = sysex_tx_index_ + 1;
                cancelSysExSend();
                showTransientStatusMessage(
                    QStringLiteral("Timed out sending SysEx packet %1.").arg(failed_at),
                    5000, true);
                return;
            }
            if (sysex_timer_) {
                sysex_timer_->start(2);
            }
            return;
        }
        if (res == SysExSendResult::Error) {
            const size_t failed_at = sysex_tx_index_ + 1;
            cancelSysExSend();
            showTransientStatusMessage(
                QStringLiteral("Failed sending SysEx packet %1.").arg(failed_at),
                5000, true);
            return;
        }
        sysex_tx_retry_count_ = 0;
    }

    sysex_tx_bytes_ += pkt.size();
    ++sysex_tx_index_;
    const size_t total = sysex_tx_queue_->size();
    showTransientStatusMessage(
        QStringLiteral("Sending project SysEx (%1/%2)...").arg(sysex_tx_index_).arg(total), 0);

    if (sysex_tx_index_ < total) {
        const int delay_ms = computeSysExPacketDelayMs(song_.sysex_pacing_ms, pkt.size());
        if (sysex_timer_) {
            sysex_timer_->start(delay_ms);
        }
    } else {
        const size_t bytes = sysex_tx_bytes_;
        const bool has_end_batch = sysex_tx_has_end_batch_;
        const bool has_vst = sysex_tx_has_vst_;
        const bool has_engine_cfg = sysex_tx_has_engine_cfg_;
        sysex_tx_queue_.reset();
        sysex_tx_index_ = 0;
        sysex_tx_drain_pending_ = false;
        sysex_tx_retry_count_ = 0;
        if (has_end_batch && sysex_cooldown_timer_) {
            const int cooldown_ms = has_vst ? 900 : 400;
            sysex_tx_completed_packets_ = total;
            sysex_tx_completed_bytes_ = bytes;
            sysex_cooldown_active_ = true;
            sysex_cooldown_timer_->start(cooldown_ms);
            if (has_engine_cfg) {
                showTransientStatusMessage(
                    QStringLiteral("Restoring synth state (%1 ms cooldown; engine restart takes ~2-4s if changed)...")
                        .arg(cooldown_ms),
                    0);
            } else {
                showTransientStatusMessage(
                    QStringLiteral("Restoring synth state (%1 ms cooldown)...").arg(cooldown_ms),
                    0);
            }
        } else {
            showTransientStatusMessage(
                QStringLiteral("Project SysEx sent (%1 packets, %2 bytes).")
                    .arg(total)
                    .arg(bytes),
                5000);
        }
    }
}

void MainWindow::onSysExCooldownFinished() {
    if (!sysex_cooldown_active_) {
        return;
    }
    sysex_cooldown_active_ = false;
    const size_t total = sysex_tx_completed_packets_;
    const size_t bytes = sysex_tx_completed_bytes_;
    sysex_tx_completed_packets_ = 0;
    sysex_tx_completed_bytes_ = 0;
    showTransientStatusMessage(
        QStringLiteral("Project SysEx sent (%1 packets, %2 bytes).")
            .arg(total)
            .arg(bytes),
        5000);
}

void MainWindow::onSendSysExReset(SysExResetType type) {
    if (!backend_.isOpen()) {
        showTransientStatusMessage(QStringLiteral("ALSA backend is not open."), 3000);
        return;
    }
    const auto bytes = buildSysExReset(type);
    if (backend_.sendSysEx(bytes, true)) {
        showTransientStatusMessage(
            QStringLiteral("Sent SysEx: %1 (%2 bytes)")
                .arg(QString::fromLatin1(sysExResetName(type)))
                .arg(bytes.size()),
            3000);
    }
}

void MainWindow::onSendCustomSysEx() {
    if (!backend_.isOpen()) {
        return;
    }
    bool ok = false;
    const QString hex = QInputDialog::getText(
        this, QStringLiteral("Send Custom SysEx"),
        QStringLiteral("Hex bytes (must start with F0 and end with F7):"),
        QLineEdit::Normal, QStringLiteral("F0 7E 7F 09 01 F7"), &ok);
    if (!ok || hex.trimmed().isEmpty()) {
        return;
    }
    std::vector<uint8_t> bytes;
    std::string err;
    if (!parseSysExHex(hex.toStdString(), bytes, &err)) {
        QMessageBox::warning(this, QStringLiteral("Invalid SysEx"), QString::fromStdString(err));
        return;
    }
    backend_.sendSysEx(bytes, true);
    showTransientStatusMessage(QStringLiteral("Sent custom SysEx (%1 bytes)").arg(bytes.size()), 3000);
}

void MainWindow::onReloadDemoSong() {
    applyLoadedSong(buildDefaultDemoSong(bpm_spin_->value()), QString());
}

void MainWindow::onSendClockToggled(bool enabled) {
    setSendMidiClock(enabled, true);
}

void MainWindow::onSongModified() {
    if (block_studio_) {
        block_studio_->refreshAll();
    }
    if (!auditioning_block_) {
        recompileSongToEngine();
    }
    if (song_overview_) {
        song_overview_->refreshFromSong();
    }
    if (track_timeline_) {
        track_timeline_->notifyViewportChanged();
    }
    updateActiveBlockStatusLabel();
}

void MainWindow::onBlockAuditionRequested(const QString& block_id, bool active) {
    if (active) {
        if (block_studio_ && !block_id.isEmpty() && block_id != block_studio_->selectedBlockId()) {
            block_studio_->selectBlock(block_id);
        }
        startBlockPlayback();
    } else {
        onStop();
    }
}

void MainWindow::onBlockRenamed(const QString& old_id, const QString& new_id) {
    if (auditioning_block_ && audition_block_id_ == old_id) {
        audition_block_id_ = new_id;
    }
    track_timeline_->refreshAll();
    if (piano_roll_ && piano_roll_->blockId() == old_id) {
        piano_roll_->setContext(new_id, -1, -1);
        if (piano_roll_subwindow_) {
            piano_roll_subwindow_->setWindowTitle(QStringLiteral("Piano Roll — %1").arg(new_id));
        }
    }
    if (tracker_editor_ && tracker_editor_->blockId() == old_id) {
        tracker_editor_->setBlock(new_id);
        if (tracker_subwindow_) {
            tracker_subwindow_->setWindowTitle(QStringLiteral("Tracker Editor — %1").arg(new_id));
        }
    }
    if (!auditioning_block_) {
        recompileSongToEngine();
    }
    if (song_overview_) {
        song_overview_->refreshFromSong();
    }
    if (track_timeline_) {
        track_timeline_->notifyViewportChanged();
    }
    updateActiveBlockStatusLabel();
}

void MainWindow::onBlockDeleted(const QString& block_id) {
    if (auditioning_block_ && audition_block_id_ == block_id) {
        auditioning_block_ = false;
        audition_block_id_.clear();
        if (block_studio_) {
            block_studio_->setAuditionActive(false);
        }
        engine_.stop();
    }
    track_timeline_->refreshAll();
    if (piano_roll_ && piano_roll_->blockId() == block_id) {
        piano_roll_->setContext(QString(), -1, -1);
    }
    if (tracker_editor_ && tracker_editor_->blockId() == block_id) {
        tracker_editor_->setBlock(QString());
    }
    recompileSongToEngine();
    if (song_overview_) {
        song_overview_->refreshFromSong();
    }
    if (track_timeline_) {
        track_timeline_->notifyViewportChanged();
    }
    updateActiveBlockStatusLabel();
}

void MainWindow::onProgramChangeRequested(uint8_t channel, uint8_t program) {
    if (!backend_.isOpen()) {
        return;
    }
    const MidiMessage pc_msg = MidiMessage::programChange(channel, program);
    if (engine_.isRunning()) {
        engine_.enqueueImmediateMidi(pc_msg);
    } else {
        backend_.sendDirect(pc_msg, true);
    }
}

void MainWindow::onPreviewNote(uint8_t channel, uint8_t pitch, uint8_t velocity) {
    if (!backend_.isOpen()) {
        return;
    }
    const MidiMessage on_msg = MidiMessage::noteOn(channel, pitch, velocity);
    if (engine_.isRunning()) {
        engine_.enqueueImmediateMidi(on_msg);
    } else {
        backend_.sendDirect(on_msg, true);
    }
    QPointer<MainWindow> guard(this);
    QTimer::singleShot(180, this, [guard, channel, pitch] {
        if (guard && guard->backend_.isOpen()) {
            const MidiMessage off_msg = MidiMessage::noteOff(channel, pitch, 0);
            if (guard->engine_.isRunning()) {
                guard->engine_.enqueueImmediateMidi(off_msg);
            } else {
                guard->backend_.sendDirect(off_msg, true);
            }
        }
    });
}

void MainWindow::onPollTelemetry() {
    const bool playing = engine_.isPlaying();
    const bool counting_in = playing && engine_.isCountingIn();
    if (last_ui_playing_ && !playing) {
        if (track_timeline_) {
            track_timeline_->finalizeActiveLiveRecording();
        }
        if (block_studio_) {
            block_studio_->finalizeActiveLiveRecording();
        }
    }
    if (counting_in) {
        const Tick ci_elapsed = engine_.countInElapsedTicks();
        const Tick ci_total = std::max<Tick>(4 * kPPQ, engine_.countInTotalTicks());
        const Tick ci_bar = (ci_elapsed / (4 * kPPQ)) + 1;
        const Tick ci_beat = ((ci_elapsed % (4 * kPPQ)) / kPPQ) + 1;
        const Tick ci_total_bars = std::max<Tick>(1, ci_total / (4 * kPPQ));
        if (position_edit_ && !position_edit_->hasFocus()) {
            position_edit_->setText(
                QStringLiteral("CI %1/%2:%3").arg(ci_bar).arg(ci_total_bars).arg(ci_beat));
        }
        showTransientStatusMessage(
            QStringLiteral("Count-In: Bar %1/%2 — Beat %3").arg(ci_bar).arg(ci_total_bars).arg(ci_beat),
            500,
            true);
        if (playing != last_ui_playing_) {
            updateTransportPlayIcon(playing);
        }
        last_ui_counting_in_ = true;
    } else {
        if (last_ui_counting_in_) {
            last_ui_counting_in_ = false;
            clearTransientStatusMessage();
            syncPositionToViews(auditioning_block_ ? block_position_tick_ : ui_position_tick_);
        }
        if (auditioning_block_) {
            if (playing) {
                Tick cur = engine_.currentTick();
                if (const auto* blk = song_.findBlock(audition_block_id_.toStdString());
                    blk && blk->length_ticks > 0) {
                    cur %= blk->length_ticks;
                }
                block_position_tick_ = std::max<Tick>(0, cur);
                if (block_studio_) {
                    block_studio_->setPlayheadTick(block_position_tick_);
                }
            } else if (last_ui_playing_) {
                const auto* blk = song_.findBlock(audition_block_id_.toStdString());
                const bool loop_on = block_studio_ && block_studio_->isAuditionLoopEnabled();
                // Non-looping block finished playing naturally (ignore transient pre-Play command latency)
                if (!loop_on && blk && blk->length_ticks > 0 &&
                    engine_.currentTick() >= blk->length_ticks) {
                    auditioning_block_ = false;
                    audition_block_id_.clear();
                    block_position_tick_ = 0;
                    if (block_studio_) {
                        block_studio_->setAuditionActive(false);
                        block_studio_->setPlayheadTick(0);
                    }
                    recompileSongToEngine(true);
                    engine_.setPosition(ui_position_tick_);
                }
            }
            if (playing != last_ui_playing_) {
                updateTransportPlayIcon(playing);
            }
            last_synced_active_mask_ = engine_.activeChannelMask();
            if (track_timeline_) {
                track_timeline_->updateLiveTelemetry(last_synced_active_mask_, -1);
            }
        } else {
            if (playing != last_ui_playing_) {
                updateTransportPlayIcon(playing);
            }
            const Tick eng_tick = playing ? engine_.currentTick() : ui_position_tick_;
            if (playing) {
                ui_position_tick_ = eng_tick;
            }
            const uint16_t cur_mask = engine_.activeChannelMask();
            if (playing || eng_tick != last_synced_tick_ || cur_mask != last_synced_active_mask_) {
                last_synced_tick_ = eng_tick;
                last_synced_active_mask_ = cur_mask;
                syncPositionToViews(eng_tick);
            }
        }
    }

    if (playing && !song_.tempo_events.empty() && bpm_spin_ && !bpm_spin_->hasFocus()) {
        const double eff_bpm = engine_.effectiveBpm();
        if (std::fabs(bpm_spin_->value() - eff_bpm) >= 0.05) {
            QSignalBlocker sb(bpm_spin_);
            bpm_spin_->setValue(eff_bpm);
        }
    } else if (!playing && bpm_spin_ && !bpm_spin_->hasFocus() &&
               std::fabs(bpm_spin_->value() - song_.bpm) >= 0.05) {
        QSignalBlocker sb(bpm_spin_);
        bpm_spin_->setValue(song_.bpm);
    }

    MidiMessage msg;
    while (engine_.popMidiInMessage(msg)) {
        if (midi_in_label_) {
            const QString txt = QStringLiteral("MIDI In: %1").arg(describeMidiMessageShort(msg));
            midi_in_label_->setText(txt);
            midi_in_label_->setToolTip(txt);
        }
    }

    TimedMidiMessage rec_tm;
    while (engine_.popRecordedMidiIn(rec_tm)) {
        if (isBlocksWorkspaceActive() && block_studio_) {
            block_studio_->processRecordedMidiIn(rec_tm, playing && !counting_in && auditioning_block_);
        } else if (track_timeline_) {
            track_timeline_->processRecordedMidiIn(rec_tm, playing && !counting_in && !auditioning_block_);
        }
    }
}

}  // namespace midiseq::gui
