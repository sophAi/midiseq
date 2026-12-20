#include "MainWindow.hpp"

#include "BlockInspectorWidget.hpp"
#include "MidiPortsDialog.hpp"
#include "PianoRollWidget.hpp"
#include "TrackMatrixWidget.hpp"
#include "TrackerEditorWidget.hpp"
#include "UndoCommands.hpp"

#include "midiseq/DemoSong.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/ProjectSerializer.hpp"
#include "midiseq/SmfIo.hpp"
#include "midiseq/Types.hpp"

#include <QAction>
#include <QActionGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QUndoStack>

#include <memory>

namespace midiseq::gui {

namespace {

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

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent),
      engine_(backend_),
      song_(buildDefaultDemoSong(120.0)),
      undo_stack_(new QUndoStack(this)) {
    setWindowTitle(QStringLiteral("midiseq — 16ch ALSA MIDI Sequencer (Cakewalk PA9 × Tracker)"));
    resize(1420, 780);

    std::string err;
    if (backend_.open("midiseq_gui", &err)) {
        backend_.connectDefaultOutput(kDefaultSyxgClientName, kDefaultSyxgPortName);
        updateAlsaStatusMessage();
    } else {
        statusBar()->showMessage(
            QStringLiteral("ALSA init warning: %1").arg(QString::fromStdString(err)));
    }

    setupTransportToolBar();
    addToolBarBreak(Qt::TopToolBarArea);
    setupLiveRackToolBar();
    setupWorkspace();
    setupMenus();

    syncing_ui_ = true;
    bpm_spin_->setValue(song_.bpm);
    key_combo_->setCurrentIndex(song_.root_key % 12);
    const int sc_idx = scale_combo_->findData(static_cast<int>(song_.scale));
    scale_combo_->setCurrentIndex(sc_idx >= 0 ? sc_idx : 1);
    syncing_ui_ = false;

    recompileSongToEngine();
    rebuildLiveProcessorChain();
    engine_.startThread();

    telemetry_timer_ = new QTimer(this);
    telemetry_timer_->setInterval(33);
    connect(telemetry_timer_, &QTimer::timeout, this, &MainWindow::onPollTelemetry);
    telemetry_timer_->start();

    sysex_timer_ = new QTimer(this);
    sysex_timer_->setSingleShot(true);
    connect(sysex_timer_, &QTimer::timeout, this, &MainWindow::onSendNextSysExPacket);
}

MainWindow::~MainWindow() {
    if (sysex_timer_) {
        sysex_timer_->stop();
    }
    sysex_tx_queue_.clear();
    engine_.stop();
    engine_.stopThread();
    backend_.close();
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
    auto* open_pr_act = edit_menu->addAction(QStringLiteral("Open Piano Roll"));
    open_pr_act->setShortcut(QKeySequence(Qt::Key_F5));
    connect(open_pr_act, &QAction::triggered, this, &MainWindow::openPianoRollForSelected);
    auto* open_trk_act = edit_menu->addAction(QStringLiteral("Open Tracker Editor"));
    open_trk_act->setShortcut(QKeySequence(Qt::Key_F6));
    connect(open_trk_act, &QAction::triggered, this, &MainWindow::openTrackerForSelected);

    auto* transport_menu = menuBar()->addMenu(QStringLiteral("&Transport"));
    transport_menu->addAction(play_action_);
    transport_menu->addAction(stop_action_);
    transport_menu->addAction(panic_action_);

    auto* midi_menu = menuBar()->addMenu(QStringLiteral("&MIDI"));
    auto* ports_act = midi_menu->addAction(QStringLiteral("ALSA Ports..."));
    connect(ports_act, &QAction::triggered, this, &MainWindow::onOpenMidiPorts);
    midi_menu->addSeparator();

    auto* imp_syx_act = midi_menu->addAction(QStringLiteral("Import .syx into Project (SYXG100)..."));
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
    send_clock_action_->setChecked(true);
    connect(send_clock_action_, &QAction::toggled, this, &MainWindow::onSendClockToggled);

    midi_thru_action_ = midi_menu->addAction(QStringLiteral("MIDI Thru"));
    midi_thru_action_->setCheckable(true);
    midi_thru_action_->setChecked(false);
    connect(midi_thru_action_, &QAction::toggled, this, &MainWindow::onMidiThruToggled);

    auto* view_menu = menuBar()->addMenu(QStringLiteral("&View"));
    auto* show_track_act = view_menu->addAction(QStringLiteral("Track View && Song Matrix"));
    connect(show_track_act, &QAction::triggered, this, [this] {
        if (track_subwindow_) {
            track_subwindow_->show();
            mdi_area_->setActiveSubWindow(track_subwindow_);
        }
    });
    auto* show_pr_act = view_menu->addAction(QStringLiteral("Piano Roll Editor"));
    connect(show_pr_act, &QAction::triggered, this, &MainWindow::openPianoRollForSelected);
    auto* show_trk_act = view_menu->addAction(QStringLiteral("Tracker Editor"));
    connect(show_trk_act, &QAction::triggered, this, &MainWindow::openTrackerForSelected);
    view_menu->addAction(inspector_dock_->toggleViewAction());
    view_menu->addSeparator();
    auto* tile_act = view_menu->addAction(QStringLiteral("Tile Windows"));
    connect(tile_act, &QAction::triggered, mdi_area_, &QMdiArea::tileSubWindows);
    auto* cascade_act = view_menu->addAction(QStringLiteral("Cascade Windows"));
    connect(cascade_act, &QAction::triggered, mdi_area_, &QMdiArea::cascadeSubWindows);
}

void MainWindow::setupTransportToolBar() {
    auto* tb = addToolBar(QStringLiteral("Transport"));
    tb->setMovable(false);

    play_action_ = tb->addAction(QStringLiteral("Play"));
    play_action_->setShortcut(QKeySequence(Qt::Key_Space));
    stop_action_ = tb->addAction(QStringLiteral("Stop"));
    panic_action_ = tb->addAction(QStringLiteral("Panic"));

    connect(play_action_, &QAction::triggered, this, &MainWindow::onPlay);
    connect(stop_action_, &QAction::triggered, this, &MainWindow::onStop);
    connect(panic_action_, &QAction::triggered, this, &MainWindow::onPanic);

    tb->addSeparator();
    tb->addWidget(new QLabel(QStringLiteral(" BPM: "), tb));
    bpm_spin_ = new QDoubleSpinBox(tb);
    bpm_spin_->setRange(20.0, 400.0);
    bpm_spin_->setDecimals(1);
    bpm_spin_->setValue(song_.bpm);
    connect(bpm_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, &MainWindow::onBpmChanged);
    tb->addWidget(bpm_spin_);

    tb->addSeparator();
    tb->addWidget(new QLabel(QStringLiteral(" Key: "), tb));
    key_combo_ = new QComboBox(tb);
    key_combo_->addItems({
        QStringLiteral("C"),  QStringLiteral("C#"), QStringLiteral("D"),  QStringLiteral("D#"),
        QStringLiteral("E"),  QStringLiteral("F"),  QStringLiteral("F#"), QStringLiteral("G"),
        QStringLiteral("G#"), QStringLiteral("A"),  QStringLiteral("A#"), QStringLiteral("B"),
    });
    tb->addWidget(key_combo_);

    scale_combo_ = new QComboBox(tb);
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

    tb->addSeparator();
    position_label_ = new QLabel(QStringLiteral(" Pos: 001:01:000 "), tb);
    position_label_->setStyleSheet(
        QStringLiteral("font-family: monospace; font-weight: bold; padding: 0 8px;"));
    tb->addWidget(position_label_);

    active_notes_label_ = new QLabel(QStringLiteral(" Notes: 0 "), tb);
    active_notes_label_->setStyleSheet(QStringLiteral("font-family: monospace; padding: 0 6px;"));
    tb->addWidget(active_notes_label_);

    tb->addSeparator();
    auto* ports_btn = new QPushButton(QStringLiteral("ALSA Ports..."), tb);
    connect(ports_btn, &QPushButton::clicked, this, &MainWindow::onOpenMidiPorts);
    tb->addWidget(ports_btn);
}

void MainWindow::setupLiveRackToolBar() {
    auto* tb = addToolBar(QStringLiteral("Live MIDI-In Rack"));
    tb->setMovable(false);

    live_in_check_ = new QCheckBox(QStringLiteral("Live In"), tb);
    live_in_check_->setChecked(true);
    tb->addWidget(live_in_check_);

    tb->addSeparator();
    tb->addWidget(new QLabel(QStringLiteral(" Chord: "), tb));
    live_chord_combo_ = new QComboBox(tb);
    live_chord_combo_->addItem(QStringLiteral("Off"), -1);
    live_chord_combo_->addItem(QStringLiteral("Major"), static_cast<int>(ChordQuality::Major));
    live_chord_combo_->addItem(QStringLiteral("Minor"), static_cast<int>(ChordQuality::Minor));
    live_chord_combo_->addItem(QStringLiteral("Maj7"), static_cast<int>(ChordQuality::Maj7));
    live_chord_combo_->addItem(QStringLiteral("Diatonic 7th"), static_cast<int>(ChordQuality::Diatonic7th));
    tb->addWidget(live_chord_combo_);

    tb->addWidget(new QLabel(QStringLiteral("  Arp: "), tb));
    live_arp_combo_ = new QComboBox(tb);
    live_arp_combo_->addItem(QStringLiteral("Off"), -1);
    live_arp_combo_->addItem(QStringLiteral("Up"), static_cast<int>(ArpMode::Up));
    live_arp_combo_->addItem(QStringLiteral("Down"), static_cast<int>(ArpMode::Down));
    live_arp_combo_->addItem(QStringLiteral("Up-Down"), static_cast<int>(ArpMode::UpDown));
    live_arp_combo_->addItem(QStringLiteral("Chord Pulse"), static_cast<int>(ArpMode::ChordPulse));
    tb->addWidget(live_arp_combo_);

    tb->addWidget(new QLabel(QStringLiteral("  Rate: "), tb));
    live_rate_combo_ = new QComboBox(tb);
    live_rate_combo_->addItem(QStringLiteral("1/8"), kPPQ / 2);
    live_rate_combo_->addItem(QStringLiteral("1/16"), kPPQ / 4);
    live_rate_combo_->addItem(QStringLiteral("1/32"), kPPQ / 8);
    live_rate_combo_->setCurrentIndex(1);
    tb->addWidget(live_rate_combo_);

    tb->addWidget(new QLabel(QStringLiteral("  Oct: "), tb));
    live_oct_spin_ = new QSpinBox(tb);
    live_oct_spin_->setRange(1, 3);
    live_oct_spin_->setValue(2);
    tb->addWidget(live_oct_spin_);

    tb->addSeparator();
    midi_in_label_ = new QLabel(QStringLiteral(" MIDI In: (idle) "), tb);
    midi_in_label_->setStyleSheet(QStringLiteral("font-family: monospace; color: #444; padding: 0 6px;"));
    tb->addWidget(midi_in_label_);

    connect(live_in_check_, &QCheckBox::toggled, this, &MainWindow::onLiveRackChanged);
    connect(live_chord_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onLiveRackChanged);
    connect(live_arp_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onLiveRackChanged);
    connect(live_rate_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onLiveRackChanged);
    connect(live_oct_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, &MainWindow::onLiveRackChanged);
}

void MainWindow::setupWorkspace() {
    mdi_area_ = new QMdiArea(this);
    setCentralWidget(mdi_area_);

    track_matrix_ = new TrackMatrixWidget(song_, this);
    track_subwindow_ = mdi_area_->addSubWindow(track_matrix_);
    track_subwindow_->setWindowTitle(
        QStringLiteral("Track View × Song Pattern Matrix (16 MIDI Channels)"));
    track_subwindow_->resize(960, 480);
    track_subwindow_->show();

    inspector_dock_ = new QDockWidget(QStringLiteral("Block Inspector"), this);
    inspector_dock_->setAllowedAreas(Qt::RightDockWidgetArea | Qt::LeftDockWidgetArea);
    inspector_ = new BlockInspectorWidget(song_, inspector_dock_);
    inspector_dock_->setWidget(inspector_);
    inspector_dock_->setMinimumWidth(300);
    addDockWidget(Qt::RightDockWidgetArea, inspector_dock_);

    connect(track_matrix_, &TrackMatrixWidget::trackMuteToggled,
            this, [this](int ch, bool muted) { engine_.setChannelMute(static_cast<uint8_t>(ch), muted); });
    connect(track_matrix_, &TrackMatrixWidget::trackSoloToggled,
            this, [this](int ch, bool soloed) { engine_.setChannelSolo(static_cast<uint8_t>(ch), soloed); });
    connect(track_matrix_, &TrackMatrixWidget::cellSelected,
            this, &MainWindow::onCellSelected);
    connect(track_matrix_, &TrackMatrixWidget::songStructureChanged,
            this, &MainWindow::onSongModified);
    connect(track_matrix_, &TrackMatrixWidget::openPianoRollRequested,
            this, &MainWindow::openPianoRollForBlock);
    connect(track_matrix_, &TrackMatrixWidget::openTrackerRequested,
            this, &MainWindow::openTrackerForBlock);

    connect(inspector_, &BlockInspectorWidget::blockModified,
            this, &MainWindow::onBlockModified);
    connect(inspector_, &BlockInspectorWidget::bakeRequested,
            this, &MainWindow::onBakeRequested);

    // Trigger initial inspector load for currently selected cell.
    inspector_->inspectBlock(track_matrix_->selectedBlockId());
}

void MainWindow::openPianoRollForSelected() {
    openPianoRollForBlock(track_matrix_->selectedStep(),
                          track_matrix_->selectedChannel(),
                          track_matrix_->selectedBlockId());
}

void MainWindow::openTrackerForSelected() {
    openTrackerForBlock(track_matrix_->selectedStep(),
                        track_matrix_->selectedChannel(),
                        track_matrix_->selectedBlockId());
}

void MainWindow::openPianoRollForBlock(int step_idx, int channel, const QString& block_id) {
    if (block_id.isEmpty() || !song_.findBlock(block_id.toStdString())) {
        return;
    }

    if (!piano_roll_subwindow_) {
        piano_roll_ = new PianoRollWidget(
            song_, undo_stack_,
            [this](const QString& bid) { onBlockEditedUnified(bid); },
            this);
        connect(piano_roll_, &PianoRollWidget::previewNoteRequested,
                this, &MainWindow::onPreviewNote);
        piano_roll_subwindow_ = mdi_area_->addSubWindow(piano_roll_);
        piano_roll_subwindow_->setAttribute(Qt::WA_DeleteOnClose, false);
        piano_roll_subwindow_->resize(820, 440);
    }

    piano_roll_->setContext(block_id, step_idx, channel);
    piano_roll_subwindow_->setWindowTitle(
        QStringLiteral("Piano Roll — %1").arg(block_id));
    piano_roll_subwindow_->show();
    mdi_area_->setActiveSubWindow(piano_roll_subwindow_);
}

void MainWindow::openTrackerForBlock(int, int, const QString& block_id) {
    if (block_id.isEmpty() || !song_.findBlock(block_id.toStdString())) {
        return;
    }

    if (!tracker_subwindow_) {
        tracker_editor_ = new TrackerEditorWidget(
            song_, undo_stack_,
            [this](const QString& bid) { onBlockEditedUnified(bid); },
            this);
        connect(tracker_editor_, &TrackerEditorWidget::previewNoteRequested,
                this, &MainWindow::onPreviewNote);
        tracker_subwindow_ = mdi_area_->addSubWindow(tracker_editor_);
        tracker_subwindow_->setAttribute(Qt::WA_DeleteOnClose, false);
        tracker_subwindow_->resize(520, 460);
    }

    tracker_editor_->setBlock(block_id);
    tracker_subwindow_->setWindowTitle(
        QStringLiteral("Tracker Editor — %1").arg(block_id));
    tracker_subwindow_->show();
    mdi_area_->setActiveSubWindow(tracker_subwindow_);
}

void MainWindow::onBlockEditedUnified(const QString& block_id) {
    track_matrix_->refreshAll();
    if (inspector_->currentBlockId() == block_id) {
        inspector_->inspectBlock(block_id);
    }
    if (piano_roll_ && piano_roll_->blockId() == block_id) {
        piano_roll_->refreshFromBlock();
    }
    if (tracker_editor_ && tracker_editor_->blockId() == block_id) {
        tracker_editor_->refreshFromBlock();
    }
    recompileSongToEngine();
}

void MainWindow::recompileSongToEngine() {
    engine_.setBpm(song_.bpm);
    engine_.setSongKeyScale(song_.root_key, song_.scale);
    syncMuteSoloToEngine();
    engine_.setSequence(song_.compileToSequence(true));
}

void MainWindow::syncMuteSoloToEngine() {
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        engine_.setChannelMute(ch, song_.tracks[ch].mute);
        engine_.setChannelSolo(ch, song_.tracks[ch].solo);
    }
}

void MainWindow::rebuildLiveProcessorChain() {
    const bool live_enabled = live_in_check_->isChecked();
    engine_.setLiveInputEnabled(live_enabled);

    const int chord_val = live_chord_combo_->currentData().toInt();
    const int arp_val = live_arp_combo_->currentData().toInt();

    if (!live_enabled || (chord_val < 0 && arp_val < 0)) {
        engine_.setLiveProcessorChain(nullptr);
        return;
    }

    auto chain = std::make_unique<ProcessorChain>();
    if (chord_val >= 0) {
        ChordParams cp;
        cp.quality = static_cast<ChordQuality>(chord_val);
        cp.follow_song_scale = true;
        cp.root_key = song_.root_key;
        cp.scale = song_.scale;
        chain->add(std::make_unique<ChordGeneratorProcessor>(cp));
    }
    if (arp_val >= 0) {
        ArpParams ap;
        ap.mode = static_cast<ArpMode>(arp_val);
        ap.step_ticks = live_rate_combo_->currentData().toLongLong();
        ap.octaves = live_oct_spin_->value();
        ap.gate = 0.7;
        chain->add(std::make_unique<ArpeggiatorProcessor>(ap));
    }
    engine_.setLiveProcessorChain(std::move(chain));
}

int MainWindow::computePlayingStepIndex(Tick tick, Tick* step_local_tick_out) const noexcept {
    if (song_.steps.empty()) {
        if (step_local_tick_out) *step_local_tick_out = -1;
        return -1;
    }
    Tick accum = 0;
    for (size_t i = 0; i < song_.steps.size(); ++i) {
        const Tick step_len = song_.steps[i].length_ticks;
        if (tick < accum + step_len) {
            if (step_local_tick_out) *step_local_tick_out = tick - accum;
            return static_cast<int>(i);
        }
        accum += step_len;
    }
    if (step_local_tick_out) *step_local_tick_out = -1;
    return static_cast<int>(song_.steps.size() - 1);
}

void MainWindow::updateAlsaStatusMessage() {
    if (!backend_.isOpen()) {
        return;
    }
    backend_.refreshConnectionsFromAlsa();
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
        statusBar()->showMessage(
            QStringLiteral("ALSA Client %1 | Out -> %2")
                .arg(backend_.clientId())
                .arg(labels.join(QStringLiteral(", "))));
    } else {
        statusBar()->showMessage(
            QStringLiteral("ALSA Client %1 (Out %1:%2, In %1:%3) | Default SYXG100-Hybrid / MIDI In not found — click ALSA Ports to select MIDI Out.")
                .arg(backend_.clientId())
                .arg(backend_.outputPortId())
                .arg(backend_.inputPortId()));
    }
}

void MainWindow::onPlay() {
    engine_.play();
}

void MainWindow::onStop() {
    engine_.stop();
}

void MainWindow::onTogglePlay() {
    if (engine_.isPlaying()) {
        engine_.stop();
    } else {
        engine_.play();
    }
}

void MainWindow::onPanic() {
    engine_.panic();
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
    inspector_->inspectBlock(track_matrix_->selectedBlockId());
    if (piano_roll_) {
        piano_roll_->refreshFromBlock();
    }
}

void MainWindow::onOpenMidiPorts() {
    MidiPortsDialog dlg(backend_, this);
    dlg.exec();
    updateAlsaStatusMessage();
}

void MainWindow::applyLoadedSong(Song new_song, const QString& project_path, bool trigger_startup_sysex) {
    engine_.stop();
    undo_stack_->clear();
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

    track_matrix_->refreshAll();
    const QString sel = track_matrix_->selectedBlockId();
    inspector_->inspectBlock(sel);
    if (piano_roll_) {
        piano_roll_->setContext(sel, track_matrix_->selectedStep(), track_matrix_->selectedChannel());
    }
    if (tracker_editor_) {
        tracker_editor_->setBlock(sel);
    }
    recompileSongToEngine();

    if (trigger_startup_sysex && song_.auto_send_startup_sysex && !song_.startup_sysex.empty()) {
        sendProjectSysExNow();
    }
}

void MainWindow::onNewSong() {
    Song empty;
    empty.bpm = 120.0;
    empty.root_key = 0;
    empty.scale = ScaleType::Major;
    const size_t s0 = empty.addStep(4 * 4 * kPPQ, "Intro");
    auto& blk = empty.createBlock("B01", "Block 1", 0, 4 * kPPQ, 4);
    blk.addNote(0, 4 * kPPQ - 40, 60, 96);
    empty.setCell(s0, 0, "B01");
    applyLoadedSong(std::move(empty), QString());
    statusBar()->showMessage(QStringLiteral("Created new project."), 3000);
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
    if (!isSendingSysEx()) {
        statusBar()->showMessage(QStringLiteral("Loaded project: %1").arg(path), 4000);
    }
}

void MainWindow::onSaveProject() {
    if (current_project_path_.isEmpty()) {
        onSaveProjectAs();
        return;
    }
    std::string err;
    if (!ProjectSerializer::saveToFile(current_project_path_.toStdString(), song_, &err)) {
        QMessageBox::warning(this, QStringLiteral("Save Project Failed"), QString::fromStdString(err));
        return;
    }
    statusBar()->showMessage(QStringLiteral("Saved project: %1").arg(current_project_path_), 4000);
}

void MainWindow::onSaveProjectAs() {
    QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Save midiseq Project As"),
        current_project_path_.isEmpty() ? QStringLiteral("untitled.msq.json") : current_project_path_,
        QStringLiteral("midiseq Project (*.msq.json *.json);;All Files (*)"));
    if (path.isEmpty()) {
        return;
    }
    std::string err;
    if (!ProjectSerializer::saveToFile(path.toStdString(), song_, &err)) {
        QMessageBox::warning(this, QStringLiteral("Save Project Failed"), QString::fromStdString(err));
        return;
    }
    current_project_path_ = path;
    statusBar()->showMessage(QStringLiteral("Saved project: %1").arg(path), 4000);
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
    statusBar()->showMessage(QStringLiteral("Imported SMF: %1").arg(path), 4000);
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
    statusBar()->showMessage(QStringLiteral("Exported SMF Type 1: %1").arg(path), 4000);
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
    song_.startup_sysex = std::move(packets);
    statusBar()->showMessage(
        QStringLiteral("Embedded %1 SysEx packets (%2 bytes) into project. Save .msq.json to persist.")
            .arg(song_.startup_sysex.size())
            .arg(total_bytes),
        5000);
}

void MainWindow::onExportProjectSyx() {
    if (song_.startup_sysex.empty()) {
        statusBar()->showMessage(QStringLiteral("Project has no embedded startup SysEx."), 3000);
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
    if (!saveSyxFile(path.toStdString(), song_.startup_sysex, &err)) {
        QMessageBox::warning(this, QStringLiteral("Export .syx Failed"), QString::fromStdString(err));
        return;
    }
    statusBar()->showMessage(QStringLiteral("Exported project SysEx: %1").arg(path), 4000);
}

void MainWindow::onClearProjectSyx() {
    sysex_timer_->stop();
    sysex_tx_queue_.clear();
    sysex_tx_index_ = 0;
    song_.startup_sysex.clear();
    statusBar()->showMessage(QStringLiteral("Cleared embedded project SysEx."), 3000);
}

void MainWindow::sendProjectSysExNow() {
    if (!backend_.isOpen()) {
        statusBar()->showMessage(QStringLiteral("ALSA backend is not open."), 3000);
        return;
    }
    if (song_.startup_sysex.empty()) {
        statusBar()->showMessage(QStringLiteral("No embedded startup SysEx to send."), 3000);
        return;
    }
    // Always stop playback before transmitting large SysEx batches.
    engine_.stop();
    sysex_tx_queue_ = song_.startup_sysex;
    sysex_tx_index_ = 0;
    sysex_tx_bytes_ = 0;
    statusBar()->showMessage(
        QStringLiteral("Sending project SysEx (0/%1)...").arg(sysex_tx_queue_.size()));
    sysex_timer_->start(0);
}

void MainWindow::onSendNextSysExPacket() {
    if (!backend_.isOpen() || sysex_tx_index_ >= sysex_tx_queue_.size()) {
        const size_t count = sysex_tx_queue_.size();
        const size_t bytes = sysex_tx_bytes_;
        sysex_tx_queue_.clear();
        sysex_tx_index_ = 0;
        if (count > 0) {
            statusBar()->showMessage(
                QStringLiteral("Project SysEx sent (%1 packets, %2 bytes).")
                    .arg(count)
                    .arg(bytes),
                5000);
        }
        return;
    }

    const auto& pkt = sysex_tx_queue_[sysex_tx_index_];
    if (!backend_.sendSysEx(pkt, true)) {
        const size_t failed_at = sysex_tx_index_ + 1;
        sysex_tx_queue_.clear();
        sysex_tx_index_ = 0;
        statusBar()->showMessage(
            QStringLiteral("Failed sending SysEx packet %1.").arg(failed_at), 5000);
        return;
    }

    sysex_tx_bytes_ += pkt.size();
    ++sysex_tx_index_;
    const size_t total = sysex_tx_queue_.size();
    statusBar()->showMessage(
        QStringLiteral("Sending project SysEx (%1/%2)...").arg(sysex_tx_index_).arg(total));

    if (sysex_tx_index_ < total) {
        const int base_ms = std::clamp(song_.sysex_pacing_ms, 1, 50);
        const int delay_ms = base_ms + (pkt.size() > 1024 ? 2 : 0);
        sysex_timer_->start(delay_ms);
    } else {
        const size_t bytes = sysex_tx_bytes_;
        sysex_tx_queue_.clear();
        sysex_tx_index_ = 0;
        statusBar()->showMessage(
            QStringLiteral("Project SysEx sent (%1 packets, %2 bytes).")
                .arg(total)
                .arg(bytes),
            5000);
    }
}

void MainWindow::onSendSysExReset(SysExResetType type) {
    if (!backend_.isOpen()) {
        statusBar()->showMessage(QStringLiteral("ALSA backend is not open."), 3000);
        return;
    }
    const auto bytes = buildSysExReset(type);
    if (backend_.sendSysEx(bytes, true)) {
        statusBar()->showMessage(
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
    statusBar()->showMessage(QStringLiteral("Sent custom SysEx (%1 bytes)").arg(bytes.size()), 3000);
}

void MainWindow::onReloadDemoSong() {
    applyLoadedSong(buildDefaultDemoSong(bpm_spin_->value()), QString());
}

void MainWindow::onSendClockToggled(bool enabled) {
    engine_.setSendMidiClock(enabled);
}

void MainWindow::onMidiThruToggled(bool enabled) {
    engine_.setMidiThru(enabled);
}

void MainWindow::onLiveRackChanged() {
    rebuildLiveProcessorChain();
}

void MainWindow::onCellSelected(int, int, const QString& block_id) {
    inspector_->inspectBlock(block_id);
}

void MainWindow::onSongModified() {
    recompileSongToEngine();
}

void MainWindow::onBlockModified(const QString& block_id) {
    track_matrix_->refreshAll();
    if (piano_roll_ && piano_roll_->blockId() == block_id) {
        piano_roll_->refreshFromBlock();
    }
    if (tracker_editor_ && tracker_editor_->blockId() == block_id) {
        tracker_editor_->refreshFromBlock();
    }
    recompileSongToEngine();
}

void MainWindow::onBakeRequested(const QString& block_id) {
    MidiBlock* blk = song_.findBlock(block_id.toStdString());
    if (!blk || blk->processors().empty()) {
        return;
    }
    MidiBlock before = *blk;
    MidiBlock after = *blk;
    const ProcessorContext ctx{song_.bpm, 0, song_.root_key, song_.scale};
    after.bakeProcessorsInPlace(ctx);
    pushBlockEdit(undo_stack_, song_, block_id, std::move(before), std::move(after),
                  QStringLiteral("Bake Processors"),
                  [this](const QString& bid) { onBlockEditedUnified(bid); });
}

void MainWindow::onPreviewNote(uint8_t channel, uint8_t pitch, uint8_t velocity) {
    if (!backend_.isOpen()) {
        return;
    }
    backend_.sendDirect(MidiMessage::noteOn(channel, pitch, velocity), true);
    QPointer<MainWindow> guard(this);
    QTimer::singleShot(180, this, [guard, channel, pitch] {
        if (guard && guard->backend_.isOpen()) {
            guard->backend_.sendDirect(MidiMessage::noteOff(channel, pitch, 0), true);
        }
    });
}

void MainWindow::onPollTelemetry() {
    const Tick tick = engine_.currentTick();
    const auto bbt = formatBarBeatTick(tick);
    position_label_->setText(
        QStringLiteral(" Pos: %1 ").arg(QString::fromStdString(bbt)));
    active_notes_label_->setText(
        QStringLiteral(" Notes: %1 ").arg(static_cast<qulonglong>(engine_.activeNoteCount())));

    Tick step_local_tick = -1;
    const int step_idx = engine_.isPlaying() ? computePlayingStepIndex(tick, &step_local_tick) : -1;
    track_matrix_->updateLiveTelemetry(engine_.activeChannelMask(), step_idx);

    if (piano_roll_) {
        Tick pr_tick = -1;
        if (step_idx >= 0 && step_local_tick >= 0) {
            if (const auto* blk = song_.findBlock(piano_roll_->blockId().toStdString())) {
                pr_tick = (blk->length_ticks > 0) ? (step_local_tick % blk->length_ticks) : step_local_tick;
            }
        }
        piano_roll_->setPlayheadTick(pr_tick);
    }

    if (tracker_editor_) {
        Tick trk_tick = -1;
        if (step_idx >= 0 && step_local_tick >= 0) {
            if (const auto* blk = song_.findBlock(tracker_editor_->blockId().toStdString())) {
                trk_tick = (blk->length_ticks > 0) ? (step_local_tick % blk->length_ticks) : step_local_tick;
            }
        }
        tracker_editor_->setPlayheadTick(trk_tick);
    }

    MidiMessage msg;
    while (engine_.popMidiInMessage(msg)) {
        midi_in_label_->setText(QStringLiteral(" MIDI In: %1 ").arg(describeMidiMessageShort(msg)));
    }
}

}  // namespace midiseq::gui
