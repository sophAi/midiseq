#include "BlockStudioWidget.hpp"
#include "EventListWidget.hpp"
#include "GlobalAutomationWidget.hpp"
#include "HybridSynthsClient.hpp"
#include "MainWindow.hpp"
#include "PianoRollWidget.hpp"
#include "ProcessorEditorDialog.hpp"
#include "SettingsWidget.hpp"
#include "SongOverviewWidget.hpp"
#include "TooltipManager.hpp"
#include "TrackTimelineWidget.hpp"
#include "TrackerEditorWidget.hpp"
#include "UiThemeManager.hpp"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHeaderView>
#include <QHelpEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenu>
#include <QMouseEvent>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QToolBar>
#include <QToolButton>
#include <QUndoStack>
#include <QWheelEvent>

#include <iostream>

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                    \
    do {                                                                               \
        if (!(expr)) {                                                                 \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #expr "\n"; \
            ++g_failures;                                                              \
        }                                                                              \
    } while (false)

void pumpEventsMs(int ms) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QApplication::processEvents();
        QThread::msleep(5);
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QTemporaryDir isolated_cfg_dir;
    if (isolated_cfg_dir.isValid()) {
        qputenv("XDG_CONFIG_HOME", isolated_cfg_dir.path().toUtf8());
    }

    QApplication app(argc, argv);

    midiseq::gui::MainWindow window;
    window.show();
    pumpEventsMs(30);

    auto* tl = window.trackTimeline();
    auto* bs = window.blockStudio();
    auto* undo = window.undoStack();
    CHECK(tl != nullptr);
    CHECK(bs != nullptr);
    CHECK(undo != nullptr);
    CHECK(window.mdiArea()->viewMode() == QMdiArea::TabbedView);

    // 1. Default demo song migrated into free-placement Clips across 16 tracks
    CHECK(tl->trackRowCount() == 16);
    CHECK(tl->clipCount() > 0);
    CHECK(window.song().hasClips());

    // 2. Magnetic Snap on vs off
    tl->setSnapEnabled(true);
    tl->setSnapGridTicks(midiseq::kPPQ * 4);  // 1 Bar (3840)
    CHECK(tl->snapTick(4000) == 3840);
    tl->setSnapGridTicks(midiseq::kPPQ);      // 1/4 beat (960)
    CHECK(tl->snapTick(1500) == 960);
    tl->setSnapEnabled(false);
    CHECK(tl->snapTick(1500) == 1500);
    tl->setSnapEnabled(true);

    // 3. Add, move/resize, split, highlight shared, delete clip with Undo/Redo
    const int initial_clips = tl->clipCount();
    const uint64_t added_id = tl->addClipProgrammatic(4, QStringLiteral("DR1"), midiseq::kPPQ * 8, midiseq::kPPQ * 8);
    CHECK(added_id != 0);
    CHECK(tl->clipCount() == initial_clips + 1);
    CHECK(tl->highlightedBlockId() == QStringLiteral("DR1"));

    CHECK(tl->moveResizeClipProgrammatic(added_id, 5, midiseq::kPPQ * 12, midiseq::kPPQ * 8));
    CHECK(window.song().findClip(added_id)->track == 5);
    CHECK(window.song().findClip(added_id)->start_tick == midiseq::kPPQ * 12);

    const uint64_t right_id = tl->splitSelectedClipAt(midiseq::kPPQ * 16);
    CHECK(right_id != 0);
    CHECK(tl->clipCount() == initial_clips + 2);
    CHECK(window.song().findClip(added_id)->length_ticks == midiseq::kPPQ * 4);

    // Undo split, move, add
    undo->undo();
    CHECK(tl->clipCount() == initial_clips + 1);
    undo->undo();
    CHECK(window.song().findClip(added_id)->track == 4);
    undo->undo();
    CHECK(tl->clipCount() == initial_clips);

    // 4. Clone Unique on a clip creates a divergent block copy
    uint64_t arp_clip_id = 0;
    for (const auto& c : window.song().clips) {
        if (c.block_id == "ARP") {
            arp_clip_id = c.id;
            break;
        }
    }
    CHECK(arp_clip_id != 0);
    tl->selectClip(arp_clip_id);
    const size_t before_blocks = window.song().blocks.size();
    const QString cloned_id = tl->cloneSelectedClipUnique();
    CHECK(!cloned_id.isEmpty() && cloned_id != QStringLiteral("ARP"));
    CHECK(window.song().blocks.size() == before_blocks + 1);
    CHECK(tl->selectedBlockId() == cloned_id);
    CHECK(window.song().findBlock("ARP") != nullptr && !window.song().findBlock("ARP")->processors().empty());

    // Undo Clone Unique restores original clip reference and block map
    undo->undo();
    CHECK(window.song().blocks.size() == before_blocks);
    CHECK(tl->selectedBlockId() == QStringLiteral("ARP"));

    // 5. Switch workspaces cleanly (F1 Block Studio <-> F2 Timeline)
    window.openBlockStudio(QStringLiteral("ARP"));
    pumpEventsMs(20);
    CHECK(bs->selectedBlockId() == QStringLiteral("ARP"));
    window.openTrackTimeline();
    pumpEventsMs(20);

    // 5b. Single-channel 6-column table layout (Ch | Speaker | + | Name | Vol | Pan), always-on MIDI Thru follow, Melody Editor
    CHECK(window.engine().midiThru() == true);  // Default ON
    CHECK(tl->trackColumnCount() == 6);
    CHECK(tl->trackColumnHeader(0) == QStringLiteral("Ch"));
    CHECK(tl->trackColumnHeader(1).isEmpty());
    CHECK(tl->trackTable()->horizontalHeaderItem(1) != nullptr &&
          !tl->trackTable()->horizontalHeaderItem(1)->icon().isNull());
    CHECK(tl->trackColumnHeader(2) == QStringLiteral("+"));
    CHECK(tl->trackColumnHeader(3) == QStringLiteral("Name"));
    CHECK(tl->trackColumnHeader(4) == QStringLiteral("Vol"));
    CHECK(tl->trackColumnHeader(5) == QStringLiteral("Pan"));
    for (int col = 1; col < tl->trackColumnCount(); ++col) {
        CHECK(tl->trackColumnHeader(col) != QStringLiteral("R"));
        CHECK(tl->trackColumnHeader(col) != QStringLiteral("Ch"));
        CHECK(tl->trackColumnHeader(col) != QStringLiteral("M"));
        CHECK(tl->trackColumnHeader(col) != QStringLiteral("S"));
        CHECK(tl->trackColumnHeader(col) != QStringLiteral("Key+"));
    }

    auto* mel_pr = tl->melodyPianoRoll();
    auto* mel_trk = tl->melodyTrackerEditor();
    auto* mel_evt = tl->melodyEventList();
    auto* mel_tabs = tl->melodyTabs();
    CHECK(mel_pr != nullptr && mel_trk != nullptr && mel_evt != nullptr && mel_tabs != nullptr);
    CHECK(mel_pr->ghostNotesAllowed() == false);
    CHECK(mel_tabs->count() == 3);
    CHECK(mel_tabs->tabText(0) == QStringLiteral("Piano Roll"));
    CHECK(mel_tabs->tabText(1) == QStringLiteral("Tracker"));
    CHECK(mel_tabs->tabText(2) == QStringLiteral("Events"));

    // Selecting Track 2 (ch 1) binds BS1 to both Piano Roll and Tracker tabs and sets MIDI Thru channel to 1
    tl->selectTrack(1);
    CHECK(tl->selectedTrack() == 1);
    CHECK(window.engine().recordMonitorChannel() == 1);
    CHECK(tl->selectedBlockId() == QStringLiteral("BS1"));
    CHECK(mel_pr->blockId() == QStringLiteral("BS1"));
    CHECK(mel_trk->blockId() == QStringLiteral("BS1"));
    mel_tabs->setCurrentIndex(1);  // Switch to Tracker tab — upper 16 tracks stay intact
    pumpEventsMs(20);
    CHECK(tl->trackRowCount() == 16 && mel_trk->isVisible());
    mel_tabs->setCurrentIndex(0);
    pumpEventsMs(20);

    // Selecting empty Track 8 (ch 7) clears active clip and sets MIDI Thru channel to 7
    tl->selectTrack(7);
    CHECK(tl->selectedTrack() == 7);
    CHECK(window.engine().recordMonitorChannel() == 7);
    CHECK(mel_pr->clipId() == 0);
    pumpEventsMs(20);

    // Selecting Track 5 (ch 4) and creating a melody clip
    tl->selectTrack(4);
    CHECK(window.engine().recordMonitorChannel() == 4);
    const uint64_t mel_clip_id = tl->createNewMelodyClipProgrammatic(2, 0);
    CHECK(mel_clip_id != 0);
    const QString mel_bid = tl->selectedBlockId();
    CHECK(mel_pr->clipId() == mel_clip_id && mel_pr->blockId() == mel_bid);
    CHECK(mel_pr->clipStartTick() == 0);

    // Piano Roll Maximize / Restore toggle
    mel_pr->setMaximized(true);
    CHECK(mel_pr->isMaximized() && tl->isMelodyMaximized());
    pumpEventsMs(20);
    mel_pr->setMaximized(false);
    CHECK(!mel_pr->isMaximized() && !tl->isMelodyMaximized());
    pumpEventsMs(20);

    // Step Input while stopped (incoming ch 0 rewritten to selected ch 4)
    tl->setStepInputActive(true);
    CHECK(tl->isStepInputActive());
    tl->setStepCursorTick(0);
    tl->processRecordedMidiIn({0, midiseq::MidiMessage::noteOn(0, 64, 98)}, false);
    tl->processRecordedMidiIn({0, midiseq::MidiMessage::noteOn(0, 67, 102)}, false);
    {
        const auto* mblk = window.song().findBlock(mel_bid.toStdString());
        CHECK(mblk->notes().size() == 2);
        CHECK(mblk->notes()[0].channel == 4);
        CHECK(mblk->notes()[1].channel == 4);
    }
    CHECK(tl->stepCursorTick() == 2 * mel_pr->snapGridTicks());
    undo->undo();
    CHECK(window.song().findBlock(mel_bid.toStdString())->notes().size() == 1);
    undo->redo();
    CHECK(window.song().findBlock(mel_bid.toStdString())->notes().size() == 2);
    tl->setStepInputActive(false);

    // Live Record (Overdub, incoming ch 0 rewritten to selected ch 4) with single Undo commit
    // Regression: early NoteOn (140) quantized forward to 240 with NoteOff at 620 must keep
    // true performed duration (480 ticks), NOT truncated to 380 or 30 ticks!
    tl->setRecordReplaceMode(false);
    tl->setAutoQuantizeRecorded(true);
    tl->setLiveRecordArmed(true);
    CHECK(tl->isLiveRecordArmed());
    tl->processRecordedMidiIn({140, midiseq::MidiMessage::noteOn(0, 72, 110)}, true);
    tl->processRecordedMidiIn({500, midiseq::MidiMessage::pitchBend(0, 2048)}, true);
    tl->processRecordedMidiIn({500, midiseq::MidiMessage::cc(0, 74, 96)}, true);
    tl->processRecordedMidiIn({620, midiseq::MidiMessage::noteOff(0, 72, 0)}, true);
    tl->finalizeActiveLiveRecording();
    tl->setLiveRecordArmed(false);
    {
        const auto* mblk = window.song().findBlock(mel_bid.toStdString());
        CHECK(mblk != nullptr && mblk->notes().size() == 3);
        CHECK(mblk->notes()[2].channel == 4);
        CHECK(mblk->notes()[2].start_tick == 240);
        CHECK(mblk->notes()[2].duration_tick == 480);
        CHECK(mblk->hasPitchBend() && mblk->pitchBendEvents()[0].channel == 4);
        CHECK(mblk->hasCC(74) && mblk->ccEvents()[0].channel == 4);
    }
    pumpEventsMs(25);  // Paint integrated Melody Piano Roll with overlapping accompaniment Ghost Notes
    undo->undo();      // Single undo removes entire Live Record take
    {
        const auto* mblk = window.song().findBlock(mel_bid.toStdString());
        CHECK(mblk != nullptr && mblk->notes().size() == 2);
        CHECK(!mblk->hasPitchBend());
        CHECK(!mblk->hasCC(74));
    }

    // Arming Rec (Live) on an empty track auto-creates a melody clip on that channel (ch 6)
    tl->selectTrack(6);
    CHECK(mel_pr->clipId() == 0);
    tl->setLiveRecordArmed(true);
    const QString auto_bid = tl->selectedBlockId();
    CHECK(!auto_bid.isEmpty() && mel_pr->clipId() != 0);
    tl->processRecordedMidiIn({0, midiseq::MidiMessage::noteOn(0, 60, 100)}, true);
    tl->processRecordedMidiIn({480, midiseq::MidiMessage::noteOff(0, 60, 0)}, true);
    tl->finalizeActiveLiveRecording();
    tl->setLiveRecordArmed(false);
    {
        const auto* ablk = window.song().findBlock(auto_bid.toStdString());
        CHECK(ablk != nullptr && ablk->notes().size() == 1);
        CHECK(ablk->notes()[0].channel == 6);
    }

    // 5c. Piano Roll note duration -> compiled playback duration regression test
    {
        auto findNoteSpan = [](const midiseq::CompiledPlaybackBuffer& buf,
                               uint8_t ch,
                               uint8_t pitch) -> midiseq::Tick {
            bool have_on = false;
            midiseq::Tick on_tick = 0;
            for (const auto& ev : buf.events) {
                if (ev.msg.channel != ch || ev.msg.data1 != pitch) continue;
                if (!have_on && ev.msg.type == midiseq::MidiEventType::NoteOn && ev.msg.data2 > 0) {
                    on_tick = ev.tick;
                    have_on = true;
                } else if (have_on && ev.msg.type == midiseq::MidiEventType::NoteOff) {
                    return ev.tick - on_tick;
                }
            }
            return -1;
        };

        tl->selectTrack(3);  // Ch 4 (0-indexed 3)
        const uint64_t dur_clip = tl->createNewMelodyClipProgrammatic(2, 0);
        CHECK(dur_clip != 0);
        const QString dur_bid = tl->selectedBlockId();
        CHECK(!dur_bid.isEmpty());
        CHECK(mel_pr->blockId() == dur_bid);

        const uint64_t nid = mel_pr->addNoteProgrammatic(0, 240, 69, 100);
        CHECK(nid != 0);
        {
            const auto seq = window.song().compileToSequence(true);
            const auto buf = midiseq::CompiledPlaybackBuffer::compile(seq);
            CHECK(findNoteSpan(buf, 3, 69) == 240);
        }

        CHECK(mel_pr->resizeNoteProgrammatic(nid, 1920));
        {
            const auto seq = window.song().compileToSequence(true);
            const auto buf = midiseq::CompiledPlaybackBuffer::compile(seq);
            CHECK(findNoteSpan(buf, 3, 69) == 1920);
        }

        undo->undo();
        {
            const auto seq = window.song().compileToSequence(true);
            const auto buf = midiseq::CompiledPlaybackBuffer::compile(seq);
            CHECK(findNoteSpan(buf, 3, 69) == 240);
        }

        undo->redo();
        {
            const auto seq = window.song().compileToSequence(true);
            const auto buf = midiseq::CompiledPlaybackBuffer::compile(seq);
            CHECK(findNoteSpan(buf, 3, 69) == 1920);
        }

        // Mouse click + 1px jitter in Free snap mode must NOT shrink newly created note to 1 tick
        mel_pr->setSnapGridTicks(1);
        const auto scrolls = mel_pr->findChildren<QScrollArea*>();
        QWidget* note_canvas = nullptr;
        for (auto* sa : scrolls) {
            if (sa->widget() && (!note_canvas || sa->widget()->height() > note_canvas->height())) {
                note_canvas = sa->widget();
            }
        }
        CHECK(note_canvas != nullptr && note_canvas->height() > 1000);
        if (note_canvas) {
            const QPointF empty_pos(60.0 + 960.0 * 0.08, 24.0 + (127 - 72) * 14.0 + 7.0);
            const QPointF jitter_pos = empty_pos + QPointF(1.0, 0.0);
            QMouseEvent press(QEvent::MouseButtonPress, empty_pos, empty_pos,
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent move(QEvent::MouseMove, jitter_pos, jitter_pos,
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, jitter_pos, jitter_pos,
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(note_canvas, &press);
            QApplication::sendEvent(note_canvas, &move);
            QApplication::sendEvent(note_canvas, &release);

            const auto* dblk = window.song().findBlock(dur_bid.toStdString());
            CHECK(dblk != nullptr && dblk->notes().size() == 2);
            if (dblk && dblk->notes().size() == 2) {
                CHECK(dblk->notes()[1].duration_tick >= 120);
            }

            // Clicking an existing note without dragging must NOT push an undo command
            const int undo_before = undo->count();
            const QPointF hit_pos(60.0 + 40.0, 24.0 + (127 - 69) * 14.0 + 7.0);
            QMouseEvent p2(QEvent::MouseButtonPress, hit_pos, hit_pos,
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent r2(QEvent::MouseButtonRelease, hit_pos, hit_pos,
                           Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(note_canvas, &p2);
            QApplication::sendEvent(note_canvas, &r2);
            CHECK(undo->count() == undo_before);
        }
        mel_pr->setSnapGridTicks(midiseq::kPPQ / 4);

        // Regression: updateLiveTelemetry() updating ColAct LED must NEVER emit songStructureChanged
        int structure_signals = 0;
        const auto conn = QObject::connect(
            tl, &midiseq::gui::TrackTimelineWidget::songStructureChanged,
            &window, [&structure_signals] { ++structure_signals; });
        tl->updateLiveTelemetry(0x0001, 100);
        tl->updateLiveTelemetry(0x0000, 200);
        QObject::disconnect(conn);
        CHECK(structure_signals == 0);

        // Regression: sustained 1920-tick note (1000ms @ 120 BPM) on track 3 must remain active
        // across multiple 33ms onPollTelemetry() ticks and ColAct LED updates.
        window.flushPendingRecompile();
        window.engine().setPosition(0);
        window.engine().play();
        pumpEventsMs(60);
        CHECK(window.engine().activeNoteCount() >= 1);
        CHECK((window.engine().activeChannelMask() & (1u << 3)) != 0);
        pumpEventsMs(120);
        CHECK(window.engine().activeNoteCount() >= 1);
        CHECK((window.engine().activeChannelMask() & (1u << 3)) != 0);
        window.engine().stop();
        pumpEventsMs(60);
        CHECK(!window.engine().isPlaying());
        CHECK(window.engine().activeNoteCount() == 0);
    }

    // 5d. Transport icons, Bar-resolution Forward/Backward, Ruler positioning & persistent Position
    {
        window.seekToPosition(0);
        CHECK(window.playPauseAction() != nullptr);
        CHECK(window.rewindAction() != nullptr &&
              window.rewindAction()->shortcut() == QKeySequence(Qt::Key_W));
        CHECK(window.backwardAction() != nullptr &&
              window.backwardAction()->shortcut() == QKeySequence(Qt::Key_Comma));
        CHECK(window.forwardAction() != nullptr &&
              window.forwardAction()->shortcut() == QKeySequence(Qt::Key_Period));
        CHECK(window.transportPositionTick() == 0);
        CHECK(tl->playheadTick() == 0);

        // 1 Bar stepping
        tl->setSnapGridTicks(midiseq::kPPQ * 4);
        window.stepForward();
        CHECK(window.transportPositionTick() == midiseq::kPPQ * 4);
        CHECK(tl->playheadTick() == midiseq::kPPQ * 4);
        window.stepForward();
        CHECK(window.transportPositionTick() == midiseq::kPPQ * 8);
        window.stepBackward();
        CHECK(window.transportPositionTick() == midiseq::kPPQ * 4);

        // Rewind to Start (W) jumps straight to position 0
        window.rewindToStart();
        CHECK(window.transportPositionTick() == 0);
        CHECK(tl->playheadTick() == 0);
        window.stepForward();
        CHECK(window.transportPositionTick() == midiseq::kPPQ * 4);

        // Scheme Q2: W is no longer claimed by Tracker (released for window-level Rewind);
        // lower-octave note keys (e.g. Z..M) remain protected from window shortcuts.
        if (QWidget* trk_canvas = mel_trk->canvasWidget()) {
            QKeyEvent w_ev(QEvent::ShortcutOverride, Qt::Key_W, Qt::NoModifier);
            QApplication::sendEvent(trk_canvas, &w_ev);
            CHECK(!w_ev.isAccepted());
            QKeyEvent z_ev(QEvent::ShortcutOverride, Qt::Key_Z, Qt::NoModifier);
            QApplication::sendEvent(trk_canvas, &z_ev);
            CHECK(z_ev.isAccepted());
        }

        // 1/4 Bar stepping
        tl->setSnapGridTicks(midiseq::kPPQ);
        window.stepForward();
        CHECK(window.transportPositionTick() == midiseq::kPPQ * 5);
        window.stepBackward();
        CHECK(window.transportPositionTick() == midiseq::kPPQ * 4);

        // Melody Piano Roll & Tracker synchronize Position even while paused/stopped
        tl->selectTrack(1);  // BS1 starts at tick 0, 4 bars, LPB=2 -> 1 bar = 8 rows
        CHECK(tl->selectedBlockId() == QStringLiteral("BS1"));
        CHECK(mel_pr->playheadTick() == midiseq::kPPQ * 4);
        CHECK(mel_trk->playheadRow() == 8);

        // Ruler click positioning uses Bar resolution regardless of clip Snap toggle
        QWidget* tl_canvas = tl->timelineCanvasWidget();
        CHECK(tl_canvas != nullptr);
        if (tl_canvas) {
            const double ppt = tl->pixelsPerTick();
            tl->setSnapGridTicks(midiseq::kPPQ * 4);  // 1 Bar
            const QPointF bar3_near(midiseq::kPPQ * 8.2 * ppt, 10.0);
            QMouseEvent rp(QEvent::MouseButtonPress, bar3_near, bar3_near,
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent rr(QEvent::MouseButtonRelease, bar3_near, bar3_near,
                           Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(tl_canvas, &rp);
            QApplication::sendEvent(tl_canvas, &rr);
            CHECK(window.transportPositionTick() == midiseq::kPPQ * 8);

            tl->setSnapGridTicks(midiseq::kPPQ);  // 1/4 Bar
            const QPointF beat2_near(midiseq::kPPQ * 1.15 * ppt, 10.0);
            QMouseEvent rp2(QEvent::MouseButtonPress, beat2_near, beat2_near,
                            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent rr2(QEvent::MouseButtonRelease, beat2_near, beat2_near,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(tl_canvas, &rp2);
            QApplication::sendEvent(tl_canvas, &rr2);
            CHECK(window.transportPositionTick() == midiseq::kPPQ);
        }

        // Play/Pause toggle preserves Position when paused
        window.seekToPosition(0);
        window.togglePlayPause();
        pumpEventsMs(120);
        CHECK(window.engine().isPlaying());
        window.togglePlayPause();
        pumpEventsMs(60);
        CHECK(!window.engine().isPlaying());
        CHECK(window.transportPositionTick() > 0);
        CHECK(tl->playheadTick() == window.transportPositionTick());
        window.seekToPosition(0);
    }

    // 5e. Expandable Sub-Lanes, full-cell Track Table keyboard nav & 4-station Tab/Ctrl+Tab cycle
    {
        auto* tbl = tl->trackTable();
        CHECK(tbl != nullptr);
        tl->selectTrack(0, 0);
        CHECK(tl->trackRowCount() == 16);
        CHECK(!tl->isChannelExpanded(0));

        // Insert key on Track Table adds a Sub-Lane on Ch 1 and auto-expands
        tbl->setCurrentCell(0, 3);  // Name column of Ch 1
        QKeyEvent ins_ev(QEvent::KeyPress, Qt::Key_Insert, Qt::NoModifier);
        QApplication::sendEvent(tbl, &ins_ev);
        CHECK(tl->isChannelExpanded(0));
        CHECK(window.song().tracks[0].lane_count == 2);
        CHECK(tl->trackRowCount() == 17);
        CHECK(tl->selectedTrack() == 0 && tl->selectedLane() == 1);

        // PageUp collapses, PageDown expands
        QKeyEvent pgup_ev(QEvent::KeyPress, Qt::Key_PageUp, Qt::NoModifier);
        QApplication::sendEvent(tbl, &pgup_ev);
        CHECK(!tl->isChannelExpanded(0));
        CHECK(tl->trackRowCount() == 16);
        QKeyEvent pgdn_ev(QEvent::KeyPress, Qt::Key_PageDown, Qt::NoModifier);
        QApplication::sendEvent(tbl, &pgdn_ev);
        CHECK(tl->isChannelExpanded(0));
        CHECK(tl->trackRowCount() == 17);

        // Double-clicking ColCh (0) collapses/expands; double-clicking ColName (3) does NOT
        QMetaObject::invokeMethod(tbl, "cellDoubleClicked", Q_ARG(int, 0), Q_ARG(int, 0));
        CHECK(!tl->isChannelExpanded(0));
        QMetaObject::invokeMethod(tbl, "cellDoubleClicked", Q_ARG(int, 0), Q_ARG(int, 3));
        CHECK(!tl->isChannelExpanded(0));
        QMetaObject::invokeMethod(tbl, "cellDoubleClicked", Q_ARG(int, 0), Q_ARG(int, 0));
        CHECK(tl->isChannelExpanded(0));

        // Add a Melody clip on Ch 1 / Sub 1 overlapping Ch 1 / Main (CHG) -> both compile to ch 0
        tl->selectTrack(0, 1);
        const uint64_t sub_clip_id = tl->createNewMelodyClipProgrammatic(1, 0);
        CHECK(sub_clip_id != 0);
        CHECK(window.song().findClip(sub_clip_id)->track == 0);
        CHECK(window.song().findClip(sub_clip_id)->lane == 1);
        const QString sub_bid = tl->selectedBlockId();
        mel_pr->addNoteProgrammatic(0, 480, 84, 110);  // C6 distinct pitch on Sub 1

        auto countCh0Pitch = [&](uint8_t pitch) {
            const auto seq = window.song().compileToSequence(false);
            int cnt = 0;
            for (const auto& n : seq.notes) {
                if (n.channel == 0 && n.pitch == pitch) ++cnt;
            }
            return cnt;
        };
        const int main_notes_before = countCh0Pitch(60);
        CHECK(countCh0Pitch(84) == 1);
        CHECK(main_notes_before >= 1);

        // Pressing Enter on Sub 1's Status cell (row 1, col 1) mutes ONLY Sub 1
        tbl->setCurrentCell(1, 1);
        QKeyEvent ent_ev(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(tbl, &ent_ev);
        CHECK(window.song().isLaneMuted(0, 1));
        CHECK(tbl->item(1, 1)->text() == QStringLiteral("M"));
        CHECK(countCh0Pitch(84) == 0);
        CHECK(countCh0Pitch(60) == main_notes_before);
        // Pressing 'm' toggles Sub 1 back unmuted (Speaker icon)
        QKeyEvent m_sub_ev(QEvent::KeyPress, Qt::Key_M, Qt::NoModifier);
        QApplication::sendEvent(tbl, &m_sub_ev);
        CHECK(!window.song().isLaneMuted(0, 1));
        CHECK(tbl->item(1, 1)->text().isEmpty() && !tbl->item(1, 1)->icon().isNull());
        CHECK(countCh0Pitch(84) == 1);

        // Main row Status cell (row 0, col 1) cycles Normal -> M -> S -> Normal on Enter
        tbl->setCurrentCell(0, 1);
        CHECK(!window.song().tracks[0].mute && !window.song().tracks[0].solo);
        QKeyEvent cyc1(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(tbl, &cyc1);
        CHECK(window.song().tracks[0].mute && !window.song().tracks[0].solo);
        CHECK(tbl->item(0, 1)->text() == QStringLiteral("M"));
        QKeyEvent cyc2(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(tbl, &cyc2);
        CHECK(!window.song().tracks[0].mute && window.song().tracks[0].solo);
        CHECK(tbl->item(0, 1)->text() == QStringLiteral("S"));
        QKeyEvent cyc3(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(tbl, &cyc3);
        CHECK(!window.song().tracks[0].mute && !window.song().tracks[0].solo);
        CHECK(tbl->item(0, 1)->text().isEmpty() && !tbl->item(0, 1)->icon().isNull());

        // Main row 'm' and 's' shortcuts toggle directly and clear conflicting state
        QKeyEvent m_on(QEvent::KeyPress, Qt::Key_M, Qt::NoModifier);
        QApplication::sendEvent(tbl, &m_on);
        CHECK(window.song().tracks[0].mute && !window.song().tracks[0].solo);
        QKeyEvent s_on(QEvent::KeyPress, Qt::Key_S, Qt::NoModifier);
        QApplication::sendEvent(tbl, &s_on);
        CHECK(!window.song().tracks[0].mute && window.song().tracks[0].solo);
        QKeyEvent s_off(QEvent::KeyPress, Qt::Key_S, Qt::NoModifier);
        QApplication::sendEvent(tbl, &s_off);
        CHECK(!window.song().tracks[0].mute && !window.song().tracks[0].solo);

        // Double-clicking Status cell (col 1) must NOT collapse/expand Sub-Lanes
        CHECK(tl->isChannelExpanded(0));
        QMetaObject::invokeMethod(tbl, "cellDoubleClicked", Q_ARG(int, 0), Q_ARG(int, 1));
        CHECK(tl->isChannelExpanded(0));

        // Moving currentCell to Track 2 (now visual row 2 since Ch 1 is expanded) syncs Melody views
        tbl->setCurrentCell(2, 3);
        CHECK(tl->selectedTrack() == 1 && tl->selectedLane() == 0);
        CHECK(mel_pr->blockId() == QStringLiteral("BS1"));
        CHECK(mel_trk->blockId() == QStringLiteral("BS1"));

        // Pressing Delete on Sub 1 row (visual row 1) deletes Sub 1 & its clip; Undo restores both
        tbl->setCurrentCell(1, 3);
        QKeyEvent del_ev(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        QApplication::sendEvent(tbl, &del_ev);
        CHECK(window.song().tracks[0].lane_count == 1);
        CHECK(tl->trackRowCount() == 16);
        CHECK(window.song().findClip(sub_clip_id) == nullptr);
        undo->undo();
        CHECK(window.song().tracks[0].lane_count == 2);
        CHECK(tl->trackRowCount() == 17);
        CHECK(window.song().findClip(sub_clip_id) != nullptr);
        // Clean up sub_bid clip/lane for subsequent tests
        tl->removeSubLaneForChannel(0, 1);
        CHECK(window.song().tracks[0].lane_count == 1);
        (void)sub_bid;

        // Verify bare Tab / Ctrl+Tab / Shift+Tab no longer cycle panes;
        // instead Hold-Tab activates Focus Spotlight and Arrows / WASD perform 2D spatial navigation.
        using midiseq::gui::TrackTimelineWidget;
        tl->setGlobalAutoVisible(false);
        tl->setDrawerVisible(true);
        tl->focusPane(TrackTimelineWidget::FocusPane::TrackTable);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::TrackTable);

        auto sendTabKey = [&](QWidget* target, int key, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QKeyEvent ov_ev(QEvent::ShortcutOverride, key, mods);
            QApplication::sendEvent(target, &ov_ev);
            QKeyEvent ev(QEvent::KeyPress, key, mods);
            QApplication::sendEvent(target, &ev);
        };
        auto sendTabRelease = [&](QWidget* target, int key = Qt::Key_Tab, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QKeyEvent ev(QEvent::KeyRelease, key, mods);
            QApplication::sendEvent(target, &ev);
        };

        // Bare Tab press + release shows/hides spotlight without changing pane
        sendTabKey(tbl, Qt::Key_Tab, Qt::NoModifier);
        CHECK(window.isFocusSpotlightVisible());
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::TrackTable);
        sendTabRelease(tbl);
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::TrackTable);

        // Ctrl+Tab toggles Tracks / Blocks (and returns from Settings to Tracks);
        // Shift+Tab does NOT cycle panes or show spotlight.
        CHECK(!window.isBlocksWorkspaceActive());
        sendTabKey(tbl, Qt::Key_Tab, Qt::ControlModifier);
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(window.isBlocksWorkspaceActive());
        sendTabKey(&window, Qt::Key_Tab, Qt::ControlModifier);
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(!window.isBlocksWorkspaceActive());
        window.openSettings();
        pumpEventsMs(10);
        sendTabKey(&window, Qt::Key_Tab, Qt::ControlModifier);
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(!window.isBlocksWorkspaceActive());
        CHECK(window.mdiArea()->activeSubWindow() != nullptr &&
              window.mdiArea()->activeSubWindow()->widget() != window.settingsWidget());
        tl->focusPane(TrackTimelineWidget::FocusPane::TrackTable);
        sendTabKey(tbl, Qt::Key_Backtab, Qt::ShiftModifier);
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::TrackTable);

        // Hold-Tab + WASD / Arrows navigates spatially across Tracks panes
        sendTabKey(tbl, Qt::Key_Tab, Qt::NoModifier);
        CHECK(window.isFocusSpotlightVisible());
        sendTabKey(QApplication::focusWidget(), Qt::Key_D);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::ClipTimeline);
        sendTabKey(QApplication::focusWidget(), Qt::Key_D);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::ClipLibrary);
        sendTabKey(QApplication::focusWidget(), Qt::Key_W);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::SongOverview);
        sendTabKey(QApplication::focusWidget(), Qt::Key_S);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::ClipLibrary);
        sendTabKey(QApplication::focusWidget(), Qt::Key_S);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::MelodyPianoRoll);
        CHECK(mel_tabs->currentIndex() == 0);
        sendTabKey(QApplication::focusWidget(), Qt::Key_D);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::MelodyTracker);
        CHECK(mel_tabs->currentIndex() == 1);
        sendTabKey(QApplication::focusWidget(), Qt::Key_D);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::MelodyEvents);
        CHECK(mel_tabs->currentIndex() == 2);
        sendTabKey(QApplication::focusWidget(), Qt::Key_A);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::MelodyTracker);
        sendTabKey(QApplication::focusWidget(), Qt::Key_A);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::MelodyPianoRoll);
        sendTabKey(QApplication::focusWidget(), Qt::Key_W);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::ClipLibrary);
        sendTabKey(QApplication::focusWidget(), Qt::Key_Left);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::ClipTimeline);
        sendTabKey(QApplication::focusWidget(), Qt::Key_Left);
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::TrackTable);
        sendTabRelease(QApplication::focusWidget());
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::TrackTable);
    }

    // 6. Paced non-blocking project SysEx batch transmission while stopped
    //    (P0-3: Stop Gate + tiered END_BATCH cooldown + Panic/Cancel escape valve)
    window.song().setStartupSysEx({
        {0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7},
        {0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x7F, 0xF7},
    });
    window.sendProjectSysExNow();
    CHECK(!window.engine().isPlaying());
    pumpEventsMs(80);
    // Pure SYXG batch finished sending and entered 400 ms END_BATCH cooldown
    CHECK(window.isSysExCooldownActive());
    CHECK(window.isSendingSysEx());
    // Stop gate blocks Play during END_BATCH cooldown
    window.togglePlayPause();
    pumpEventsMs(20);
    CHECK(!window.engine().isPlaying());
    // Wait for 400 ms cooldown to complete
    pumpEventsMs(420);
    CHECK(!window.isSysExCooldownActive());
    CHECK(!window.isSendingSysEx());

    // VST-containing batch enters 900 ms cooldown, and Panic cancels it immediately
    window.song().setStartupSysEx({
        {0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x11, 0x00, 0x00, 0xF7},
        {0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x7F, 0xF7},
    });
    window.sendProjectSysExNow();
    pumpEventsMs(80);
    CHECK(window.isSysExCooldownActive());
    CHECK(window.isSendingSysEx());
    window.togglePlayPause();
    pumpEventsMs(20);
    CHECK(!window.engine().isPlaying());
    window.panicAction()->trigger();
    pumpEventsMs(20);
    CHECK(!window.isSysExCooldownActive());
    CHECK(!window.isSendingSysEx());

    // 7. Playback starts, rapid Hold-Tab + WASD/Arrows navigation during live telemetry stays safe,
    //    and stops cleanly with zero hanging notes
    window.engine().play();
    pumpEventsMs(80);
    CHECK(window.engine().isPlaying());
    {
        using midiseq::gui::TrackTimelineWidget;
        auto* tl = window.trackTimeline();
        tl->focusPane(TrackTimelineWidget::FocusPane::TrackTable);
        QKeyEvent tab_down(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
        QApplication::sendEvent(tl->trackTable(), &tab_down);
        const int seq[] = {
            Qt::Key_D, Qt::Key_D, Qt::Key_W, Qt::Key_S, Qt::Key_S,
            Qt::Key_D, Qt::Key_D, Qt::Key_Left, Qt::Key_Left, Qt::Key_Up,
            Qt::Key_Left, Qt::Key_Left
        };
        for (int k : seq) {
            QWidget* fw = QApplication::focusWidget();
            if (!fw) fw = tl->trackTable();
            QKeyEvent ov(QEvent::ShortcutOverride, k, Qt::NoModifier);
            QApplication::sendEvent(fw, &ov);
            QKeyEvent ev(QEvent::KeyPress, k, Qt::NoModifier);
            QApplication::sendEvent(fw, &ev);
            pumpEventsMs(12);
        }
        QKeyEvent tab_up(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier);
        QApplication::sendEvent(QApplication::focusWidget() ? QApplication::focusWidget() : tl->trackTable(), &tab_up);
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::TrackTable);
        CHECK(window.engine().isPlaying());

        // Regression test: painting Tracker tab on a channel with NO clip (stopped & playing)
        // must never crash (previously SIGSEGV in TrackerGridCanvas::paintEvent).
        tl->selectTrack(7, 0);
        auto* empty_trk = tl->melodyTrackerEditor();
        CHECK(empty_trk != nullptr && empty_trk->blockId().isEmpty());
        CHECK(empty_trk->rowCount() == 0);
        tl->focusPane(TrackTimelineWidget::FocusPane::MelodyTracker);
        pumpEventsMs(20);
        const QPixmap pm_playing = empty_trk->canvasWidget()->grab();
        CHECK(!pm_playing.isNull());
    }
    window.engine().stop();
    pumpEventsMs(60);
    {
        auto* empty_trk = window.trackTimeline()->melodyTrackerEditor();
        const QPixmap pm_stopped = empty_trk->canvasWidget()->grab();
        CHECK(!pm_stopped.isNull());
        CHECK(empty_trk->rowCount() == 0);
    }
    CHECK(!window.engine().isPlaying());
    CHECK(window.engine().activeNoteCount() == 0);

    // 8. Clip Library reorder (1-based ID sync) + Clip Timeline 3-mode keyboard editing (Scheme A)
    {
        using midiseq::gui::TrackTimelineWidget;
        auto* tl = window.trackTimeline();
        auto* undo = window.undoStack();
        tl->setSnapGridTicks(midiseq::kPPQ * 4);  // 1 Bar
        tl->setSnapEnabled(true);
        tl->focusPane(TrackTimelineWidget::FocusPane::ClipTimeline);
        pumpEventsMs(15);

        auto sendTlKey = [&](int key, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QKeyEvent ev(QEvent::KeyPress, key, mods);
            QApplication::sendEvent(tl->timelineCanvasWidget(), &ev);
        };

        // Reorder first library item down and verify 1-based IDs swap while Undo restores
        window.song().ensureBlockOrderConsistent();
        const QString first_bid = QString::fromStdString(window.song().block_order[0]);
        const QString second_bid = QString::fromStdString(window.song().block_order[1]);
        tl->stepDrawerSelection(-100);  // row 0
        CHECK(tl->currentDrawerBlockId() == first_bid);
        CHECK(tl->moveSelectedDrawerBlock(1));
        CHECK(window.song().displayIdForBlock(first_bid.toStdString()) == 2);
        CHECK(window.song().displayIdForBlock(second_bid.toStdString()) == 1);
        undo->undo();
        CHECK(window.song().displayIdForBlock(first_bid.toStdString()) == 1);
        CHECK(window.song().displayIdForBlock(second_bid.toStdString()) == 2);

        // Pick an empty track (Ch 11 / idx 10) and move cursor with arrows
        tl->selectTrack(10, 0);
        tl->setTimelineCursor(0, tl->trackTable()->currentRow());
        sendTlKey(Qt::Key_Right);
        CHECK(tl->timelineCursorTick() == midiseq::kPPQ * 4);

        // Keypad + / - cycles Clip Library selection
        const QString sel0 = tl->currentDrawerBlockId();
        sendTlKey(Qt::Key_Plus, Qt::KeypadModifier);
        CHECK(tl->currentDrawerBlockId() != sel0);
        const QString sel1 = tl->currentDrawerBlockId();
        sendTlKey(Qt::Key_Minus, Qt::KeypadModifier);
        CHECK(tl->currentDrawerBlockId() == sel0);

        // Keypad Ins inserts currently selected Library item (natural length 0)
        sendTlKey(Qt::Key_Plus, Qt::KeypadModifier);
        sendTlKey(Qt::Key_Insert, Qt::KeypadModifier);
        {
            const auto* c = window.song().findClip(tl->selectedClipId());
            CHECK(c != nullptr && c->track == 10 && c->start_tick == midiseq::kPPQ * 4);
            CHECK(QString::fromStdString(c->block_id) == sel1);
            CHECK(c->length_ticks == 0);
        }

        // Keypad . (NumLock ON) deletes clip WITHOUT triggering MainWindow Forward (.)
        const midiseq::Tick pos_before = window.transportPositionTick();
        sendTlKey(Qt::Key_Period, Qt::KeypadModifier);
        CHECK(window.transportPositionTick() == pos_before);
        int clips_at_ch10 = 0;
        for (const auto& c : window.song().clips) {
            if (c.track == 10 && c.start_tick == midiseq::kPPQ * 4) ++clips_at_ch10;
        }
        CHECK(clips_at_ch10 == 0);

        // Top-row 0 on empty cell creates a new 1-Bar Melody clip & adds it to Clip Library
        const int blocks_before_mel = static_cast<int>(window.song().block_order.size());
        sendTlKey(Qt::Key_0, Qt::NoModifier);
        const uint64_t mel_cid = tl->selectedClipId();
        const auto* mel_clip = window.song().findClip(mel_cid);
        CHECK(mel_clip != nullptr && mel_clip->track == 10 && mel_clip->length_ticks == 0);
        const auto* mel_blk = mel_clip ? window.song().findBlock(mel_clip->block_id) : nullptr;
        CHECK(mel_blk != nullptr && mel_blk->is_melody && mel_blk->length_ticks == midiseq::kPPQ * 4);
        CHECK(static_cast<int>(window.song().block_order.size()) == blocks_before_mel + 1);
        const int mel_disp_id = window.song().displayIdForBlock(mel_clip->block_id);
        CHECK(mel_disp_id >= 1);

        // Multi-digit numeric input overwrites occupied cell or inserts linked Melody clip on another cell
        sendTlKey(Qt::Key_Right);
        sendTlKey(Qt::Key_Return);  // Empty cell -> NumericInput mode
        CHECK(tl->timelineKbdMode() == TrackTimelineWidget::TimelineKbdMode::NumericInput);
        const QString id_str = QString::number(mel_disp_id);
        for (QChar ch : id_str) {
            sendTlKey(Qt::Key_0 + (ch.unicode() - '0'), Qt::NoModifier);
        }
        CHECK(tl->timelineNumericBuffer() == id_str);
        sendTlKey(Qt::Key_Return);
        CHECK(tl->timelineKbdMode() == TrackTimelineWidget::TimelineKbdMode::Navigate);
        {
            const auto* linked_c = window.song().findClip(tl->selectedClipId());
            CHECK(linked_c != nullptr && linked_c->start_tick == midiseq::kPPQ * 8);
            CHECK(linked_c->block_id == mel_clip->block_id);
        }

        // Typing ID 1 on an occupied cell removes covered clip and inserts Block #1 (natural length)
        const std::string bid_1 = window.song().blockIdForDisplayId(1);
        const uint64_t prev_cid = tl->selectedClipId();
        sendTlKey(Qt::Key_1, Qt::NoModifier);
        CHECK(tl->timelineKbdMode() == TrackTimelineWidget::TimelineKbdMode::NumericInput);
        sendTlKey(Qt::Key_Return);
        CHECK(window.song().findClip(prev_cid) == nullptr);
        {
            const auto* over_c = window.song().findClip(tl->selectedClipId());
            CHECK(over_c != nullptr && over_c->block_id == bid_1);
            CHECK(over_c->start_tick == midiseq::kPPQ * 8 && over_c->length_ticks == 0);
        }

        // Enter on occupied clip -> ClipMove mode; Keypad 6/2 (NumLock ON) moves; Enter commits single Undo
        sendTlKey(Qt::Key_Return);
        CHECK(tl->timelineKbdMode() == TrackTimelineWidget::TimelineKbdMode::ClipMove);
        const int undo_before_move = undo->index();
        sendTlKey(Qt::Key_6, Qt::KeypadModifier);  // Right 1 bar
        sendTlKey(Qt::Key_2, Qt::KeypadModifier);  // Down 1 row (Ch 11)
        {
            const auto* mc = window.song().findClip(tl->selectedClipId());
            CHECK(mc != nullptr && mc->start_tick == midiseq::kPPQ * 12 && mc->track == 11);
        }
        sendTlKey(Qt::Key_Return);
        CHECK(tl->timelineKbdMode() == TrackTimelineWidget::TimelineKbdMode::Navigate);
        CHECK(undo->index() == undo_before_move + 1);
        undo->undo();
        {
            const auto* mc = window.song().findClip(tl->selectedClipId());
            CHECK(mc != nullptr && mc->start_tick == midiseq::kPPQ * 8 && mc->track == 10);
        }

        // ClipMove + Escape cancels without adding Undo entry
        const int undo_pre_esc = undo->index();
        tl->selectTrack(10, 0);
        tl->setTimelineCursor(midiseq::kPPQ * 8, tl->trackTable()->currentRow());
        sendTlKey(Qt::Key_Return);
        CHECK(tl->timelineKbdMode() == TrackTimelineWidget::TimelineKbdMode::ClipMove);
        sendTlKey(Qt::Key_4, Qt::KeypadModifier);  // Left 1 bar
        sendTlKey(Qt::Key_Escape);
        CHECK(tl->timelineKbdMode() == TrackTimelineWidget::TimelineKbdMode::Navigate);
        CHECK(undo->index() == undo_pre_esc);
        {
            const auto* mc = window.song().findClip(tl->selectedClipId());
            CHECK(mc != nullptr && mc->start_tick == midiseq::kPPQ * 8);
        }
    }

    // 5g. Transport toolbar cleanup, Ctrl+, / Ctrl+. ±4 bars, editable Pos: & focus restore, ALSA port persistence
    {
        // Verify top Transport toolbar has NO "Notes:" label and NO "Block Studio" button,
        // while "ALSA Ports..." button exists.
        QToolBar* transport_tb = nullptr;
        for (auto* tb : window.findChildren<QToolBar*>()) {
            if (tb->windowTitle() == QStringLiteral("Transport")) {
                transport_tb = tb;
                break;
            }
        }
        CHECK(transport_tb != nullptr);
        if (transport_tb) {
            bool found_notes = false;
            for (auto* lbl : transport_tb->findChildren<QLabel*>()) {
                if (lbl->text().contains(QStringLiteral("Notes:"))) {
                    found_notes = true;
                }
            }
            CHECK(!found_notes);

            bool found_bs_btn = false;
            bool found_ports_btn = false;
            for (auto* btn : transport_tb->findChildren<QPushButton*>()) {
                if (btn->text() == QStringLiteral("Block Studio")) {
                    found_bs_btn = true;
                }
                if (btn->objectName() == QStringLiteral("alsaPortsButton") &&
                    btn->text() == QStringLiteral("ALSA Ports...")) {
                    found_ports_btn = true;
                }
            }
            CHECK(!found_bs_btn);
            CHECK(found_ports_btn);
        }

        // Verify parsePositionText for xx, xx:yy, xx:yy:zz, and invalid inputs
        midiseq::Tick parsed = -1;
        CHECK(midiseq::gui::MainWindow::parsePositionText(QStringLiteral("5"), parsed) &&
              parsed == 4 * 4 * midiseq::kPPQ);
        CHECK(midiseq::gui::MainWindow::parsePositionText(QStringLiteral("1"), parsed) && parsed == 0);
        CHECK(midiseq::gui::MainWindow::parsePositionText(QStringLiteral("0"), parsed) && parsed == 0);
        CHECK(midiseq::gui::MainWindow::parsePositionText(QStringLiteral("5:3"), parsed) &&
              parsed == (4 * 4 + 2) * midiseq::kPPQ);
        CHECK(midiseq::gui::MainWindow::parsePositionText(QStringLiteral("5:0"), parsed) &&
              parsed == 4 * 4 * midiseq::kPPQ);
        CHECK(midiseq::gui::MainWindow::parsePositionText(QStringLiteral("5:00"), parsed) &&
              parsed == 4 * 4 * midiseq::kPPQ);
        CHECK(midiseq::gui::MainWindow::parsePositionText(QStringLiteral("5:3:240"), parsed) &&
              parsed == (4 * 4 + 2) * midiseq::kPPQ + 240);
        CHECK(midiseq::gui::MainWindow::parsePositionText(QStringLiteral("003:02:480"), parsed) &&
              parsed == (2 * 4 + 1) * midiseq::kPPQ + 480);
        CHECK(!midiseq::gui::MainWindow::parsePositionText(QStringLiteral(""), parsed));
        CHECK(!midiseq::gui::MainWindow::parsePositionText(QStringLiteral("abc"), parsed));
        CHECK(!midiseq::gui::MainWindow::parsePositionText(QStringLiteral("-1"), parsed));
        CHECK(!midiseq::gui::MainWindow::parsePositionText(QStringLiteral("1:2:3:4"), parsed));

        // Verify Ctrl+. / Ctrl+, jump ±4 bars (16 * kPPQ)
        CHECK(window.backward4BarsAction() != nullptr &&
              window.backward4BarsAction()->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_Comma));
        CHECK(window.forward4BarsAction() != nullptr &&
              window.forward4BarsAction()->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_Period));
        window.seekToPosition(0);
        window.forward4BarsAction()->trigger();
        CHECK(window.transportPositionTick() == 16 * midiseq::kPPQ);
        window.backward4BarsAction()->trigger();
        CHECK(window.transportPositionTick() == 0);

        // Verify ; shortcut focuses Pos: input, Enter seeks and restores focus to exact pane/tab
        CHECK(window.focusPositionAction() != nullptr &&
              window.focusPositionAction()->shortcut() == QKeySequence(Qt::Key_Semicolon));
        QLineEdit* pos_edit = window.positionEdit();
        CHECK(pos_edit != nullptr);
        if (pos_edit) {
            // Verify NO "Live MIDI-In Rack" toolbar and NO "Live In" / "MIDI Thru" checkboxes
            bool found_live_tb = false;
            for (auto* tb : window.findChildren<QToolBar*>()) {
                if (tb->windowTitle() == QStringLiteral("Live MIDI-In Rack")) {
                    found_live_tb = true;
                }
            }
            CHECK(!found_live_tb);

            bool found_live_cb = false;
            bool found_thru_cb = false;
            for (auto* cb : window.findChildren<QCheckBox*>()) {
                if (cb->text() == QStringLiteral("Live In")) found_live_cb = true;
                if (cb->text() == QStringLiteral("MIDI Thru")) found_thru_cb = true;
            }
            CHECK(!found_live_cb);
            CHECK(!found_thru_cb);
            CHECK(window.engine().liveInputEnabled());
            CHECK(window.engine().midiThru());

            // Verify bottom statusBar is hidden (Option T1), top toolbar has Block + MIDI In + ALSA Ports button,
            // and the crowded ALSA Port status label was removed
            CHECK(window.statusBar()->isHidden());
            auto* top_tb = window.findChild<QToolBar*>();
            CHECK(top_tb != nullptr);
            auto* midi_in_lbl = top_tb ? top_tb->findChild<QLabel*>(QStringLiteral("midiInStatusLabel")) : nullptr;
            auto* alsa_lbl = top_tb ? top_tb->findChild<QLabel*>(QStringLiteral("alsaStatusLabel")) : nullptr;
            auto* block_lbl = top_tb ? top_tb->findChild<QLabel*>(QStringLiteral("activeBlockStatusLabel")) : nullptr;
            auto* ports_btn = top_tb ? top_tb->findChild<QPushButton*>(QStringLiteral("alsaPortsButton")) : nullptr;
            CHECK(alsa_lbl == nullptr);
            CHECK(midi_in_lbl != nullptr && block_lbl != nullptr && ports_btn != nullptr);
            CHECK(midi_in_lbl && midi_in_lbl->text().contains(QStringLiteral("MIDI In:")));

            // Verify Chord/Arp/Rate/Oct were removed from TrackTimelineWidget Melody row
            auto* chord_cb = tl->findChild<QComboBox*>(QStringLiteral("liveChordCombo"));
            auto* arp_cb = tl->findChild<QComboBox*>(QStringLiteral("liveArpCombo"));
            auto* rate_cb = tl->findChild<QComboBox*>(QStringLiteral("liveRateCombo"));
            auto* oct_sp = tl->findChild<QSpinBox*>(QStringLiteral("liveOctSpin"));
            CHECK(chord_cb == nullptr && arp_cb == nullptr && rate_cb == nullptr && oct_sp == nullptr);

            // (a) From ClipTimeline pane on Channel 2 (track 1, BS1 starts at tick 0)
            window.openTrackTimeline();
            tl->selectTrack(1, 0);
            tl->setSnapGridTicks(midiseq::kPPQ * 4);
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
            pumpEventsMs(30);
            QWidget* prev_clip = QApplication::focusWidget();
            CHECK(prev_clip != nullptr);
            window.focusPositionAction()->trigger();
            pumpEventsMs(20);
            CHECK(pos_edit->hasFocus());
            pos_edit->setText(QStringLiteral("3:2"));
            QKeyEvent ret_ev(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(pos_edit, &ret_ev);
            pumpEventsMs(20);
            CHECK(window.transportPositionTick() == (2 * 4 + 1) * midiseq::kPPQ);
            CHECK(pos_edit->text() == QStringLiteral("003:02:000"));
            CHECK(QApplication::focusWidget() == prev_clip);
            CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
            CHECK(tl->selectedTrack() == 1);
            CHECK(tl->timelineCursorTick() == 2 * 4 * midiseq::kPPQ);

            // (a2) From Melody Piano Roll on Channel 2 (BS1)
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);
            pumpEventsMs(20);
            window.focusPositionAction()->trigger();
            pumpEventsMs(20);
            CHECK(pos_edit->hasFocus());
            pos_edit->setText(QStringLiteral("2:3"));
            QKeyEvent ret_pr(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(pos_edit, &ret_pr);
            pumpEventsMs(20);
            CHECK(window.transportPositionTick() == (1 * 4 + 2) * midiseq::kPPQ);
            CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);
            CHECK(tl->selectedTrack() == 1);
            CHECK(tl->melodyPianoRoll()->cursorTick() == (1 * 4 + 2) * midiseq::kPPQ);

            // (b) From Melody Tracker tab on Channel 2 (BS1, LPB=2 -> 480 ticks/row):
            // first Enter moves cursor to 2:2 (4800 -> row 10), then Escape cancels without moving Pos
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyTracker);
            pumpEventsMs(30);
            QWidget* prev_trk = QApplication::focusWidget();
            CHECK(prev_trk != nullptr);
            CHECK(tl->melodyTabs()->currentIndex() == 1);
            window.focusPositionAction()->trigger();
            pumpEventsMs(20);
            CHECK(pos_edit->hasFocus());
            pos_edit->setText(QStringLiteral("2:2"));
            QKeyEvent ret_trk(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(pos_edit, &ret_trk);
            pumpEventsMs(20);
            CHECK(window.transportPositionTick() == (1 * 4 + 1) * midiseq::kPPQ);
            CHECK(tl->melodyTabs()->currentIndex() == 1);
            CHECK(tl->selectedTrack() == 1);
            CHECK(tl->melodyTrackerEditor()->cursorRow() == 10);

            window.focusPositionAction()->trigger();
            pumpEventsMs(20);
            CHECK(pos_edit->hasFocus());
            pos_edit->setText(QStringLiteral("9:1"));
            QKeyEvent esc_ev(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(pos_edit, &esc_ev);
            pumpEventsMs(20);
            CHECK(window.transportPositionTick() == (1 * 4 + 1) * midiseq::kPPQ);
            CHECK(pos_edit->text() == QStringLiteral("002:02:000"));
            CHECK(QApplication::focusWidget() == prev_trk);
            CHECK(tl->melodyTabs()->currentIndex() == 1);

            // (c) From Block Studio workspace
            window.openBlockStudio();
            pumpEventsMs(30);
            QWidget* prev_bs = QApplication::focusWidget();
            CHECK(prev_bs != nullptr);
            window.focusPositionAction()->trigger();
            pumpEventsMs(20);
            CHECK(pos_edit->hasFocus());
            pos_edit->setText(QStringLiteral("2"));
            QKeyEvent ret_ev2(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(pos_edit, &ret_ev2);
            pumpEventsMs(20);
            CHECK(window.transportPositionTick() == 4 * midiseq::kPPQ);
            CHECK(window.blockStudio()->isAncestorOf(QApplication::focusWidget()) ||
                  QApplication::focusWidget() == prev_bs);
            if (window.blockStudio()->pianoRoll() &&
                !window.blockStudio()->selectedBlockId().isEmpty()) {
                const auto* blk = window.song().findBlock(
                    window.blockStudio()->selectedBlockId().toStdString());
                if (blk && blk->length_ticks > 0) {
                    const midiseq::Tick exp_local = (4 * midiseq::kPPQ) % blk->length_ticks;
                    CHECK(window.blockStudio()->pianoRoll()->cursorTick() == exp_local);
                }
            }
            window.openTrackTimeline();
        }

        // Verify AlsaMidiBackend::findPortByName (exact & case-insensitive)
        {
            CHECK(std::string(midiseq::kDefaultSynthClientName) == "HybridSynths");
            std::vector<midiseq::AlsaPortInfo> sample_ports;
            sample_ports.push_back({128, 0, "HybridSynths", "MIDI In", 0});
            sample_ports.push_back({20, 0, "USB Keystation", "USB Keystation MIDI 1", 0});
            midiseq::AlsaPortInfo found;
            CHECK(midiseq::AlsaMidiBackend::findPortByName(
                sample_ports, "USB Keystation", "USB Keystation MIDI 1", found));
            CHECK(found.client_id == 20 && found.port_id == 0);
            CHECK(midiseq::AlsaMidiBackend::findPortByName(
                sample_ports, "hybridsynths", "midi in", found));
            CHECK(found.client_id == 128 && found.port_id == 0);
            CHECK(!midiseq::AlsaMidiBackend::findPortByName(
                sample_ports, "Missing", "Port", found));
        }

        // Verify saveMidiPortSettings / restoreMidiPortSettings round-trip on isolated temp INI
        {
            QTemporaryDir tmp_dir;
            CHECK(tmp_dir.isValid());
            const QString ini_path = tmp_dir.filePath(QStringLiteral("midiseq_test.ini"));
            QSettings test_settings(ini_path, QSettings::IniFormat);
            window.saveMidiPortSettings(test_settings);
            CHECK(test_settings.value(QStringLiteral("alsa/saved"), false).toBool());
            CHECK(test_settings.contains(QStringLiteral("alsa/last_out_clients")));
            CHECK(test_settings.contains(QStringLiteral("alsa/last_out_ports")));
            CHECK(test_settings.contains(QStringLiteral("alsa/last_in_clients")));
            CHECK(test_settings.contains(QStringLiteral("alsa/last_in_ports")));
            window.restoreMidiPortSettings(test_settings);
        }

        // 5h. Scheme B: SongOverviewWidget minimap, click-seek, drag-pan, edge-zoom
        {
            auto* ov = window.songOverview();
            CHECK(ov != nullptr);
            auto* ov_tb = window.findChild<QToolBar*>(QStringLiteral("songOverviewToolBar"));
            CHECK(ov_tb == nullptr);
            CHECK(tl->isAncestorOf(ov));
            CHECK(tl->topBarWidget() != nullptr);
            if (ov) {
                tl->notifyViewportChanged();
                pumpEventsMs(20);
                CHECK(ov->totalTicks() == tl->timelineTotalTicks());
                CHECK(ov->playheadTick() == window.transportPositionTick());

                const QPixmap shot = ov->grab();
                CHECK(!shot.isNull() && ov->height() == 32);

                // Focus preservation + click outside/inside viewport seeks Pos (Bar snapped)
                window.openTrackTimeline();
                tl->setSnapGridTicks(midiseq::kPPQ * 4);
                tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                pumpEventsMs(20);
                QWidget* focus_before = QApplication::focusWidget();
                CHECK(focus_before != nullptr);
                window.seekToPosition(0);

                // Ensure zoomed in so viewport box covers part of the song for pan & edge-zoom tests
                tl->setViewportTickRange(0, 8 * 4 * midiseq::kPPQ);
                pumpEventsMs(20);
                const int vx1 = ov->tickToX(ov->viewportStartTick());
                const int vx2 = ov->tickToX(ov->viewportEndTick());
                CHECK(vx2 > vx1 + 20);

                // Click outside viewport (near right half) seeks Pos and keeps focus
                const int outside_x = std::min(ov->width() - 6, vx2 + (ov->width() - vx2) / 2);
                const QPointF out_pt(outside_x, ov->height() / 2.0);
                QMouseEvent op(QEvent::MouseButtonPress, out_pt, out_pt,
                               Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent orl(QEvent::MouseButtonRelease, out_pt, out_pt,
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(ov, &op);
                QApplication::sendEvent(ov, &orl);
                pumpEventsMs(20);
                CHECK(window.transportPositionTick() > 0);
                CHECK(window.transportPositionTick() % (4 * midiseq::kPPQ) == 0);
                CHECK(QApplication::focusWidget() == focus_before);

                // Drag inside viewport box pans viewportStartTick()
                tl->setViewportTickRange(0, 6 * 4 * midiseq::kPPQ);
                pumpEventsMs(20);
                const midiseq::Tick start_before_pan = tl->viewportStartTick();
                const int pvx1 = ov->tickToX(ov->viewportStartTick());
                const int pvx2 = ov->tickToX(ov->viewportEndTick());
                const int mid_x = (pvx1 + pvx2) / 2;
                const int pan_to_x = std::min(ov->width() - 10, mid_x + 120);
                const QPointF pan_p1(mid_x, ov->height() / 2.0);
                const QPointF pan_p2(pan_to_x, ov->height() / 2.0);
                QMouseEvent pp(QEvent::MouseButtonPress, pan_p1, pan_p1,
                               Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent pm(QEvent::MouseMove, pan_p2, pan_p2,
                               Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent pr(QEvent::MouseButtonRelease, pan_p2, pan_p2,
                               Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(ov, &pp);
                QApplication::sendEvent(ov, &pm);
                QApplication::sendEvent(ov, &pr);
                pumpEventsMs(20);
                CHECK(tl->viewportStartTick() > start_before_pan);

                // Drag right edge handle inward zooms in (pixelsPerTick increases)
                tl->setViewportTickRange(0, 12 * 4 * midiseq::kPPQ);
                pumpEventsMs(20);
                const double ppt_before = tl->pixelsPerTick();
                const int rvx2 = ov->tickToX(ov->viewportEndTick());
                const int rvx1 = ov->tickToX(ov->viewportStartTick());
                const int zoom_target_x = rvx1 + (rvx2 - rvx1) / 2;
                const QPointF z_p1(rvx2, ov->height() / 2.0);
                const QPointF z_p2(zoom_target_x, ov->height() / 2.0);
                QMouseEvent zp(QEvent::MouseButtonPress, z_p1, z_p1,
                               Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent zm(QEvent::MouseMove, z_p2, z_p2,
                               Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent zr(QEvent::MouseButtonRelease, z_p2, z_p2,
                               Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(ov, &zp);
                QApplication::sendEvent(ov, &zm);
                QApplication::sendEvent(ov, &zr);
                pumpEventsMs(20);
                CHECK(tl->pixelsPerTick() > ppt_before);
            }
        }

        // 5i. Scheme 3: Left vertical tabs (Tracks/Blocks & Piano Roll/Tracker), compact #ID, bottom-center full block name
        {
            CHECK(window.mdiArea()->tabPosition() == QTabWidget::West);
            CHECK(tl->melodyTabs()->tabPosition() == QTabWidget::West);
            CHECK(bs->editorTabs()->tabPosition() == QTabWidget::West);

            bool found_tracks_tab = false;
            bool found_blocks_tab = false;
            for (auto* sub : window.mdiArea()->subWindowList()) {
                if (sub->windowTitle() == QStringLiteral("Tracks")) found_tracks_tab = true;
                if (sub->windowTitle() == QStringLiteral("Blocks")) found_blocks_tab = true;
            }
            CHECK(found_tracks_tab);
            CHECK(found_blocks_tab);
            CHECK(tl->melodyTabs()->tabText(0) == QStringLiteral("Piano Roll"));
            CHECK(tl->melodyTabs()->tabText(1) == QStringLiteral("Tracker"));
            CHECK(bs->editorTabs()->tabText(0) == QStringLiteral("Piano Roll"));
            CHECK(bs->editorTabs()->tabText(1) == QStringLiteral("Tracker"));

            // Select Channel 2 (BS1) in Tracks
            window.openTrackTimeline();
            tl->selectTrack(1, 0);
            pumpEventsMs(20);
            const QString bs1_bid = tl->selectedBlockId();
            const auto* bs1_blk = window.song().findBlock(bs1_bid.toStdString());
            CHECK(bs1_blk != nullptr);
            if (bs1_blk) {
                const int disp_id = window.song().displayIdForBlock(bs1_blk->id);
                CHECK(disp_id > 0);
                const QString expected_tag = QStringLiteral("#%1").arg(disp_id);
                CHECK(tl->melodyPianoRoll()->titleText() == expected_tag);
                CHECK(tl->melodyTrackerEditor()->titleText() == expected_tag);

                auto* center_lbl = window.activeBlockStatusLabel();
                CHECK(center_lbl != nullptr);
                CHECK(center_lbl &&
                      center_lbl->text().contains(expected_tag) &&
                      center_lbl->text().contains(QString::fromStdString(bs1_blk->name)));

                // Reorder Clip Library and confirm Piano Roll / Tracker / status bar #ID update dynamically
                if (auto* dlist = tl->findChild<QListWidget*>()) {
                    for (int i = 0; i < dlist->count(); ++i) {
                        if (dlist->item(i)->data(Qt::UserRole).toString() == bs1_bid) {
                            dlist->setCurrentRow(i);
                            break;
                        }
                    }
                    const int move_dir = (disp_id > 1) ? -1 : 1;
                    if (tl->moveSelectedDrawerBlock(move_dir)) {
                        pumpEventsMs(20);
                        const int new_id = window.song().displayIdForBlock(bs1_blk->id);
                        CHECK(new_id != disp_id);
                        const QString new_tag = QStringLiteral("#%1").arg(new_id);
                        CHECK(tl->melodyPianoRoll()->titleText() == new_tag);
                        CHECK(tl->melodyTrackerEditor()->titleText() == new_tag);
                        CHECK(center_lbl && center_lbl->text().contains(new_tag));
                        undo->undo();
                        pumpEventsMs(20);
                        CHECK(tl->melodyPianoRoll()->titleText() == expected_tag);
                    }
                }
            }

            // Empty channel shows (none) in bottom-center status bar and #-- in editors
            tl->selectTrack(7, 0);
            pumpEventsMs(20);
            CHECK(tl->melodyPianoRoll()->titleText() == QStringLiteral("#--"));
            CHECK(tl->melodyTrackerEditor()->titleText() == QStringLiteral("#--"));
            CHECK(window.activeBlockStatusLabel()->text().contains(QStringLiteral("(none)")));

            // Switching to Blocks workspace updates bottom-center status bar to Block Studio's selected block
            window.openBlockStudio(QStringLiteral("BS1"));
            pumpEventsMs(20);
            const QString b_sel = bs->selectedBlockId();
            if (const auto* b_blk = window.song().findBlock(b_sel.toStdString())) {
                CHECK(window.activeBlockStatusLabel()->text().contains(
                    QString::fromStdString(b_blk->name)));
            }
            window.openTrackTimeline();
        }

        // 5j. Wider Pos: box, prefix-free Loop inputs + [ / ] shortcuts + Enter/Esc focus return, ClipTimeline m/s
        {
            CHECK(window.positionEdit() != nullptr && window.positionEdit()->width() >= 132);
            QSpinBox* ls = tl->loopStartSpin();
            QSpinBox* le = tl->loopEndSpin();
            CHECK(ls != nullptr && le != nullptr);
            CHECK(ls->prefix().isEmpty());
            CHECK(le->prefix().isEmpty());
            CHECK(window.focusLoopStartAction() != nullptr &&
                  window.focusLoopStartAction()->shortcut() == QKeySequence(Qt::Key_BracketLeft));
            CHECK(window.focusLoopEndAction() != nullptr &&
                  window.focusLoopEndAction()->shortcut() == QKeySequence(Qt::Key_BracketRight));

            // From Melody Piano Roll on Track 2 -> [ -> type 3 -> Enter sets loop start to Bar 3 & restores focus
            window.openTrackTimeline();
            tl->selectTrack(1, 0);
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);
            pumpEventsMs(20);
            QWidget* pr_focus = QApplication::focusWidget();
            CHECK(pr_focus != nullptr);

            window.focusLoopStartAction()->trigger();
            pumpEventsMs(20);
            CHECK(ls->hasFocus() || ls->isAncestorOf(QApplication::focusWidget()));
            if (auto* inner = ls->findChild<QLineEdit*>()) {
                inner->setText(QStringLiteral("3"));
                QKeyEvent ret_ls(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QApplication::sendEvent(inner, &ret_ls);
            }
            pumpEventsMs(20);
            CHECK(window.song().loop_start_tick == 2 * 4 * midiseq::kPPQ);
            CHECK(QApplication::focusWidget() == pr_focus);
            CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);

            // ] -> type 7 -> Enter sets loop end to Bar 7 & restores focus
            window.focusLoopEndAction()->trigger();
            pumpEventsMs(20);
            CHECK(le->hasFocus() || le->isAncestorOf(QApplication::focusWidget()));
            if (auto* inner = le->findChild<QLineEdit*>()) {
                inner->setText(QStringLiteral("7"));
                QKeyEvent ret_le(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QApplication::sendEvent(inner, &ret_le);
            }
            pumpEventsMs(20);
            CHECK(window.song().loop_end_tick == 6 * 4 * midiseq::kPPQ);
            CHECK(QApplication::focusWidget() == pr_focus);

            // [ -> type 9 -> Escape cancels without altering loop start & restores focus
            window.focusLoopStartAction()->trigger();
            pumpEventsMs(20);
            if (auto* inner = ls->findChild<QLineEdit*>()) {
                inner->setText(QStringLiteral("9"));
                QKeyEvent esc_ls(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QApplication::sendEvent(inner, &esc_ls);
            }
            pumpEventsMs(20);
            CHECK(window.song().loop_start_tick == 2 * 4 * midiseq::kPPQ);
            CHECK(ls->value() == 3);
            CHECK(QApplication::focusWidget() == pr_focus);

            // 'm' and 's' in Clip Timeline Navigate mode toggle mute/solo on cursor row's channel
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
            tl->setTimelineCursor(0, 1);  // Track 2 (ch 1)
            CHECK(!window.song().tracks[1].mute && !window.song().tracks[1].solo);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_M));
            CHECK(window.song().tracks[1].mute && !window.song().tracks[1].solo);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_S));
            CHECK(!window.song().tracks[1].mute && window.song().tracks[1].solo);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_S));
            CHECK(!window.song().tracks[1].mute && !window.song().tracks[1].solo);
        }

        // 5k. Dynamic Overview bar-label step + Clip Library font zoom (Scheme B)
        {
            using midiseq::gui::SongOverviewWidget;
            CHECK(SongOverviewWidget::computeBarLabelStep(16, 1200, 30) == 1);
            CHECK(SongOverviewWidget::computeBarLabelStep(128, 1200, 36) == 4);
            CHECK(SongOverviewWidget::computeBarLabelStep(600, 1200, 36) == 32);
            CHECK(SongOverviewWidget::computeBarLabelStep(2000, 1200, 42) == 128);

            if (auto* ov = window.songOverview()) {
                ov->setViewportRange(0, 64 * 4 * midiseq::kPPQ, 2000 * 4 * midiseq::kPPQ);
                const QPixmap long_shot = ov->grab();
                CHECK(!long_shot.isNull());
                tl->notifyViewportChanged();
            }

            // Clip Library A-/A+ buttons removed; title enlarged; font zoom API & INI persistence intact
            auto* dec_btn = tl->findChild<QPushButton*>(QStringLiteral("clipLibraryFontDecBtn"));
            auto* inc_btn = tl->findChild<QPushButton*>(QStringLiteral("clipLibraryFontIncBtn"));
            CHECK(dec_btn == nullptr);
            CHECK(inc_btn == nullptr);
            auto* title_lbl = tl->findChild<QLabel*>(QStringLiteral("clipLibraryTitleLabel"));
            CHECK(title_lbl != nullptr && title_lbl->text() == QStringLiteral("Clip Library"));
            if (title_lbl) {
                CHECK(title_lbl->styleSheet().contains(QStringLiteral("14px")));
            }

            const int orig_px = tl->drawerFontSizePx();
            CHECK(orig_px >= midiseq::gui::TrackTimelineWidget::kMinDrawerFontPx &&
                  orig_px <= midiseq::gui::TrackTimelineWidget::kMaxDrawerFontPx);

            tl->setDrawerFontSizePx(15, false);
            CHECK(tl->drawerFontSizePx() == 15);
            tl->setDrawerFontSizePx(5, false);
            CHECK(tl->drawerFontSizePx() == midiseq::gui::TrackTimelineWidget::kMinDrawerFontPx);
            tl->setDrawerFontSizePx(99, false);
            CHECK(tl->drawerFontSizePx() == midiseq::gui::TrackTimelineWidget::kMaxDrawerFontPx);

            QTemporaryDir tmp_dir;
            CHECK(tmp_dir.isValid());
            QSettings font_settings(tmp_dir.filePath(QStringLiteral("font_test.ini")), QSettings::IniFormat);
            tl->setDrawerFontSizePx(16, false);
            tl->saveDrawerFontSize(font_settings);
            tl->setDrawerFontSizePx(11, false);
            CHECK(tl->drawerFontSizePx() == 11);
            tl->loadDrawerFontSize(font_settings);
            CHECK(tl->drawerFontSizePx() == 16);

            // Restore initial font size without touching user QSettings
            tl->setDrawerFontSizePx(orig_px, false);
        }

        // 5l. EventListWidget (Scheme B): #ID title, ticks Dur, parseTime/Pitch, Ins/Del/Undo, Filter, Show Alg, Thin, Pos sync
        {
            using midiseq::gui::EventListWidget;
            CHECK(EventListWidget::parseTimeText(QStringLiteral("2"), parsed) && parsed == 4 * midiseq::kPPQ);
            CHECK(EventListWidget::parseTimeText(QStringLiteral("2:3"), parsed) &&
                  parsed == (4 + 2) * midiseq::kPPQ);
            CHECK(EventListWidget::parseTimeText(QStringLiteral("1:02:240"), parsed) &&
                  parsed == midiseq::kPPQ + 240);
            uint8_t p_val = 0;
            CHECK(EventListWidget::parsePitchText(QStringLiteral("C4"), p_val) && p_val == 60);
            CHECK(EventListWidget::parsePitchText(QStringLiteral("F#3"), p_val) && p_val == 54);
            CHECK(EventListWidget::parsePitchText(QStringLiteral("72"), p_val) && p_val == 72);

            window.openTrackTimeline();
            tl->selectTrack(1, 0);  // BS1
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyEvents);
            pumpEventsMs(20);
            const QString bs1_bid = tl->selectedBlockId();
            const int bs1_disp = window.song().displayIdForBlock(bs1_bid.toStdString());
            CHECK(mel_evt->titleText() == QStringLiteral("#%1").arg(bs1_disp));
            CHECK(mel_evt->rowCount() > 0);
            CHECK(!mel_evt->grab().isNull());

            // Verify Dur column displays integer Ticks for Note rows
            const auto* first_item_dur = mel_evt->tableWidget()->item(0, 4);
            CHECK(first_item_dur != nullptr);

            // Verify Bank+PC parsing (0..127 program, -1 omitted MSB/LSB)
            int16_t b_msb = 0, b_lsb = 0;
            CHECK(EventListWidget::parseBankText(QStringLiteral("0:0"), b_msb, b_lsb) &&
                  b_msb == 0 && b_lsb == 0);
            CHECK(EventListWidget::parseBankText(QStringLiteral("64:2"), b_msb, b_lsb) &&
                  b_msb == 64 && b_lsb == 2);
            CHECK(EventListWidget::parseBankText(QStringLiteral("127:-"), b_msb, b_lsb) &&
                  b_msb == 127 && b_lsb == -1);
            CHECK(EventListWidget::parseBankText(QStringLiteral("-:1"), b_msb, b_lsb) &&
                  b_msb == -1 && b_lsb == 1);
            CHECK(EventListWidget::parseBankText(QStringLiteral("none"), b_msb, b_lsb) &&
                  b_msb == -1 && b_lsb == -1);

            // Insert Note, CC, Pitch Bend, and Bank+PC via Scheme 2 quick popup single keys N/C/P/B
            const size_t n_before = window.song().findBlock(bs1_bid.toStdString())->notes().size();
            auto triggerPopupKey = [&](int qt_key) {
                QMenu* m = mel_evt->createInsertMenu(mel_evt, false);
                QKeyEvent kev(QEvent::KeyPress, qt_key, Qt::NoModifier);
                QApplication::sendEvent(m, &kev);
                delete m;
            };
            triggerPopupKey(Qt::Key_N);
            CHECK(window.song().findBlock(bs1_bid.toStdString())->notes().size() == n_before + 1);
            triggerPopupKey(Qt::Key_C);
            triggerPopupKey(Qt::Key_P);
            triggerPopupKey(Qt::Key_B);
            CHECK(window.song().findBlock(bs1_bid.toStdString())->ccEvents().size() >= 1);
            CHECK(window.song().findBlock(bs1_bid.toStdString())->pitchBendEvents().size() >= 1);
            CHECK(window.song().findBlock(bs1_bid.toStdString())->bankProgramEvents().size() == 1);

            // Filter CC, PitchBend, Bank+PC, and inline-edit Bank+PC (0..127)
            mel_evt->setFilterKind(EventListWidget::FilterCC);
            CHECK(mel_evt->rowCount() >= 1);
            mel_evt->setFilterKind(EventListWidget::FilterPitchBend);
            CHECK(mel_evt->rowCount() >= 1);
            mel_evt->setFilterKind(EventListWidget::FilterBankProgram);
            CHECK(mel_evt->rowCount() == 1);
            CHECK(mel_evt->tableWidget()->item(0, 1)->text() == QStringLiteral("BPC"));
            mel_evt->tableWidget()->item(0, 2)->setText(QStringLiteral("64:3"));
            mel_evt->tableWidget()->item(0, 3)->setText(QStringLiteral("25"));
            CHECK(window.song().findBlock(bs1_bid.toStdString())->bankProgramEvents()[0].bank_msb == 64);
            CHECK(window.song().findBlock(bs1_bid.toStdString())->bankProgramEvents()[0].bank_lsb == 3);
            CHECK(window.song().findBlock(bs1_bid.toStdString())->bankProgramEvents()[0].program == 25);
            mel_evt->setFilterKind(EventListWidget::FilterAll);

            // Thin redundant CC events
            auto* b1 = window.song().findBlock(bs1_bid.toStdString());
            b1->setCCEvent(100, 1, 64);
            b1->setCCEvent(200, 1, 64);
            b1->setCCEvent(300, 1, 64);
            mel_evt->refreshFromBlock();
            CHECK(mel_evt->thinControllers());

            // Undo thin, BPC edits (2), BPC, PB, CC, Note back to clean BS1
            undo->undo();
            undo->undo();
            undo->undo();
            undo->undo();
            undo->undo();
            undo->undo();
            undo->undo();
            CHECK(window.song().findBlock(bs1_bid.toStdString())->notes().size() == n_before);
            CHECK(window.song().findBlock(bs1_bid.toStdString())->bankProgramEvents().empty());

            // Show Alg preview on ARP block inside Block Studio Events tab
            window.openBlockStudio(QStringLiteral("ARP"));
            pumpEventsMs(20);
            auto* bs_evt = bs->eventList();
            CHECK(bs_evt != nullptr);
            bs->focusPane(midiseq::gui::BlockStudioWidget::FocusPane::Events);
            pumpEventsMs(20);
            const int raw_rows = bs_evt->rowCount();
            bs_evt->setShowAlgorithmic(true);
            CHECK(bs_evt->rowCount() >= raw_rows);
            bs_evt->setShowAlgorithmic(false);

            // ; Pos jump syncs EventList cursor
            window.openTrackTimeline();
            tl->selectTrack(1, 0);
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyEvents);
            pumpEventsMs(20);
            window.focusPositionAction()->trigger();
            pumpEventsMs(15);
            window.positionEdit()->setText(QStringLiteral("2:1"));
            QKeyEvent ret_ev(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(window.positionEdit(), &ret_ev);
            pumpEventsMs(20);
            CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyEvents);
            CHECK(mel_evt->tableWidget()->currentRow() >= 0);

            // Event List Time parsing matches Pos: (xx, xx:yy, xx:yy:zzz) and inline edits move note
            CHECK(EventListWidget::parseTimeText(QStringLiteral("5"), parsed) &&
                  parsed == 4 * 4 * midiseq::kPPQ);
            CHECK(EventListWidget::parseTimeText(QStringLiteral("5:0"), parsed) &&
                  parsed == 4 * 4 * midiseq::kPPQ);
            CHECK(EventListWidget::parseTimeText(QStringLiteral("5:3"), parsed) &&
                  parsed == (4 * 4 + 2) * midiseq::kPPQ);
            CHECK(EventListWidget::parseTimeText(QStringLiteral("5:3:240"), parsed) &&
                  parsed == (4 * 4 + 2) * midiseq::kPPQ + 240);
            mel_evt->setFilterKind(EventListWidget::FilterNotes);
            if (mel_evt->rowCount() > 0) {
                const QString old_time = mel_evt->tableWidget()->item(0, 0)->text();
                mel_evt->tableWidget()->item(0, 0)->setText(QStringLiteral("2:3:120"));
                bool found_moved = false;
                for (const auto& n : window.song().findBlock(bs1_bid.toStdString())->notes()) {
                    if (n.start_tick == (4 + 2) * midiseq::kPPQ + 120) {
                        found_moved = true;
                        break;
                    }
                }
                CHECK(found_moved);
                undo->undo();
                mel_evt->refreshFromBlock();
                CHECK(mel_evt->tableWidget()->item(0, 0)->text() == old_time);
            }
            mel_evt->setFilterKind(EventListWidget::FilterAll);

            // Unified single-row Piano Roll toolbar (no Q/+Oct/-Oct/Del; Lane controls present)
            auto checkPrToolbar = [&](midiseq::gui::PianoRollWidget* pr) {
                CHECK(pr != nullptr);
                if (!pr) return;
                for (auto* btn : pr->findChildren<QPushButton*>()) {
                    CHECK(btn->text() != QStringLiteral("Q"));
                    CHECK(btn->text() != QStringLiteral("+Oct"));
                    CHECK(btn->text() != QStringLiteral("-Oct"));
                    CHECK(btn->text() != QStringLiteral("Del"));
                }
                CHECK(pr->findChild<QComboBox*>(QStringLiteral("pianoRollLaneCombo")) != nullptr);
                CHECK(pr->findChild<QComboBox*>(QStringLiteral("pianoRollDrawModeCombo")) != nullptr);
                CHECK(pr->findChild<QComboBox*>(QStringLiteral("pianoRollLaneResCombo")) != nullptr);
                CHECK(pr->findChild<QSpinBox*>(QStringLiteral("pianoRollMinDeltaSpin")) != nullptr);
                CHECK(pr->findChild<QPushButton*>(QStringLiteral("pianoRollCenterBtn")) != nullptr);
                CHECK(pr->findChild<QPushButton*>(QStringLiteral("pianoRollClearLaneBtn")) != nullptr);
            };
            checkPrToolbar(mel_pr);
            checkPrToolbar(bs->pianoRoll());
        }

        // 5m. Stage 1: Event List Font Zoom + Sync + Persistence (isolated QTemporaryDir)
        {
            using midiseq::gui::EventListWidget;
            auto* mel_evt = tl->melodyEventList();
            auto* bs_evt = bs->eventList();
            CHECK(mel_evt != nullptr && bs_evt != nullptr);
            if (mel_evt && bs_evt) {
                CHECK(mel_evt->findChild<QPushButton*>(QStringLiteral("eventListFontDecBtn")) != nullptr);
                CHECK(mel_evt->findChild<QPushButton*>(QStringLiteral("eventListFontIncBtn")) != nullptr);
                CHECK(bs_evt->findChild<QPushButton*>(QStringLiteral("eventListFontDecBtn")) != nullptr);
                CHECK(bs_evt->findChild<QPushButton*>(QStringLiteral("eventListFontIncBtn")) != nullptr);

                const int orig_px = mel_evt->fontSizePx();
                mel_evt->setFontSizePx(17, false);
                CHECK(mel_evt->fontSizePx() == 17);
                CHECK(bs_evt->fontSizePx() == 17);
                CHECK(mel_evt->tableWidget()->verticalHeader()->defaultSectionSize() == 27);

                bs_evt->setFontSizePx(2, false);
                CHECK(bs_evt->fontSizePx() == EventListWidget::kMinFontPx);
                CHECK(mel_evt->fontSizePx() == EventListWidget::kMinFontPx);

                mel_evt->setFontSizePx(99, false);
                CHECK(mel_evt->fontSizePx() == EventListWidget::kMaxFontPx);
                CHECK(bs_evt->fontSizePx() == EventListWidget::kMaxFontPx);

                QTemporaryDir tmp_dir;
                CHECK(tmp_dir.isValid());
                QSettings evt_settings(tmp_dir.filePath(QStringLiteral("evt_font.ini")), QSettings::IniFormat);
                mel_evt->setFontSizePx(18, false);
                mel_evt->saveFontSize(evt_settings);
                mel_evt->setFontSizePx(12, false);
                CHECK(mel_evt->fontSizePx() == 12);
                mel_evt->loadFontSize(evt_settings);
                CHECK(mel_evt->fontSizePx() == 18);

                // Restore without touching user QSettings
                mel_evt->setFontSizePx(orig_px, false);
                CHECK(bs_evt->fontSizePx() == orig_px);
            }
        }

        // 5n. Stage 1: Piano Roll Multi-Cell Range Selection + Locked Transform + PgUp(9)/PgDn(3)
        {
            window.openTrackTimeline();
            tl->selectTrack(4, 0);
            const uint64_t pr_clip = tl->createNewMelodyClipProgrammatic(2, 0);
            CHECK(pr_clip != 0);
            const QString pr_bid = QString::fromStdString(window.song().findClip(pr_clip)->block_id);
            mel_pr->setClipContext(pr_clip);
            mel_pr->setSnapGridTicks(midiseq::kPPQ / 2);  // 480 tick (1/8) grid for clean math
            auto* pr_blk = window.song().findBlock(pr_bid.toStdString());
            CHECK(pr_blk != nullptr);
            if (pr_blk) {
                // Pure cursor navigation: PgUp / Keypad 9 (+12), PgDn / Keypad 3 (-12)
                mel_pr->setKeyboardCursor(0, 60);
                CHECK(mel_pr->handleKeyInput(Qt::Key_PageUp, Qt::NoModifier));
                CHECK(mel_pr->cursorPitch() == 72);
                CHECK(mel_pr->handleKeyInput(Qt::Key_9, Qt::KeypadModifier));
                CHECK(mel_pr->cursorPitch() == 84);
                CHECK(mel_pr->handleKeyInput(Qt::Key_PageDown, Qt::NoModifier));
                CHECK(mel_pr->cursorPitch() == 72);
                CHECK(mel_pr->handleKeyInput(Qt::Key_3, Qt::KeypadModifier));
                CHECK(mel_pr->cursorPitch() == 60);
                CHECK(pr_blk->notes().empty());

                // Top-row 3 / 9 (without KeypadModifier) still insert notes with 3x/9x step duration
                CHECK(mel_pr->handleKeyInput(Qt::Key_3, Qt::NoModifier));
                CHECK(pr_blk->notes().size() == 1);
                CHECK(pr_blk->notes()[0].duration_tick == 3 * (midiseq::kPPQ / 2));
                undo->undo();
                CHECK(pr_blk->notes().empty());

                // Seed 3 notes: (0, 60), (480, 64), (960, 72) [outside range]
                const uint64_t n1 = mel_pr->addNoteProgrammatic(0, 480, 60, 80);
                const uint64_t n2 = mel_pr->addNoteProgrammatic(480, 480, 64, 90);
                const uint64_t n3 = mel_pr->addNoteProgrammatic(1920, 480, 72, 100);
                CHECK(n1 != 0 && n2 != 0 && n3 != 0);

                // Shift+Arrows range select covering (0..480) x (60..64)
                mel_pr->setKeyboardCursor(0, 60);
                CHECK(mel_pr->handleKeyInput(Qt::Key_Right, Qt::ShiftModifier));
                for (int i = 0; i < 4; ++i) {
                    CHECK(mel_pr->handleKeyInput(Qt::Key_Up, Qt::ShiftModifier));
                }
                CHECK(mel_pr->hasRangeSelection());

                // RangeSelect Del deletes both notes in a SINGLE Undo step
                const int u_del = undo->index();
                CHECK(mel_pr->handleKeyInput(Qt::Key_Delete, Qt::NoModifier));
                CHECK(!mel_pr->hasRangeSelection());
                CHECK(pr_blk->notes().size() == 1);
                CHECK(pr_blk->findNote(n3) != nullptr);
                CHECK(undo->index() == u_del + 1);
                undo->undo();
                CHECK(pr_blk->notes().size() == 3);

                // Mouse-drag marquee on empty canvas (>= 5px) must select range WITHOUT creating a note
                if (QWidget* nc = mel_pr->canvasWidget()) {
                    const double ppt = 0.08;
                    const QPointF p1(60.0 + 480.0 * ppt + 4.0, 24.0 + (127 - 66) * 14.0 + 7.0);
                    const QPointF p2(60.0 + 960.0 * ppt + 4.0, 24.0 + (127 - 58) * 14.0 + 7.0);
                    const size_t cnt_before = pr_blk->notes().size();
                    QMouseEvent mp(QEvent::MouseButtonPress, p1, p1, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent mm(QEvent::MouseMove, p2, p2, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent mr(QEvent::MouseButtonRelease, p2, p2, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QApplication::sendEvent(nc, &mp);
                    QApplication::sendEvent(nc, &mm);
                    QApplication::sendEvent(nc, &mr);
                    CHECK(mel_pr->hasRangeSelection());
                    CHECK(pr_blk->notes().size() == cnt_before);
                    mel_pr->clearRangeSelection();
                }

                // Enter on range enters Locked Transform Mode with both n1 and n2
                mel_pr->setRangeSelection(0, 60, 480, 64);
                CHECK(mel_pr->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(mel_pr->isNoteEditMode());
                CHECK(mel_pr->selectedNoteIds().size() == 2);

                // Locked Keypad 6/4/8/2 move both notes together
                CHECK(mel_pr->handleKeyInput(Qt::Key_6, Qt::KeypadModifier));
                CHECK(pr_blk->findNote(n1)->start_tick == 480);
                CHECK(pr_blk->findNote(n2)->start_tick == 960);
                CHECK(pr_blk->findNote(n3)->start_tick == 1920);
                CHECK(mel_pr->handleKeyInput(Qt::Key_8, Qt::KeypadModifier));
                CHECK(pr_blk->findNote(n1)->pitch == 61);
                CHECK(pr_blk->findNote(n2)->pitch == 65);
                CHECK(mel_pr->handleKeyInput(Qt::Key_4, Qt::KeypadModifier));
                CHECK(mel_pr->handleKeyInput(Qt::Key_2, Qt::KeypadModifier));
                CHECK(pr_blk->findNote(n1)->start_tick == 0 && pr_blk->findNote(n1)->pitch == 60);
                CHECK(pr_blk->findNote(n2)->start_tick == 480 && pr_blk->findNote(n2)->pitch == 64);

                // Locked Keypad 9 (PgUp) / Keypad 3 (PgDn) shift BOTH notes +12 / -12
                CHECK(mel_pr->handleKeyInput(Qt::Key_9, Qt::KeypadModifier));
                CHECK(pr_blk->findNote(n1)->pitch == 72);
                CHECK(pr_blk->findNote(n2)->pitch == 76);
                CHECK(pr_blk->findNote(n3)->pitch == 72);  // untouched
                CHECK(mel_pr->handleKeyInput(Qt::Key_3, Qt::KeypadModifier));
                CHECK(pr_blk->findNote(n1)->pitch == 60);
                CHECK(pr_blk->findNote(n2)->pitch == 64);

                // Locked Ins (Keypad 0) grows duration of BOTH; Del (Keypad .) shrinks duration of BOTH
                CHECK(mel_pr->handleKeyInput(Qt::Key_0, Qt::KeypadModifier));
                CHECK(pr_blk->findNote(n1)->duration_tick == 960);
                CHECK(pr_blk->findNote(n2)->duration_tick == 960);
                CHECK(mel_pr->handleKeyInput(Qt::Key_Period, Qt::KeypadModifier));
                CHECK(pr_blk->findNote(n1)->duration_tick == 480);
                CHECK(pr_blk->findNote(n2)->duration_tick == 480);

                // Locked + / - adjusts Velocity on BOTH notes
                mel_pr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::Velocity);
                CHECK(mel_pr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
                CHECK(pr_blk->findNote(n1)->velocity == 88);
                CHECK(pr_blk->findNote(n2)->velocity == 98);
                CHECK(mel_pr->handleKeyInput(Qt::Key_Minus, Qt::KeypadModifier));
                CHECK(pr_blk->findNote(n1)->velocity == 80);
                CHECK(pr_blk->findNote(n2)->velocity == 90);

                // Locked + / - in CC0 lane writes/updates CC0 at both locked start ticks
                mel_pr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::ControlChange, 0);
                CHECK(mel_pr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
                bool found_cc0_t0 = false, found_cc0_t480 = false;
                for (const auto& ev : pr_blk->ccEvents()) {
                    if (ev.cc_number == 0 && ev.tick == 0 && ev.value == 72) found_cc0_t0 = true;
                    if (ev.cc_number == 0 && ev.tick == 480 && ev.value == 72) found_cc0_t480 = true;
                }
                CHECK(found_cc0_t0 && found_cc0_t480);

                // Esc reverts ALL edits inside Locked Transform Mode
                CHECK(mel_pr->handleKeyInput(Qt::Key_Escape, Qt::NoModifier));
                CHECK(!mel_pr->isNoteEditMode());
                CHECK(pr_blk->ccEvents().empty());
                CHECK(pr_blk->findNote(n1)->pitch == 60 && pr_blk->findNote(n2)->pitch == 64);

                // Enter commits Locked Transform edits as a SINGLE Undo
                mel_pr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::Velocity);
                mel_pr->setRangeSelection(0, 60, 480, 64);
                CHECK(mel_pr->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(mel_pr->handleKeyInput(Qt::Key_9, Qt::KeypadModifier));
                const int u_commit = undo->index();
                CHECK(mel_pr->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(!mel_pr->isNoteEditMode());
                CHECK(undo->index() == u_commit + 1);
                CHECK(pr_blk->findNote(n1)->pitch == 72 && pr_blk->findNote(n2)->pitch == 76);
                undo->undo();
                CHECK(pr_blk->findNote(n1)->pitch == 60 && pr_blk->findNote(n2)->pitch == 64);

                // Backspace in Locked Transform Mode deletes ALL locked notes & exits (single Undo)
                mel_pr->setRangeSelection(0, 60, 480, 64);
                CHECK(mel_pr->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(mel_pr->isNoteEditMode());
                const int u_bs = undo->index();
                CHECK(mel_pr->handleKeyInput(Qt::Key_Backspace, Qt::NoModifier));
                CHECK(!mel_pr->isNoteEditMode());
                CHECK(pr_blk->notes().size() == 1);
                CHECK(pr_blk->findNote(n3) != nullptr);
                CHECK(undo->index() == u_bs + 1);
                undo->undo();
                CHECK(pr_blk->notes().size() == 3);
            }
            mel_pr->setSnapGridTicks(midiseq::kPPQ / 4);
        }

        // 5o. Stage 1: Clip Timeline Multi-Cell Range Selection + Locked ClipMove
        {
            window.openTrackTimeline();
            tl->setSnapGridTicks(4 * midiseq::kPPQ);  // 1 Bar snap
            const QString b_src = tl->currentDrawerBlockId();
            CHECK(!b_src.isEmpty());
            const midiseq::Tick start_t = 30 * 4 * midiseq::kPPQ;  // isolated empty area around Bar 31
            const uint64_t c1 = tl->addClipProgrammatic(6, b_src, start_t, 4 * midiseq::kPPQ, 0);
            const uint64_t c2 = tl->addClipProgrammatic(7, b_src, start_t + 4 * midiseq::kPPQ, 4 * midiseq::kPPQ, 0);
            CHECK(c1 != 0 && c2 != 0);

            // Shift+Arrows range select across 2 tracks and 2 bars
            tl->setTimelineCursor(start_t, 6);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Right, Qt::ShiftModifier));
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Down, Qt::ShiftModifier));
            CHECK(tl->hasTimelineRangeSelection());

            // RangeSelect Del deletes both clips in a single Undo
            const int u_tdel = undo->index();
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Delete, Qt::NoModifier));
            CHECK(!tl->hasTimelineRangeSelection());
            CHECK(window.song().findClip(c1) == nullptr);
            CHECK(window.song().findClip(c2) == nullptr);
            CHECK(undo->index() == u_tdel + 1);
            undo->undo();
            CHECK(window.song().findClip(c1) != nullptr);
            CHECK(window.song().findClip(c2) != nullptr);

            // Enter on range enters locked ClipMove with both clips
            tl->setTimelineRangeSelection(start_t, 6, start_t + 4 * midiseq::kPPQ, 7);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Return, Qt::NoModifier));
            CHECK(tl->timelineKbdMode() == midiseq::gui::TrackTimelineWidget::TimelineKbdMode::ClipMove);
            CHECK(tl->lockedMoveClipIds().size() == 2);

            // Keypad 6 (+1 bar) and Keypad 2 (+1 track) move BOTH clips together
            CHECK(tl->handleTimelineKeyInput(Qt::Key_6, Qt::KeypadModifier));
            CHECK(tl->handleTimelineKeyInput(Qt::Key_2, Qt::KeypadModifier));
            CHECK(window.song().findClip(c1)->start_tick == start_t + 4 * midiseq::kPPQ);
            CHECK(window.song().findClip(c2)->start_tick == start_t + 8 * midiseq::kPPQ);
            CHECK(window.song().findClip(c1)->track == 7);
            CHECK(window.song().findClip(c2)->track == 8);

            // Esc cancels and restores original clip positions
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Escape, Qt::NoModifier));
            CHECK(tl->timelineKbdMode() == midiseq::gui::TrackTimelineWidget::TimelineKbdMode::Navigate);
            CHECK(window.song().findClip(c1)->start_tick == start_t && window.song().findClip(c1)->track == 6);
            CHECK(window.song().findClip(c2)->start_tick == start_t + 4 * midiseq::kPPQ && window.song().findClip(c2)->track == 7);

            // Re-enter ClipMove, move right, Enter commits single Undo
            tl->setTimelineRangeSelection(start_t, 6, start_t + 4 * midiseq::kPPQ, 7);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Return, Qt::NoModifier));
            CHECK(tl->handleTimelineKeyInput(Qt::Key_6, Qt::KeypadModifier));
            const int u_tmv = undo->index();
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Return, Qt::NoModifier));
            CHECK(undo->index() == u_tmv + 1);
            CHECK(window.song().findClip(c1)->start_tick == start_t + 4 * midiseq::kPPQ);
            CHECK(window.song().findClip(c2)->start_tick == start_t + 8 * midiseq::kPPQ);
            undo->undo();
            CHECK(window.song().findClip(c1)->start_tick == start_t);
            CHECK(window.song().findClip(c2)->start_tick == start_t + 4 * midiseq::kPPQ);

            // Backspace while in ClipMove batch-deletes both locked clips in a single Undo
            tl->setTimelineRangeSelection(start_t, 6, start_t + 4 * midiseq::kPPQ, 7);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Return, Qt::NoModifier));
            const int u_tcdel = undo->index();
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Backspace, Qt::NoModifier));
            CHECK(tl->timelineKbdMode() == midiseq::gui::TrackTimelineWidget::TimelineKbdMode::Navigate);
            CHECK(window.song().findClip(c1) == nullptr);
            CHECK(window.song().findClip(c2) == nullptr);
            CHECK(undo->index() == u_tcdel + 1);
            undo->undo();
            CHECK(window.song().findClip(c1) != nullptr);
            CHECK(window.song().findClip(c2) != nullptr);

            // Locked ClipMove Keypad Del (.) / Ins (0) adjust playback length (min 1 bar .. max full natural length)
            {
                const midiseq::Tick kBar = 4 * midiseq::kPPQ;
                tl->selectTrack(8, 0);
                const uint64_t lc = tl->createNewMelodyClipProgrammatic(2, start_t + 16 * kBar);
                CHECK(lc != 0);
                auto* lclip = window.song().findClip(lc);
                CHECK(lclip != nullptr && lclip->length_ticks == 0);  // natural 2 bars
                tl->setTimelineCursor(start_t + 16 * kBar, 8);
                CHECK(tl->handleTimelineKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(tl->timelineKbdMode() == midiseq::gui::TrackTimelineWidget::TimelineKbdMode::ClipMove);

                // Keypad . (Del) shrinks 2 bars -> 1 bar; second press stays clamped at 1 bar
                CHECK(tl->handleTimelineKeyInput(Qt::Key_Period, Qt::KeypadModifier));
                CHECK(window.song().findClip(lc)->length_ticks == kBar);
                CHECK(tl->handleTimelineKeyInput(Qt::Key_Period, Qt::KeypadModifier));
                CHECK(window.song().findClip(lc)->length_ticks == kBar);

                // Keypad 0 (Ins) restores 1 bar -> full natural 2 bars (0); second press stays at natural length
                CHECK(tl->handleTimelineKeyInput(Qt::Key_0, Qt::KeypadModifier));
                CHECK(window.song().findClip(lc)->length_ticks == 0);
                CHECK(tl->handleTimelineKeyInput(Qt::Key_0, Qt::KeypadModifier));
                CHECK(window.song().findClip(lc)->length_ticks == 0);

                // Esc reverts length change
                CHECK(tl->handleTimelineKeyInput(Qt::Key_Period, Qt::KeypadModifier));
                CHECK(window.song().findClip(lc)->length_ticks == kBar);
                CHECK(tl->handleTimelineKeyInput(Qt::Key_Escape, Qt::NoModifier));
                CHECK(window.song().findClip(lc)->length_ticks == 0);

                // Re-lock, shrink, Enter commits single Undo
                CHECK(tl->handleTimelineKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(tl->handleTimelineKeyInput(Qt::Key_Period, Qt::KeypadModifier));
                const int u_len = undo->index();
                CHECK(tl->handleTimelineKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(undo->index() == u_len + 1);
                CHECK(window.song().findClip(lc)->length_ticks == kBar);
                undo->undo();
                CHECK(window.song().findClip(lc)->length_ticks == 0);

                // Remove synthetic 2-bar clip
                tl->setTimelineCursor(start_t + 16 * kBar, 8);
                tl->handleTimelineKeyInput(Qt::Key_Delete, Qt::NoModifier);
            }

            // Mouse-drag marquee on empty timeline grid selects range without adding clips or undo entries
            {
                QWidget* tl_canvas = tl->timelineCanvasWidget();
                CHECK(tl_canvas != nullptr);
                if (tl_canvas) {
                    const double ppt = tl->pixelsPerTick();
                    const int u_before = undo->count();
                    const size_t c_before = window.song().clips.size();
                    const QPointF p1((start_t + 8 * 4 * midiseq::kPPQ) * ppt + 4.0, 28.0 + 10 * 28.0 + 14.0);
                    const QPointF p2((start_t + 10 * 4 * midiseq::kPPQ) * ppt + 4.0, 28.0 + 11 * 28.0 + 14.0);
                    QMouseEvent mp(QEvent::MouseButtonPress, p1, p1, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent mm(QEvent::MouseMove, p2, p2, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent mr(QEvent::MouseButtonRelease, p2, p2, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QApplication::sendEvent(tl_canvas, &mp);
                    QApplication::sendEvent(tl_canvas, &mm);
                    QApplication::sendEvent(tl_canvas, &mr);
                    CHECK(tl->hasTimelineRangeSelection());
                    CHECK(undo->count() == u_before);
                    CHECK(window.song().clips.size() == c_before);
                    tl->clearTimelineRangeSelection();
                }
            }

            // Clean up synthetic clips
            tl->setTimelineRangeSelection(start_t, 6, start_t + 4 * midiseq::kPPQ, 7);
            tl->handleTimelineKeyInput(Qt::Key_Delete, Qt::NoModifier);
        }

        // 5p. Stage 2: Tracker 2D Range Selection + Locked Transform Mode
        {
            window.openTrackTimeline();
            tl->selectTrack(5, 0);
            const uint64_t trk_clip = tl->createNewMelodyClipProgrammatic(2, 0);
            CHECK(trk_clip != 0);
            const QString trk_bid = QString::fromStdString(window.song().findClip(trk_clip)->block_id);
            mel_trk->setBlock(trk_bid);
            auto* trk_blk = window.song().findBlock(trk_bid.toStdString());
            CHECK(trk_blk != nullptr);
            if (trk_blk) {
                const midiseq::Tick tpr = std::max<midiseq::Tick>(1, trk_blk->ticksPerRow());
                const midiseq::Tick short_dur = std::max<midiseq::Tick>(1, tpr / 2);
                const uint64_t t1 = trk_blk->addNote(0, short_dur, 60, 80);
                const uint64_t t2 = trk_blk->addNote(0, short_dur, 64, 90);
                const uint64_t t3 = trk_blk->addNote(tpr, short_dur, 67, 100);
                const uint64_t t_out = trk_blk->addNote(4 * tpr, short_dur, 72, 110);
                mel_trk->refreshFromBlock();

                // Shift+Down & Shift+Right create 2D selection (rows 0..1, cols 0..1)
                mel_trk->setCursor(0, 0, false);
                CHECK(mel_trk->handleKeyInput(Qt::Key_Down, Qt::ShiftModifier));
                CHECK(mel_trk->handleKeyInput(Qt::Key_Right, Qt::ShiftModifier));
                CHECK(mel_trk->hasRangeSelection());
                CHECK(mel_trk->selectionStartRow() == 0 && mel_trk->selectionEndRow() == 1);
                CHECK(mel_trk->selectionStartCol() == 0 && mel_trk->selectionEndCol() == 1);

                // Mouse click+drag across rows/cols on TrackerGridCanvas creates 2D selection
                if (QWidget* tc = mel_trk->canvasWidget()) {
                    const QPointF p1(44.0 + 10.0, 24.0 + 10.0);
                    const QPointF p2(44.0 + 112.0 + 10.0, 24.0 + 20.0 + 10.0);
                    QMouseEvent mp(QEvent::MouseButtonPress, p1, p1, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent mm(QEvent::MouseMove, p2, p2, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent mr(QEvent::MouseButtonRelease, p2, p2, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QApplication::sendEvent(tc, &mp);
                    QApplication::sendEvent(tc, &mm);
                    QApplication::sendEvent(tc, &mr);
                    CHECK(mel_trk->hasRangeSelection());
                    CHECK(mel_trk->selectionEndRow() == 1 && mel_trk->selectionEndCol() == 1);
                }

                // Del in RangeSelect clears all 3 notes in the 2D box as a SINGLE Undo
                const int u_td = undo->index();
                CHECK(mel_trk->handleKeyInput(Qt::Key_Delete, Qt::NoModifier));
                CHECK(!mel_trk->hasRangeSelection());
                CHECK(trk_blk->notes().size() == 1);
                CHECK(trk_blk->findNote(t_out) != nullptr);
                CHECK(undo->index() == u_td + 1);
                undo->undo();
                mel_trk->refreshFromBlock();
                CHECK(trk_blk->notes().size() == 4);

                // Enter enters Locked Transform Mode with the 3 notes inside rows 0..1, cols 0..1
                mel_trk->setRangeSelection(0, 0, 1, 1);
                CHECK(mel_trk->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(mel_trk->isLockedTransformMode());
                CHECK(mel_trk->lockedNoteIds().size() == 3);

                // Keypad 2 (Down) shifts all 3 locked notes down 1 row (+tpr), leaving t_out untouched
                CHECK(mel_trk->handleKeyInput(Qt::Key_2, Qt::KeypadModifier));
                CHECK(trk_blk->findNote(t1)->start_tick == tpr);
                CHECK(trk_blk->findNote(t2)->start_tick == tpr);
                CHECK(trk_blk->findNote(t3)->start_tick == 2 * tpr);
                CHECK(trk_blk->findNote(t_out)->start_tick == 4 * tpr);

                // Keypad 6/4 (+/-1 semi) and Keypad 9/3 (+/-12 semi), NO stray QWERTY notes
                CHECK(mel_trk->handleKeyInput(Qt::Key_6, Qt::KeypadModifier));
                CHECK(trk_blk->findNote(t1)->pitch == 61 && trk_blk->findNote(t2)->pitch == 65 && trk_blk->findNote(t3)->pitch == 68);
                CHECK(mel_trk->handleKeyInput(Qt::Key_4, Qt::KeypadModifier));
                CHECK(mel_trk->handleKeyInput(Qt::Key_9, Qt::KeypadModifier));
                CHECK(trk_blk->findNote(t1)->pitch == 72 && trk_blk->findNote(t2)->pitch == 76 && trk_blk->findNote(t3)->pitch == 79);
                CHECK(mel_trk->handleKeyInput(Qt::Key_3, Qt::KeypadModifier));
                CHECK(trk_blk->findNote(t1)->pitch == 60 && trk_blk->findNote(t2)->pitch == 64 && trk_blk->findNote(t3)->pitch == 67);
                CHECK(trk_blk->notes().size() == 4);

                // Keypad + / - adjust velocity of all 3 locked notes
                CHECK(mel_trk->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
                CHECK(trk_blk->findNote(t1)->velocity == 88 && trk_blk->findNote(t2)->velocity == 98 && trk_blk->findNote(t3)->velocity == 108);
                CHECK(mel_trk->handleKeyInput(Qt::Key_Minus, Qt::KeypadModifier));
                CHECK(trk_blk->findNote(t1)->velocity == 80 && trk_blk->findNote(t2)->velocity == 90 && trk_blk->findNote(t3)->velocity == 100);

                // Esc reverts all edits
                CHECK(mel_trk->handleKeyInput(Qt::Key_Escape, Qt::NoModifier));
                CHECK(!mel_trk->isLockedTransformMode());
                CHECK(trk_blk->findNote(t1)->start_tick == 0 && trk_blk->findNote(t3)->start_tick == tpr);

                // Re-enter, move, Enter commits SINGLE Undo
                mel_trk->setRangeSelection(0, 0, 1, 1);
                CHECK(mel_trk->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(mel_trk->handleKeyInput(Qt::Key_9, Qt::KeypadModifier));
                const int u_tc = undo->index();
                CHECK(mel_trk->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(!mel_trk->isLockedTransformMode());
                CHECK(undo->index() == u_tc + 1);
                CHECK(trk_blk->findNote(t1)->pitch == 72);
                undo->undo();
                mel_trk->refreshFromBlock();
                CHECK(trk_blk->findNote(t1)->pitch == 60);

                // Del while locked deletes all 3 locked notes in a SINGLE Undo & exits
                mel_trk->setRangeSelection(0, 0, 1, 1);
                CHECK(mel_trk->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                const int u_tld = undo->index();
                CHECK(mel_trk->handleKeyInput(Qt::Key_Period, Qt::KeypadModifier));
                CHECK(!mel_trk->isLockedTransformMode());
                CHECK(trk_blk->notes().size() == 1);
                CHECK(trk_blk->findNote(t_out) != nullptr);
                CHECK(undo->index() == u_tld + 1);
                undo->undo();
                mel_trk->refreshFromBlock();
                CHECK(trk_blk->notes().size() == 4);

                // Verify Keypad 2/3/6 in Navigate mode do NOT insert QWERTY notes
                mel_trk->setCursor(0, 0, false);
                CHECK(mel_trk->handleKeyInput(Qt::Key_2, Qt::KeypadModifier));
                CHECK(mel_trk->handleKeyInput(Qt::Key_3, Qt::KeypadModifier));
                CHECK(mel_trk->handleKeyInput(Qt::Key_6, Qt::KeypadModifier));
                CHECK(trk_blk->notes().size() == 4);
                CHECK(t1 != 0 && t2 != 0 && t3 != 0);
            }
        }

        // 5q. Stage 2: Event List Multi-Row Range Selection + Locked Transform Mode
        {
            using midiseq::gui::EventListWidget;
            auto* mel_evt = tl->melodyEventList();
            window.openTrackTimeline();
            tl->selectTrack(5, 0);
            const uint64_t ev_clip = tl->createNewMelodyClipProgrammatic(2, 0);
            CHECK(ev_clip != 0);
            const QString ev_bid = QString::fromStdString(window.song().findClip(ev_clip)->block_id);
            mel_evt->setBlock(ev_bid);
            mel_evt->setFilterKind(EventListWidget::FilterAll);
            auto* ev_blk = window.song().findBlock(ev_bid.toStdString());
            CHECK(ev_blk != nullptr && mel_evt != nullptr);
            if (ev_blk && mel_evt) {
                CHECK(mel_evt->tableWidget()->selectionMode() == QAbstractItemView::ExtendedSelection);
                const uint64_t e1 = ev_blk->addNote(0, 480, 60, 80);
                ev_blk->setCCEvent(240, 74, 50);
                const uint64_t e2 = ev_blk->addNote(480, 480, 64, 90);
                ev_blk->addNote(1920, 480, 72, 100);
                mel_evt->refreshFromBlock();
                CHECK(mel_evt->rowCount() == 4);

                // Multi-row Del deletes rows 0..2 in a single Undo
                mel_evt->selectRowRange(0, 2);
                const int u_ed = undo->index();
                CHECK(mel_evt->handleKeyInput(Qt::Key_Delete, Qt::NoModifier));
                CHECK(ev_blk->notes().size() == 1);
                CHECK(ev_blk->ccEvents().empty());
                CHECK(undo->index() == u_ed + 1);
                undo->undo();
                mel_evt->refreshFromBlock();
                CHECK(ev_blk->notes().size() == 3 && ev_blk->ccEvents().size() == 1);

                // Single-row Enter does NOT enter locked transform mode (preserves inline editing)
                mel_evt->selectRowRange(0, 0);
                mel_evt->handleKeyInput(Qt::Key_Return, Qt::NoModifier);
                CHECK(!mel_evt->isLockedTransformMode());

                // Multi-row Enter enters Locked Transform Mode with 2 notes + 1 CC
                mel_evt->selectRowRange(0, 2);
                CHECK(mel_evt->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(mel_evt->isLockedTransformMode());
                CHECK(mel_evt->lockedEventCount() == 3);

                // Keypad 2 / 8 shift ticks of all 3 locked events by +240 / -240
                CHECK(mel_evt->handleKeyInput(Qt::Key_2, Qt::KeypadModifier));
                CHECK(ev_blk->findNote(e1)->start_tick == 240);
                CHECK(!ev_blk->ccEvents().empty() && ev_blk->ccEvents()[0].tick == 480);
                CHECK(ev_blk->findNote(e2)->start_tick == 720);
                CHECK(mel_evt->handleKeyInput(Qt::Key_8, Qt::KeypadModifier));
                CHECK(ev_blk->findNote(e1)->start_tick == 0);
                CHECK(!ev_blk->ccEvents().empty() && ev_blk->ccEvents()[0].tick == 240);
                CHECK(ev_blk->findNote(e2)->start_tick == 480);

                // Keypad 6/4 & 9/3 shift pitch of locked notes (+/-1, +/-12)
                CHECK(mel_evt->handleKeyInput(Qt::Key_6, Qt::KeypadModifier));
                CHECK(ev_blk->findNote(e1)->pitch == 61 && ev_blk->findNote(e2)->pitch == 65);
                CHECK(mel_evt->handleKeyInput(Qt::Key_4, Qt::KeypadModifier));
                CHECK(mel_evt->handleKeyInput(Qt::Key_9, Qt::KeypadModifier));
                CHECK(ev_blk->findNote(e1)->pitch == 72 && ev_blk->findNote(e2)->pitch == 76);
                CHECK(mel_evt->handleKeyInput(Qt::Key_3, Qt::KeypadModifier));
                CHECK(ev_blk->findNote(e1)->pitch == 60 && ev_blk->findNote(e2)->pitch == 64);

                // + / - batch-adjust Note velocity AND CC value simultaneously
                CHECK(mel_evt->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
                CHECK(ev_blk->findNote(e1)->velocity == 88 && ev_blk->findNote(e2)->velocity == 98);
                CHECK(!ev_blk->ccEvents().empty() && ev_blk->ccEvents()[0].value == 58);
                CHECK(mel_evt->handleKeyInput(Qt::Key_Minus, Qt::KeypadModifier));
                CHECK(ev_blk->findNote(e1)->velocity == 80 && ev_blk->findNote(e2)->velocity == 90);
                CHECK(!ev_blk->ccEvents().empty() && ev_blk->ccEvents()[0].value == 50);

                // Esc reverts all edits cleanly
                CHECK(mel_evt->handleKeyInput(Qt::Key_2, Qt::KeypadModifier));
                CHECK(mel_evt->handleKeyInput(Qt::Key_Escape, Qt::NoModifier));
                CHECK(!mel_evt->isLockedTransformMode());
                CHECK(ev_blk->findNote(e1)->start_tick == 0 && !ev_blk->ccEvents().empty() && ev_blk->ccEvents()[0].tick == 240);

                // Re-enter, edit, Enter commits single Undo
                mel_evt->selectRowRange(0, 2);
                CHECK(mel_evt->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(mel_evt->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
                const int u_ec = undo->index();
                CHECK(mel_evt->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                CHECK(!mel_evt->isLockedTransformMode());
                CHECK(undo->index() == u_ec + 1);
                CHECK(ev_blk->findNote(e1)->velocity == 88 && !ev_blk->ccEvents().empty() && ev_blk->ccEvents()[0].value == 58);
                undo->undo();
                mel_evt->refreshFromBlock();
                CHECK(ev_blk->findNote(e1)->velocity == 80 && !ev_blk->ccEvents().empty() && ev_blk->ccEvents()[0].value == 50);

                // Del while locked deletes all 3 locked events in a single Undo & exits
                mel_evt->selectRowRange(0, 2);
                CHECK(mel_evt->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
                const int u_eld = undo->index();
                CHECK(mel_evt->handleKeyInput(Qt::Key_Period, Qt::KeypadModifier));
                CHECK(!mel_evt->isLockedTransformMode());
                CHECK(ev_blk->notes().size() == 1 && ev_blk->ccEvents().empty());
                CHECK(undo->index() == u_eld + 1);
                undo->undo();
                mel_evt->refreshFromBlock();
                CHECK(ev_blk->notes().size() == 3 && ev_blk->ccEvents().size() == 1);
            }
        }

        // 5r. Tracks Toolbar Cleanup + TooltipManager (Scheme A + Option 1) + Coverage Audit
        {
            // Verify + New Clip, Split, Del buttons removed from Tracks top toolbar
            bool found_new_clip = false, found_split = false, found_del = false, found_clone = false;
            bool found_melody = false, found_library = false;
            for (auto* btn : tl->findChildren<QPushButton*>(QString(), Qt::FindChildrenRecursively)) {
                if (mel_pr->isAncestorOf(btn) || mel_trk->isAncestorOf(btn) || tl->melodyEventList()->isAncestorOf(btn)) {
                    continue;
                }
                const QString txt = btn->text();
                if (txt == QStringLiteral("+ New Clip")) found_new_clip = true;
                if (txt == QStringLiteral("Split")) found_split = true;
                if (txt == QStringLiteral("Del")) found_del = true;
                if (txt == QStringLiteral("Clone Unique (c)")) found_clone = true;
                if (txt == QStringLiteral("Melody")) found_melody = true;
                if (txt == QStringLiteral("Library")) found_library = true;
            }
            CHECK(!found_new_clip);
            CHECK(!found_split);
            CHECK(!found_del);
            CHECK(!found_clone && found_melody && found_library);

            // Tip: delay spinbox relocated into Settings tab (absent from top transport toolbar)
            auto* tip_spin = window.tooltipDelaySpin();
            CHECK(tip_spin != nullptr);
            CHECK(window.settingsWidget() != nullptr);
            if (tip_spin) {
                CHECK(tip_spin->objectName() == QStringLiteral("tooltipDelaySpin"));
                CHECK(tip_spin->minimum() == 0.0 && tip_spin->maximum() == 5.0);
                CHECK(tip_spin->singleStep() == 0.5);
                CHECK(tip_spin->specialValueText() == QStringLiteral("Off"));
                if (window.settingsWidget()) {
                    CHECK(window.settingsWidget()->isAncestorOf(tip_spin));
                }
                for (auto* tb : window.findChildren<QToolBar*>()) {
                    CHECK(!tb->isAncestorOf(tip_spin));
                }
            }

            // TooltipManager delay, global 0/Off suppression, and isolated QTemporaryDir INI round-trip
            auto& mgr = midiseq::gui::TooltipManager::instance();
            const double orig_delay = mgr.delaySeconds();
            mgr.setDelaySeconds(1.5, false);
            CHECK(mgr.wakeUpDelayMs() == 1500);
            CHECK(qApp->style()->styleHint(QStyle::SH_ToolTip_WakeUpDelay) == 1500);

            mgr.setDelaySeconds(0.0, false);
            CHECK(mgr.isDisabled());
            if (tip_spin) {
                QHelpEvent tip_ev(QEvent::ToolTip, QPoint(5, 5), tip_spin->mapToGlobal(QPoint(5, 5)));
                CHECK(QApplication::sendEvent(tip_spin, &tip_ev));
                CHECK(tip_ev.isAccepted());
            }

            QTemporaryDir tmp_dir;
            CHECK(tmp_dir.isValid());
            QSettings tip_settings(tmp_dir.filePath(QStringLiteral("tip_test.ini")), QSettings::IniFormat);
            mgr.setDelaySeconds(2.5, false);
            mgr.saveToSettings(tip_settings);
            mgr.setDelaySeconds(0.5, false);
            CHECK(mgr.delaySeconds() == 0.5);
            mgr.loadFromSettings(tip_settings);
            CHECK(mgr.delaySeconds() == 2.5);
            mgr.setDelaySeconds(orig_delay, false);

            // Full tooltip coverage audit across all user-facing interactive controls inside MainWindow
            auto isQtInternalHelper = [](QWidget* w) {
                if (!w) return true;
                const QString oname = w->objectName();
                if (oname == QStringLiteral("qt_spinbox_lineedit") ||
                    oname == QStringLiteral("qt_toolbar_ext_button") ||
                    oname == QStringLiteral("qt_menubar_ext_button")) {
                    return true;
                }
                if (w->metaObject()->className() == QByteArray("QExpandingLineEdit")) {
                    return true;
                }
                if (auto* p = w->parentWidget()) {
                    if (qobject_cast<QTabBar*>(p) || qobject_cast<QAbstractSpinBox*>(p) ||
                        qobject_cast<QLineEdit*>(p) || qobject_cast<QMdiSubWindow*>(p)) {
                        return true;
                    }
                    if (p->metaObject()->className() == QByteArray("QToolBarExtension")) {
                        return true;
                    }
                }
                if (w->metaObject()->className() == QByteArray("QToolBarExtension")) {
                    return true;
                }
                return false;
            };
            int missing_tips = 0;
            auto checkAll = [&](auto widgets) {
                for (auto* w : widgets) {
                    if (isQtInternalHelper(w)) continue;
                    if (w->toolTip().isEmpty()) {
                        std::cerr << "[MISSING TOOLTIP] " << w->metaObject()->className()
                                  << " name=" << w->objectName().toStdString()
                                  << " text=" << w->property("text").toString().toStdString()
                                  << "\n";
                        ++missing_tips;
                    }
                }
            };
            checkAll(window.findChildren<QPushButton*>());
            checkAll(window.findChildren<QToolButton*>());
            checkAll(window.findChildren<QComboBox*>());
            checkAll(window.findChildren<QSpinBox*>());
            checkAll(window.findChildren<QDoubleSpinBox*>());
            checkAll(window.findChildren<QLineEdit*>());
            checkAll(window.findChildren<QCheckBox*>());
            CHECK(missing_tips == 0);
        }

        // 5s. Multi-Clip Clone Unique (Scheme 1: Group-Preserving, C key)
        {
            window.openTrackTimeline();
            tl->setSnapGridTicks(4 * midiseq::kPPQ);
            const midiseq::Tick kBar = 4 * midiseq::kPPQ;
            const midiseq::Tick base_t = 40 * kBar;

            const uint64_t c_a1 = tl->addClipProgrammatic(10, QStringLiteral("BS1"), base_t, kBar, 0);
            const uint64_t c_a2 = tl->addClipProgrammatic(11, QStringLiteral("BS1"), base_t, kBar, 0);
            tl->selectTrack(11, 0);
            const uint64_t c_mel = tl->createNewMelodyClipProgrammatic(1, base_t + kBar);
            const uint64_t c_out = tl->addClipProgrammatic(12, QStringLiteral("BS1"), base_t + 3 * kBar, kBar, 0);
            CHECK(c_a1 != 0 && c_a2 != 0 && c_mel != 0 && c_out != 0);
            const std::string orig_mel_bid = window.song().findClip(c_mel)->block_id;
            const size_t blocks_before = window.song().blocks.size();

            // 1) RangeSelect + C: 2x BS1 share ONE new block, 1x Melody gets ONE new block, outside BS1 untouched
            tl->setTimelineRangeSelection(base_t, 10, base_t + kBar, 11);
            const int u_clone = undo->index();
            CHECK(tl->handleTimelineKeyInput(Qt::Key_C, Qt::NoModifier));
            CHECK(!tl->hasTimelineRangeSelection());
            CHECK(undo->index() == u_clone + 1);
            CHECK(window.song().blocks.size() == blocks_before + 2);
            const std::string new_bs = window.song().findClip(c_a1)->block_id;
            const std::string new_mel = window.song().findClip(c_mel)->block_id;
            CHECK(new_bs != "BS1");
            CHECK(window.song().findClip(c_a2)->block_id == new_bs);
            CHECK(window.song().findClip(c_out)->block_id == "BS1");
            CHECK(new_mel != orig_mel_bid);
            CHECK(window.song().findBlock(new_mel) != nullptr && window.song().findBlock(new_mel)->is_melody);

            // Single Undo restores all clip refs and removes both cloned blocks
            undo->undo();
            CHECK(window.song().blocks.size() == blocks_before);
            CHECK(window.song().findClip(c_a1)->block_id == "BS1");
            CHECK(window.song().findClip(c_a2)->block_id == "BS1");
            CHECK(window.song().findClip(c_mel)->block_id == orig_mel_bid);

            // 2) Locked ClipMove + Move + C: commits move first, then clones as separate Undo
            tl->setTimelineRangeSelection(base_t, 10, base_t + kBar, 11);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_Return, Qt::NoModifier));
            CHECK(tl->timelineKbdMode() == midiseq::gui::TrackTimelineWidget::TimelineKbdMode::ClipMove);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_6, Qt::KeypadModifier));  // +1 bar
            const int u_mc = undo->index();
            CHECK(tl->handleTimelineKeyInput(Qt::Key_C, Qt::NoModifier));
            CHECK(tl->timelineKbdMode() == midiseq::gui::TrackTimelineWidget::TimelineKbdMode::Navigate);
            CHECK(undo->index() == u_mc + 2);  // move undo + clone undo
            CHECK(window.song().findClip(c_a1)->start_tick == base_t + kBar);
            CHECK(window.song().findClip(c_a1)->block_id != "BS1");
            CHECK(window.song().findClip(c_a1)->block_id == window.song().findClip(c_a2)->block_id);
            undo->undo();  // undo clone only
            CHECK(window.song().findClip(c_a1)->block_id == "BS1");
            CHECK(window.song().findClip(c_a1)->start_tick == base_t + kBar);
            undo->undo();  // undo move
            CHECK(window.song().findClip(c_a1)->start_tick == base_t);

            // 3) Single-cursor Navigate + C clones clip under cursor (even if selected_clip_id_ is different)
            tl->selectClip(c_a1);
            tl->setTimelineCursor(base_t + 3 * kBar, 12);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_C, Qt::NoModifier));
            CHECK(window.song().findClip(c_out)->block_id != "BS1");
            CHECK(window.song().findClip(c_a1)->block_id == "BS1");
            undo->undo();
            CHECK(window.song().findClip(c_out)->block_id == "BS1");

            // Clean up synthetic clips
            tl->setTimelineRangeSelection(base_t, 10, base_t + 3 * kBar, 12);
            tl->handleTimelineKeyInput(Qt::Key_Delete, Qt::NoModifier);
        }

        // 5t. 7-Level Zoom, Independent Tracks/Blocks Settings, Focus-Aware Ctrl+-/=/0, Ctrl+Wheel & Synced Row Height
        {
            QTemporaryDir tmp_dir;
            CHECK(tmp_dir.isValid());
            QSettings z_settings(tmp_dir.filePath(QStringLiteral("zoom_test.ini")), QSettings::IniFormat);

            // 1) 7-level Zoom presets & Tracks vs Blocks Piano Roll independence
            CHECK(tl->zoomLevelCount() == 7);
            CHECK(mel_pr->zoomLevelCount() == 7);
            CHECK(bs->pianoRoll()->zoomLevelCount() == 7);
            CHECK(mel_pr->zoomSettingsKey() != bs->pianoRoll()->zoomSettingsKey());
            CHECK(window.zoomInAction() != nullptr && window.zoomOutAction() != nullptr && window.zoomResetAction() != nullptr);

            const double orig_mel_ppt = mel_pr->pixelsPerTick();
            const double orig_bs_ppt = bs->pianoRoll()->pixelsPerTick();
            window.openTrackTimeline();
            tl->selectTrack(1, 0);  // Ensure an active clip (BS1) is bound so Melody editors are visible
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);
            pumpEventsMs(15);
            CHECK(window.handleContextualZoom(1, false));
            CHECK(mel_pr->pixelsPerTick() > orig_mel_ppt);
            CHECK(std::fabs(bs->pianoRoll()->pixelsPerTick() - orig_bs_ppt) < 1e-9);
            CHECK(window.handleContextualZoom(0, false));
            CHECK(std::fabs(mel_pr->pixelsPerTick() - midiseq::gui::PianoRollWidget::kDefaultZoomPpt) < 1e-9);

            // Clip Timeline 7-level zoom via Ctrl+= / Ctrl+0 reset
            tl->resetZoom(false);
            const double orig_tl_ppt = tl->pixelsPerTick();
            if (auto* vp = tl->timelineScrollArea()->viewport()) {
                QWheelEvent wh(QPointF(20, 20), QPointF(20, 20), QPoint(0, 0), QPoint(0, 120),
                               Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
                // Test non-persistent path via stepZoom/resetZoom to avoid touching user config
                (void)wh;
                tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                pumpEventsMs(15);
                CHECK(window.handleContextualZoom(1, false));
                CHECK(tl->pixelsPerTick() > orig_tl_ppt);
                CHECK(window.handleContextualZoom(1, false));
                CHECK(window.handleContextualZoom(1, false));
                CHECK(std::fabs(tl->pixelsPerTick() - 0.075) < 1e-6);  // 300%
                CHECK(window.handleContextualZoom(0, false));
                CHECK(std::fabs(tl->pixelsPerTick() - midiseq::gui::TrackTimelineWidget::kDefaultZoomPpt) < 1e-6);
                (void)vp;
            }

            // Isolated INI round-trip for Clip Timeline, Tracks Piano Roll, Blocks Piano Roll
            tl->setZoomPixelsPerTick(0.05, false);
            mel_pr->setZoomPixelsPerTick(0.16, false);
            bs->pianoRoll()->setZoomPixelsPerTick(0.02, false);
            tl->saveZoomSetting(z_settings);
            mel_pr->saveZoomSetting(z_settings);
            bs->pianoRoll()->saveZoomSetting(z_settings);
            tl->resetZoom(false);
            mel_pr->resetZoom(false);
            bs->pianoRoll()->resetZoom(false);
            tl->loadZoomSetting(z_settings);
            mel_pr->loadZoomSetting(z_settings);
            bs->pianoRoll()->loadZoomSetting(z_settings);
            CHECK(std::fabs(tl->pixelsPerTick() - 0.05) < 1e-6);
            CHECK(std::fabs(mel_pr->pixelsPerTick() - 0.16) < 1e-6);
            CHECK(std::fabs(bs->pianoRoll()->pixelsPerTick() - 0.02) < 1e-6);
            tl->setZoomPixelsPerTick(orig_tl_ppt, false);
            mel_pr->setZoomPixelsPerTick(orig_mel_ppt, false);
            bs->pianoRoll()->setZoomPixelsPerTick(orig_bs_ppt, false);

            // 2) Tracker dynamic font zoom (A-/A+, dynamic row/col, independent Tracks vs Blocks)
            auto* bs_trk = bs->trackerEditor();
            CHECK(bs_trk != nullptr);
            CHECK(mel_trk->findChild<QPushButton*>(QStringLiteral("trackerFontDecBtn")) != nullptr);
            CHECK(mel_trk->findChild<QPushButton*>(QStringLiteral("trackerFontIncBtn")) != nullptr);
            CHECK(bs_trk->findChild<QPushButton*>(QStringLiteral("trackerFontDecBtn")) != nullptr);
            CHECK(bs_trk->findChild<QPushButton*>(QStringLiteral("trackerFontIncBtn")) != nullptr);
            CHECK(mel_trk->fontSettingsKey() != bs_trk->fontSettingsKey());

            const int orig_mtrk_px = mel_trk->fontSizePx();
            const int orig_btrk_px = bs_trk->fontSizePx();
            const int orig_rh = mel_trk->rowHeightPx();
            const int orig_cw = mel_trk->colWidthPx();
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyTracker);
            pumpEventsMs(15);
            for (int i = 0; i < 4; ++i) {
                CHECK(window.handleContextualZoom(1, false));
            }
            CHECK(mel_trk->fontSizePx() == orig_mtrk_px + 4);
            CHECK(mel_trk->rowHeightPx() > orig_rh);
            CHECK(mel_trk->colWidthPx() > orig_cw);
            CHECK(bs_trk->fontSizePx() == orig_btrk_px);  // independent!
            CHECK(window.handleContextualZoom(0, false));
            CHECK(mel_trk->fontSizePx() == midiseq::gui::TrackerEditorWidget::kDefaultFontPx);
            CHECK(mel_trk->rowHeightPx() == 20);

            mel_trk->setFontSizePx(17, false);
            bs_trk->setFontSizePx(11, false);
            mel_trk->saveFontSize(z_settings);
            bs_trk->saveFontSize(z_settings);
            mel_trk->resetFontSize(false);
            bs_trk->resetFontSize(false);
            mel_trk->loadFontSize(z_settings);
            bs_trk->loadFontSize(z_settings);
            CHECK(mel_trk->fontSizePx() == 17);
            CHECK(bs_trk->fontSizePx() == 11);
            mel_trk->setFontSizePx(orig_mtrk_px, false);
            bs_trk->setFontSizePx(orig_btrk_px, false);

            // 3) Tracks Table font zoom + 1-to-1 Clip Timeline grid row height sync
            const int orig_tt_px = tl->trackTableFontSizePx();
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::TrackTable);
            pumpEventsMs(15);
            tl->setTrackTableFontSizePx(18, false);
            CHECK(tl->trackTableFontSizePx() == 18);
            CHECK(tl->trackRowHeight() == 34);
            CHECK(tl->trackTableWidget()->verticalHeader()->defaultSectionSize() == 34);
            CHECK(tl->trackTableWidget()->rowHeight(0) == 34);
            CHECK(tl->trackTableWidget()->iconSize().width() >= 20);
            if (auto* tl_canvas = tl->timelineScrollArea()->widget()) {
                const int rows = std::max(16, tl->trackTableWidget()->rowCount());
                CHECK(tl_canvas->height() == 28 + rows * tl->trackRowHeight());
            }
            CHECK(window.handleContextualZoom(0, false));
            CHECK(tl->trackTableFontSizePx() == midiseq::gui::TrackTimelineWidget::kDefaultTrackFontPx);
            CHECK(tl->trackRowHeight() == 28);
            tl->setTrackTableFontSizePx(16, false);
            tl->saveTrackTableFontSize(z_settings);
            tl->resetTrackTableFontSize(false);
            tl->loadTrackTableFontSize(z_settings);
            CHECK(tl->trackTableFontSizePx() == 16);
            tl->setTrackTableFontSizePx(orig_tt_px, false);

            // 4) Clip Library & Event List focus-aware Ctrl+- / Ctrl+= / Ctrl+0
            const int orig_drw_px = tl->drawerFontSizePx();
            if (auto* dl = tl->drawerPanelWidget()->findChild<QListWidget*>()) {
                dl->setFocus(Qt::OtherFocusReason);
                pumpEventsMs(15);
                CHECK(window.handleContextualZoom(1, false));
                CHECK(tl->drawerFontSizePx() == orig_drw_px + 1);
                CHECK(window.handleContextualZoom(0, false));
                CHECK(tl->drawerFontSizePx() == midiseq::gui::TrackTimelineWidget::kDefaultDrawerFontPx);
                tl->setDrawerFontSizePx(orig_drw_px, false);
            }
            auto* mel_evt = tl->melodyEventList();
            const int orig_evt_px = mel_evt->fontSizePx();
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyEvents);
            pumpEventsMs(15);
            CHECK(window.handleContextualZoom(1, false));
            CHECK(mel_evt->fontSizePx() == orig_evt_px + 1);
            CHECK(window.handleContextualZoom(0, false));
            CHECK(mel_evt->fontSizePx() == midiseq::gui::EventListWidget::kDefaultFontPx);
            mel_evt->setFontSizePx(orig_evt_px, false);
        }

        // 5u. Unclipped buttons (Piano Roll & Tracker), Block Pool font zoom, Keypad Home(7)/End(1) on all 7 panes
        {
            // 1) Unclipped button minimum/maximum widths
            auto checkUnclipped = [](QPushButton* b) {
                CHECK(b != nullptr);
                if (!b) return;
                const int text_w = b->fontMetrics().horizontalAdvance(b->text());
                CHECK(b->minimumWidth() >= text_w + 12);
                CHECK(b->maximumWidth() >= b->minimumWidth());
            };
            checkUnclipped(mel_pr->findChild<QPushButton*>(QStringLiteral("pianoRollCenterBtn")));
            checkUnclipped(mel_pr->findChild<QPushButton*>(QStringLiteral("pianoRollClearLaneBtn")));
            for (auto* b : mel_trk->findChildren<QPushButton*>()) {
                const QString t = b->text();
                if (t == QStringLiteral("+Col") || t == QStringLiteral("OFF") ||
                    t == QStringLiteral("+1") || t == QStringLiteral("-1") ||
                    t == QStringLiteral("+12") || t == QStringLiteral("-12") ||
                    t == QStringLiteral("A-") || t == QStringLiteral("A+")) {
                    checkUnclipped(b);
                }
            }

            // 2) Block Pool font zoom (A-/A+ buttons removed; Ctrl+-/=/0 and isolated INI intact)
            CHECK(bs->findChild<QPushButton*>(QStringLiteral("blockPoolFontDecBtn")) == nullptr);
            CHECK(bs->findChild<QPushButton*>(QStringLiteral("blockPoolFontIncBtn")) == nullptr);
            const int orig_pool_px = bs->poolFontSizePx();
            window.openBlockStudio(QStringLiteral("BS1"));
            bs->focusPane(midiseq::gui::BlockStudioWidget::FocusPane::BlockPool);
            pumpEventsMs(15);
            CHECK(window.handleContextualZoom(1, false));
            CHECK(bs->poolFontSizePx() == orig_pool_px + 1);
            CHECK(window.handleContextualZoom(0, false));
            CHECK(bs->poolFontSizePx() == midiseq::gui::BlockStudioWidget::kDefaultPoolFontPx);
            QTemporaryDir tmp_dir;
            CHECK(tmp_dir.isValid());
            QSettings pool_ini(tmp_dir.filePath(QStringLiteral("pool_font.ini")), QSettings::IniFormat);
            bs->setPoolFontSizePx(18, false);
            bs->savePoolFontSize(pool_ini);
            bs->resetPoolFontSize(false);
            CHECK(bs->poolFontSizePx() == midiseq::gui::BlockStudioWidget::kDefaultPoolFontPx);
            bs->loadPoolFontSize(pool_ini);
            CHECK(bs->poolFontSizePx() == 18);
            bs->setPoolFontSizePx(orig_pool_px, false);

            // 3) Keypad Home (7) & End (1) across all 7 panes
            // (a) Piano Roll (and top-row 1 still inserts a note)
            window.openTrackTimeline();
            tl->selectTrack(4, 0);
            const uint64_t he_clip = tl->createNewMelodyClipProgrammatic(2, 0);
            mel_pr->setClipContext(he_clip);
            mel_pr->setSnapGridTicks(midiseq::kPPQ / 2);
            auto* he_blk = window.song().findBlock(window.song().findClip(he_clip)->block_id);
            mel_pr->setKeyboardCursor(0, 60);
            CHECK(mel_pr->handleKeyInput(Qt::Key_1, Qt::KeypadModifier));
            CHECK(mel_pr->cursorTick() > 0);
            CHECK(mel_pr->handleKeyInput(Qt::Key_7, Qt::KeypadModifier));
            CHECK(mel_pr->cursorTick() == 0);
            const size_t n_cnt = he_blk->notes().size();
            CHECK(mel_pr->handleKeyInput(Qt::Key_1, Qt::NoModifier));  // top-row 1 inserts note
            CHECK(he_blk->notes().size() == n_cnt + 1);
            undo->undo();
            mel_pr->setSnapGridTicks(midiseq::kPPQ / 4);

            // (b) Tracker (Scheme Q2: single-octave Z..M only; top-row 7 neither jumps nor inserts)
            mel_trk->setBlock(QString::fromStdString(he_blk->id));
            mel_trk->setCursor(0, 0, false);
            CHECK(mel_trk->handleKeyInput(Qt::Key_1, Qt::KeypadModifier));
            CHECK(mel_trk->cursorRow() == mel_trk->rowCount() - 1);
            CHECK(mel_trk->handleKeyInput(Qt::Key_7, Qt::KeypadModifier));
            CHECK(mel_trk->cursorRow() == 0);
            const size_t tn_cnt = he_blk->notes().size();
            CHECK(!mel_trk->handleKeyInput(Qt::Key_7, Qt::NoModifier));  // upper-octave disabled in Q2
            CHECK(he_blk->notes().size() == tn_cnt);
            CHECK(mel_trk->handleKeyInput(Qt::Key_Z, Qt::NoModifier));  // Z inserts note
            CHECK(he_blk->notes().size() == tn_cnt + 1);
            undo->undo();

            // (c) Event List
            auto* mel_evt = tl->melodyEventList();
            he_blk->addNote(0, 240, 60, 80);
            he_blk->addNote(480, 240, 62, 80);
            he_blk->addNote(960, 240, 64, 80);
            mel_evt->setBlock(QString::fromStdString(he_blk->id));
            CHECK(mel_evt->rowCount() >= 3);
            mel_evt->tableWidget()->setCurrentCell(0, 0);
            CHECK(mel_evt->handleKeyInput(Qt::Key_1, Qt::KeypadModifier));
            CHECK(mel_evt->tableWidget()->currentRow() == mel_evt->rowCount() - 1);
            CHECK(mel_evt->handleKeyInput(Qt::Key_7, Qt::KeypadModifier));
            CHECK(mel_evt->tableWidget()->currentRow() == 0);

            // (d) Clip Timeline
            tl->setTimelineCursor(0, 0);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_1, Qt::KeypadModifier));
            CHECK(tl->timelineCursorTick() > 0);
            CHECK(tl->handleTimelineKeyInput(Qt::Key_7, Qt::KeypadModifier));
            CHECK(tl->timelineCursorTick() == 0);

            // (e) Tracks Table
            auto* tt = tl->trackTableWidget();
            tt->setCurrentCell(0, 0);
            QKeyEvent kp_end(QEvent::KeyPress, Qt::Key_1, Qt::KeypadModifier);
            QKeyEvent kp_home(QEvent::KeyPress, Qt::Key_7, Qt::KeypadModifier);
            QApplication::sendEvent(tt, &kp_end);
            CHECK(tt->currentRow() == tt->rowCount() - 1);
            QApplication::sendEvent(tt, &kp_home);
            CHECK(tt->currentRow() == 0);

            // (f) Clip Library
            if (auto* dl = tl->drawerPanelWidget()->findChild<QListWidget*>()) {
                CHECK(dl->count() >= 2);
                dl->setCurrentRow(0);
                QKeyEvent dl_end(QEvent::KeyPress, Qt::Key_1, Qt::KeypadModifier);
                QKeyEvent dl_home(QEvent::KeyPress, Qt::Key_7, Qt::KeypadModifier);
                QApplication::sendEvent(dl, &dl_end);
                CHECK(dl->currentRow() == dl->count() - 1);
                QApplication::sendEvent(dl, &dl_home);
                CHECK(dl->currentRow() == 0);
            }

            // (g) Block Pool
            auto* pl = bs->poolListWidget();
            CHECK(pl->count() >= 2);
            window.openBlockStudio(QStringLiteral("BS1"));
            pumpEventsMs(15);
            pl->setCurrentRow(0);
            QKeyEvent pl_end(QEvent::KeyPress, Qt::Key_1, Qt::KeypadModifier);
            QKeyEvent pl_home(QEvent::KeyPress, Qt::Key_7, Qt::KeypadModifier);
            QApplication::sendEvent(pl, &pl_end);
            CHECK(pl->currentRow() == pl->count() - 1);
            QApplication::sendEvent(pl, &pl_home);
            CHECK(pl->currentRow() == 0);
        }

        // 5v. Block Pool context menu / d,n,Del / ▲▼ reorder sync + Loop(l) + Clone Unique (c) + (key) menu labels
        {
            auto& song = window.song();
            window.openBlockStudio(QString());
            pumpEventsMs(15);
            auto* pool_pane = bs->poolPaneWidget();
            CHECK(pool_pane != nullptr);

            // (a) Dup / Ren / Del removed from Block Pool pane; ▲ / ▼ reorder buttons present with tooltips & non-clipping widths
            bool has_dup = false, has_ren = false, has_del = false;
            QPushButton* up_btn = nullptr;
            QPushButton* dn_btn = nullptr;
            for (auto* b : pool_pane->findChildren<QPushButton*>()) {
                const QString t = b->text();
                if (t == QStringLiteral("Dup")) has_dup = true;
                if (t == QStringLiteral("Ren")) has_ren = true;
                if (t == QStringLiteral("Del")) has_del = true;
                if (b->objectName() == QStringLiteral("blockPoolMoveUpBtn")) up_btn = b;
                if (b->objectName() == QStringLiteral("blockPoolMoveDownBtn")) dn_btn = b;
            }
            CHECK(!has_dup && !has_ren && !has_del);
            CHECK(up_btn != nullptr && dn_btn != nullptr);
            if (up_btn && dn_btn) {
                CHECK(!up_btn->toolTip().isEmpty() && !dn_btn->toolTip().isEmpty());
                CHECK(up_btn->minimumWidth() >= up_btn->fontMetrics().horizontalAdvance(up_btn->text()) + 8);
                CHECK(dn_btn->minimumWidth() >= dn_btn->fontMetrics().horizontalAdvance(dn_btn->text()) + 8);
            }

            // (b) Block Pool context menu items contain (d), (n), (Del)
            {
                std::unique_ptr<QMenu> pmenu(bs->createPoolContextMenu(bs));
                CHECK(pmenu != nullptr);
                bool m_dup = false, m_ren = false, m_del = false;
                for (auto* a : pmenu->actions()) {
                    const QString t = a->text();
                    if (t == QStringLiteral("Duplicate Block (d)")) m_dup = true;
                    if (t == QStringLiteral("Rename Block (n)")) m_ren = true;
                    if (t == QStringLiteral("Delete Block (Del)")) m_del = true;
                }
                CHECK(m_dup && m_ren && m_del);
            }

            // (c) 'd' duplicates selected block and 'Del' deletes unused duplicate; Undo restores it
            auto* pl = bs->poolListWidget();
            CHECK(pl != nullptr && pl->count() >= 2);
            const QString first_bid = pl->item(0)->data(Qt::UserRole).toString();
            bs->selectBlock(first_bid);
            const int cnt_before = pl->count();
            QKeyEvent kd(QEvent::KeyPress, Qt::Key_D, Qt::NoModifier, QStringLiteral("d"));
            QApplication::sendEvent(pl, &kd);
            pumpEventsMs(15);
            CHECK(pl->count() == cnt_before + 1);
            const QString dup_bid = bs->selectedBlockId();
            CHECK(!dup_bid.isEmpty() && dup_bid != first_bid);
            CHECK(song.countBlockUsage(dup_bid.toStdString()) == 0);

            QKeyEvent kdel(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
            QApplication::sendEvent(pl, &kdel);
            pumpEventsMs(15);
            CHECK(pl->count() == cnt_before);
            CHECK(song.findBlock(dup_bid.toStdString()) == nullptr);

            // (d) Block Pool reorder ▲/▼ syncs identically with Tracks Clip Library & Undo restores both
            song.ensureBlockOrderConsistent();
            CHECK(song.block_order.size() >= 2);
            const auto orig_order = song.block_order;
            const QString move_bid = QString::fromStdString(orig_order[0]);
            bs->selectBlock(move_bid);
            CHECK(bs->moveSelectedPoolBlock(+1));
            pumpEventsMs(15);
            CHECK(song.block_order[0] == orig_order[1]);
            CHECK(song.block_order[1] == orig_order[0]);
            if (auto* dl = tl->drawerPanelWidget()->findChild<QListWidget*>()) {
                CHECK(dl->count() >= 2);
                CHECK(dl->item(0)->data(Qt::UserRole).toString() == QString::fromStdString(orig_order[1]));
                CHECK(dl->item(1)->data(Qt::UserRole).toString() == QString::fromStdString(orig_order[0]));
            }
            CHECK(song.displayIdForBlock(orig_order[0]) == 2);
            CHECK(song.displayIdForBlock(orig_order[1]) == 1);

            CHECK(bs->moveSelectedPoolBlock(-1));
            pumpEventsMs(15);
            CHECK(song.block_order[0] == orig_order[0]);
            CHECK(song.block_order[1] == orig_order[1]);

            undo->undo();
            pumpEventsMs(15);
            CHECK(song.block_order[0] == orig_order[1]);
            if (auto* dl = tl->drawerPanelWidget()->findChild<QListWidget*>()) {
                CHECK(dl->item(0)->data(Qt::UserRole).toString() == QString::fromStdString(orig_order[1]));
            }
            undo->undo();
            pumpEventsMs(15);
            CHECK(song.block_order[0] == orig_order[0]);
            if (auto* dl = tl->drawerPanelWidget()->findChild<QListWidget*>()) {
                CHECK(dl->item(0)->data(Qt::UserRole).toString() == QString::fromStdString(orig_order[0]));
            }

            // (e) Tracks Loop(l) label & 'L' shortcut toggle
            window.openTrackTimeline();
            pumpEventsMs(15);
            QCheckBox* loop_cb = nullptr;
            for (auto* cb : tl->findChildren<QCheckBox*>()) {
                if (cb->text().startsWith(QStringLiteral("Loop"))) {
                    loop_cb = cb;
                    break;
                }
            }
            CHECK(loop_cb != nullptr);
            if (loop_cb) {
                CHECK(loop_cb->text() == QStringLiteral("Loop(l)"));
                const bool orig_loop = song.loop_range_enabled;
                QKeyEvent kl1(QEvent::KeyPress, Qt::Key_L, Qt::NoModifier, QStringLiteral("l"));
                QApplication::sendEvent(tl->trackTableWidget(), &kl1);
                pumpEventsMs(10);
                CHECK(song.loop_range_enabled == !orig_loop);
                QKeyEvent kl2(QEvent::KeyPress, Qt::Key_L, Qt::NoModifier, QStringLiteral("l"));
                QApplication::sendEvent(tl->trackTableWidget(), &kl2);
                pumpEventsMs(10);
                CHECK(song.loop_range_enabled == orig_loop);
            }

            // (f) Clip context menu (key) labels
            CHECK(!song.clips.empty());
            if (!song.clips.empty()) {
                std::unique_ptr<QMenu> cmenu(tl->createClipContextMenu(song.clips.front().id, tl));
                CHECK(cmenu != nullptr);
                bool c_clone = false, c_del = false;
                for (auto* a : cmenu->actions()) {
                    const QString t = a->text();
                    if (t == QStringLiteral("Clone Unique (c)")) c_clone = true;
                    if (t == QStringLiteral("Delete Clip (Del)")) c_del = true;
                }
                CHECK(c_clone && c_del);
            }
        }

        // 5w. Scheme C keyboard pane navigation (Ctrl+`, Ctrl+1..6 with swapped Pool/FX), focus memory, & F1/F2 removal
        {
            using midiseq::gui::BlockStudioWidget;
            using midiseq::gui::TrackTimelineWidget;

            // (a) No QAction binds F1 or F2
            bool found_f1 = false, found_f2 = false, found_toggle_ws = false;
            int found_ctrl_slots = 0;
            for (auto* act : window.findChildren<QAction*>()) {
                for (const auto& seq : act->shortcuts()) {
                    if (seq == QKeySequence(Qt::Key_F1)) found_f1 = true;
                    if (seq == QKeySequence(Qt::Key_F2)) found_f2 = true;
                    if (seq == QKeySequence(Qt::CTRL | Qt::Key_QuoteLeft)) found_toggle_ws = true;
                    for (int s = 0; s < 6; ++s) {
                        if (seq == QKeySequence(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + s))) {
                            ++found_ctrl_slots;
                        }
                    }
                }
            }
            CHECK(!found_f1);
            CHECK(!found_f2);
            CHECK(found_toggle_ws);
            CHECK(found_ctrl_slots == 6);

            // (b) Tracks: Ctrl+1..6 with auto-expand Melody & Library
            window.openTrackTimeline();
            pumpEventsMs(15);
            CHECK(!window.isBlocksWorkspaceActive());
            tl->setMelodyPanelVisible(false);
            tl->setDrawerVisible(false);
            CHECK(!tl->isDrawerVisible());

            CHECK(window.focusWorkspacePaneBySlot(1));
            CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::TrackTable);
            CHECK(window.focusWorkspacePaneBySlot(2));
            CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::ClipTimeline);
            CHECK(window.focusWorkspacePaneBySlot(3));
            CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::MelodyPianoRoll);
            CHECK(window.focusWorkspacePaneBySlot(4));
            CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::MelodyTracker);
            CHECK(window.focusWorkspacePaneBySlot(5));
            CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::MelodyEvents);
            CHECK(window.focusWorkspacePaneBySlot(6));
            CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::ClipLibrary);
            CHECK(tl->isDrawerVisible());

            // (c) Toggle to Blocks via Ctrl+` helper & test swapped Ctrl+1 (FxRack) / Ctrl+6 (BlockPool)
            window.toggleWorkspaceTab();
            pumpEventsMs(15);
            CHECK(window.isBlocksWorkspaceActive());

            CHECK(window.focusWorkspacePaneBySlot(1));
            CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::FxRack);
            CHECK(!window.focusWorkspacePaneBySlot(2));  // no-op in Blocks
            CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::FxRack);
            CHECK(window.focusWorkspacePaneBySlot(3));
            CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::PianoRoll);
            CHECK(window.focusWorkspacePaneBySlot(4));
            CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::Tracker);
            CHECK(window.focusWorkspacePaneBySlot(5));
            CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::Events);
            CHECK(window.focusWorkspacePaneBySlot(6));
            CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::BlockPool);

            // (d) Focus memory across Ctrl+` workspace toggles
            CHECK(window.focusWorkspacePaneBySlot(1));
            CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::FxRack);
            window.toggleWorkspaceTab();
            pumpEventsMs(15);
            CHECK(!window.isBlocksWorkspaceActive());
            CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::ClipLibrary);

            CHECK(window.focusWorkspacePaneBySlot(2));
            CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::ClipTimeline);
            window.toggleWorkspaceTab();
            pumpEventsMs(15);
            CHECK(window.isBlocksWorkspaceActive());
            CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::FxRack);
        }

        // 5x. Batch 3 GUI regressions: plain clip click pushes no Undo; 100-bar loop range not clamped to 64/65
        {
            window.openTrackTimeline();
            pumpEventsMs(15);

            // (a) Plain click (press + release, no drag) on clip does not push "Move Clip" Undo
            auto& song = window.song();
            song.clips.clear();
            const std::string bid = song.blocks.begin()->first;
            song.addClip(0, bid, 0, midiseq::kPPQ * 4);
            tl->setChannelExpanded(0, false);
            tl->refreshAll();
            pumpEventsMs(15);

            auto* undo = window.undoStack();
            CHECK(undo != nullptr);
            undo->clear();
            CHECK(undo->count() == 0);

            QWidget* canvas = tl->timelineCanvasWidget();
            CHECK(canvas != nullptr);
            const QPointF click_pos(12.0, 28.0 + tl->trackRowHeight() * 0.5);
            QMouseEvent press(QEvent::MouseButtonPress, click_pos, canvas->mapToGlobal(click_pos),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(canvas, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, click_pos, canvas->mapToGlobal(click_pos),
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(canvas, &release);
            pumpEventsMs(15);
            CHECK(undo->count() == 0);

            // (b) 100-bar loop range stays at 80..100 (not clamped to 64/65)
            song.loop_start_tick = 79 * midiseq::kPPQ * 4;
            song.loop_end_tick = 99 * midiseq::kPPQ * 4;
            tl->refreshAll();
            pumpEventsMs(15);
            CHECK(tl->loopStartSpin()->value() == 80);
            CHECK(tl->loopEndSpin()->value() == 100);
        }

        // 5y. DrumPattern Insert FX: Page 6 UI, grid auto-copy to Custom + Undo/Redo, Euclidean edit & tooltip audit
        {
            window.toggleWorkspaceTab();
            pumpEventsMs(15);
            CHECK(window.isBlocksWorkspaceActive());

            const QString dp_bid = bs->createNewBlockProgrammatic(QStringLiteral("DR"));
            CHECK(!dp_bid.isEmpty());
            bs->selectBlock(dp_bid);
            pumpEventsMs(15);

            auto* undo = window.undoStack();
            undo->clear();

            CHECK(bs->addProcessorToSelected(QStringLiteral("DrumPattern")));
            bs->openProcessorEditor(0);
            pumpEventsMs(20);

            auto* dlg = bs->processorEditor();
            CHECK(dlg != nullptr && dlg->isVisible());
            auto* dp_stack = dlg->findChild<QStackedWidget*>();
            CHECK(dp_stack != nullptr && dp_stack->currentIndex() == 6);

            // Verify every interactive widget on ProcessorEditorDialog Page 6 has a non-empty tooltip
            int dp_missing_tips = 0;
            for (auto* w : dlg->findChildren<QWidget*>()) {
                if (qobject_cast<QPushButton*>(w) || qobject_cast<QComboBox*>(w) ||
                    qobject_cast<QSpinBox*>(w) || qobject_cast<QCheckBox*>(w)) {
                    if (w->toolTip().trimmed().isEmpty()) {
                        ++dp_missing_tips;
                    }
                }
            }
            CHECK(dp_missing_tips == 0);

            // Click Kick step 2 (initially empty in Rock preset) -> auto-switches to Custom & pushes Undo
            QPushButton* kick_step2 = nullptr;
            for (auto* b : dlg->findChildren<QPushButton*>()) {
                if (b->toolTip().startsWith(QStringLiteral("Kick step 2:"))) {
                    kick_step2 = b;
                    break;
                }
            }
            CHECK(kick_step2 != nullptr);
            const int undo_before = undo->count();
            kick_step2->click();
            pumpEventsMs(15);
            CHECK(undo->count() > undo_before);

            const auto* blk = window.song().findBlock(dp_bid.toStdString());
            CHECK(blk != nullptr && blk->processors().size() == 1);
            const auto* dp = dynamic_cast<const midiseq::DrumPatternProcessor*>(blk->processors().stage(0));
            CHECK(dp != nullptr && dp->params().source == midiseq::DrumSource::Custom);
            CHECK(dp->params().custom_grid[0][1] == 2);  // Off -> Normal

            // Undo restores Preset mode; Redo restores Custom grid cell
            undo->undo();
            pumpEventsMs(15);
            dp = dynamic_cast<const midiseq::DrumPatternProcessor*>(
                window.song().findBlock(dp_bid.toStdString())->processors().stage(0));
            CHECK(dp != nullptr && dp->params().source == midiseq::DrumSource::Preset);
            undo->redo();
            pumpEventsMs(15);
            dp = dynamic_cast<const midiseq::DrumPatternProcessor*>(
                window.song().findBlock(dp_bid.toStdString())->processors().stage(0));
            CHECK(dp != nullptr && dp->params().source == midiseq::DrumSource::Custom &&
                  dp->params().custom_grid[0][1] == 2);

            // Switch to Euclidean mode and edit Steps=7, Pulses=3
            QComboBox* src_combo = nullptr;
            QSpinBox* steps_spin = nullptr;
            QSpinBox* pulses_spin = nullptr;
            for (auto* c : dlg->findChildren<QComboBox*>()) {
                if (c->toolTip().contains(QStringLiteral("Drum pattern generation source"))) src_combo = c;
            }
            for (auto* sp : dlg->findChildren<QSpinBox*>()) {
                if (sp->toolTip().contains(QStringLiteral("Euclidean cycle length"))) steps_spin = sp;
                if (sp->toolTip().contains(QStringLiteral("Number of evenly distributed hits"))) pulses_spin = sp;
            }
            CHECK(src_combo != nullptr && steps_spin != nullptr && pulses_spin != nullptr);
            src_combo->setCurrentIndex(1);  // Euclidean
            pumpEventsMs(10);
            steps_spin->setValue(7);
            pulses_spin->setValue(3);
            pumpEventsMs(15);
            dp = dynamic_cast<const midiseq::DrumPatternProcessor*>(
                window.song().findBlock(dp_bid.toStdString())->processors().stage(0));
            CHECK(dp != nullptr && dp->params().source == midiseq::DrumSource::Euclidean &&
                  dp->params().euclidean[0].steps == 7 &&
                  dp->params().euclidean[0].pulses == 3);

            dlg->hide();
        }

        // 5z. Rec (Live) 'r' key, embedded Overview + relocated Pos/transport, Restore button width
        {
            window.openTrackTimeline();
            pumpEventsMs(15);

            // (a) Overview sits inside Tracks above topBarWidget and hides when Melody is maximized
            auto* ov = window.songOverview();
            CHECK(ov != nullptr && tl->isAncestorOf(ov));
            CHECK(tl->topBarWidget() != nullptr);
            CHECK(ov->isVisible());
            CHECK(ov->geometry().bottom() <= tl->topBarWidget()->geometry().top() + 2);

            // (b) Pos: and all 5 transport QToolButtons live inside Tracks topBarWidget
            CHECK(window.positionEdit() != nullptr &&
                  tl->topBarWidget()->isAncestorOf(window.positionEdit()));
            int transport_btn_count = 0;
            for (auto* tbtn : tl->topBarWidget()->findChildren<QToolButton*>()) {
                if (tbtn->defaultAction()) {
                    ++transport_btn_count;
                }
            }
            CHECK(transport_btn_count == 5);
            CHECK(window.findChildren<QAction*>().contains(window.playPauseAction()));

            // (c) 'r' toggles Rec (Live) in TrackTimeline / ClipTimeline, NOT inside Tracker
            tl->setLiveRecordArmed(false);
            CHECK(!tl->isLiveRecordArmed());
            CHECK(tl->handleTimelineKeyInput(Qt::Key_R, Qt::NoModifier));
            CHECK(tl->isLiveRecordArmed());
            CHECK(tl->handleTimelineKeyInput(Qt::Key_R, Qt::NoModifier));
            CHECK(!tl->isLiveRecordArmed());

            // KeyEvent on TrackTable toggles Rec (Live)
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::TrackTable);
            pumpEventsMs(10);
            QKeyEvent r_press(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier, QStringLiteral("r"));
            QApplication::sendEvent(tl->trackTable(), &r_press);
            pumpEventsMs(10);
            CHECK(tl->isLiveRecordArmed());
            QKeyEvent r_press2(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier, QStringLiteral("r"));
            QApplication::sendEvent(tl->trackTable(), &r_press2);
            pumpEventsMs(10);
            CHECK(!tl->isLiveRecordArmed());

            // Scheme Q2: 'r' is released from Tracker note entry, so 'r' now toggles Rec (Live) consistently
            tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyTracker);
            pumpEventsMs(10);
            QKeyEvent r_trk(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier, QStringLiteral("r"));
            QApplication::sendEvent(tl->melodyTrackerEditor()->canvasWidget(), &r_trk);
            pumpEventsMs(10);
            CHECK(tl->isLiveRecordArmed());
            tl->setLiveRecordArmed(false);

            // (d) Maximized Piano Roll hides overview & Restore button is wide enough (not clipped)
            auto* pr = tl->melodyPianoRoll();
            pr->setMaximized(true);
            pumpEventsMs(20);
            CHECK(!ov->isVisible());
            QPushButton* restore_btn = nullptr;
            for (auto* b : pr->findChildren<QPushButton*>()) {
                if (b->text().contains(QStringLiteral("Restore"))) {
                    restore_btn = b;
                    break;
                }
            }
            CHECK(restore_btn != nullptr);
            if (restore_btn) {
                const int text_w = restore_btn->fontMetrics().horizontalAdvance(restore_btn->text());
                CHECK(restore_btn->width() >= text_w + 12);
            }
            pr->setMaximized(false);
            pumpEventsMs(20);
            CHECK(ov->isVisible());
        }

        // 5aa. Scheme B CC/PB curves, tension wheel, Res 1/16, Min Delta, marquee select & drag/nudge
        {
            using midiseq::gui::ControllerDrawMode;
            using midiseq::gui::ControllerLaneMode;
            using midiseq::gui::PianoRollWidget;

            window.openBlockStudio();
            const QString cb_bid = bs->createNewBlockProgrammatic(QStringLiteral("CC"));
            bs->selectBlock(cb_bid);
            pumpEventsMs(15);
            auto* pr = bs->pianoRoll();
            CHECK(pr != nullptr);
            auto* undo = window.undoStack();
            undo->clear();

            // (a) Defaults: Linear, 1/16, CC Min Delta=2, PB Min Delta=32
            CHECK(pr->controllerDrawMode() == ControllerDrawMode::Linear);
            CHECK(pr->controllerLaneResolution() == midiseq::kPPQ / 4);
            CHECK(pr->ccMinDelta() == 2);
            CHECK(pr->pbMinDelta() == 32);

            auto* min_d_spin = pr->findChild<QSpinBox*>(QStringLiteral("pianoRollMinDeltaSpin"));
            CHECK(min_d_spin != nullptr);
            pr->setControllerLaneMode(ControllerLaneMode::ControlChange, 74);
            CHECK(min_d_spin->value() == 2);
            pr->setControllerLaneMode(ControllerLaneMode::PitchBend);
            CHECK(min_d_spin->value() == 32);
            pr->setControllerLaneMode(ControllerLaneMode::ControlChange, 74);
            CHECK(min_d_spin->value() == 2);

            // (b) Curve math checks
            const double lin_m = PianoRollWidget::evalControllerCurve(ControllerDrawMode::Linear, 0.5, 1.0);
            const double exp_m = PianoRollWidget::evalControllerCurve(ControllerDrawMode::ExpEaseIn, 0.5, 2.5);
            const double log_m = PianoRollWidget::evalControllerCurve(ControllerDrawMode::LogFastApproach, 0.5, 2.5);
            const double scv_m = PianoRollWidget::evalControllerCurve(ControllerDrawMode::SCurve, 0.5, 2.0);
            CHECK(std::abs(lin_m - 0.5) < 1e-6);
            CHECK(exp_m < lin_m);
            CHECK(log_m > lin_m);
            CHECK(std::abs(scv_m - 0.5) < 1e-6);
            CHECK(PianoRollWidget::evalControllerCurve(ControllerDrawMode::StepHold, 0.9, 1.0) == 0.0);
            CHECK(PianoRollWidget::evalControllerCurve(ControllerDrawMode::StepHold, 1.0, 1.0) == 1.0);
            CHECK(PianoRollWidget::evalControllerCurve(ControllerDrawMode::Linear, 0.5, 2.0) < 0.5);
            CHECK(PianoRollWidget::evalControllerCurve(ControllerDrawMode::Linear, 0.5, 0.5) > 0.5);

            // (c) Min Delta thinning on gentle CC ramp 0 -> 10 over 1 bar (3840t)
            auto countCC74 = [&]() -> size_t {
                const auto* b = window.song().findBlock(cb_bid.toStdString());
                size_t cnt = 0;
                if (b) {
                    for (const auto& ev : b->ccEvents()) {
                        if (ev.cc_number == 74) ++cnt;
                    }
                }
                return cnt;
            };
            pr->setControllerDrawMode(ControllerDrawMode::Linear);
            pr->setControllerMinDelta(0);
            pr->drawControllerRampProgrammatic(0, 0, midiseq::kPPQ * 4, 10, midiseq::kPPQ / 4);
            const size_t cnt_d0 = countCC74();
            pr->setControllerMinDelta(2);
            pr->drawControllerRampProgrammatic(0, 0, midiseq::kPPQ * 4, 10, midiseq::kPPQ / 4);
            const size_t cnt_d2 = countCC74();
            CHECK(cnt_d2 > 0 && cnt_d2 < cnt_d0);
            {
                const auto* b = window.song().findBlock(cb_bid.toStdString());
                CHECK(b->ccEvents().front().value == 0 && b->ccEvents().back().value == 10);
            }

            // (d) Wheel adjusts curve tension during active ramp drag on ControllerLaneCanvas
            auto* lc = pr->controllerLaneCanvasWidget();
            CHECK(lc != nullptr);
            pr->setControllerDrawMode(ControllerDrawMode::Linear);
            const double t0 = pr->controllerCurveTension();
            const QPointF p1(100.0, lc->height() * 0.8);
            const QPointF p2(260.0, lc->height() * 0.2);
            QMouseEvent rp(QEvent::MouseButtonPress, p1, lc->mapToGlobal(p1),
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(lc, &rp);
            QMouseEvent rm(QEvent::MouseMove, p2, lc->mapToGlobal(p2),
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(lc, &rm);
            QWheelEvent we(p2, lc->mapToGlobal(p2), QPoint(0, 0), QPoint(0, 120),
                           Qt::LeftButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(lc, &we);
            CHECK(pr->controllerCurveTension() > t0);
            QMouseEvent rr(QEvent::MouseButtonRelease, p2, lc->mapToGlobal(p2),
                           Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(lc, &rr);
            pumpEventsMs(15);

            // (e) Selection + keyboard left/right/up/down micro-adjust + Delete + Undo/Redo
            pr->clearActiveControllerLane();
            pr->setControllerDrawMode(ControllerDrawMode::Linear);
            pr->setControllerMinDelta(1);
            pr->drawControllerRampProgrammatic(0, 20, midiseq::kPPQ * 2, 100, midiseq::kPPQ / 2);
            const auto* blk_cc = window.song().findBlock(cb_bid.toStdString());
            CHECK(blk_cc != nullptr && blk_cc->ccEvents().size() >= 3);
            pr->selectControllerEventsInRange(0, midiseq::kPPQ, 0, 127);
            CHECK(!pr->selectedControllerEventTicks().empty());
            const midiseq::Tick first_sel_t0 = pr->selectedControllerEventTicks().front();
            int first_sel_v0 = -1;
            for (const auto& ev : blk_cc->ccEvents()) {
                if (ev.cc_number == 74 && ev.tick == first_sel_t0) first_sel_v0 = ev.value;
            }
            CHECK(first_sel_v0 >= 0);

            QKeyEvent kr(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
            QApplication::sendEvent(lc, &kr);
            QKeyEvent ku(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
            QApplication::sendEvent(lc, &ku);
            pumpEventsMs(15);

            blk_cc = window.song().findBlock(cb_bid.toStdString());
            bool found_moved = false;
            for (const auto& ev : blk_cc->ccEvents()) {
                if (ev.cc_number == 74 && ev.tick == first_sel_t0 + 30 && ev.value == first_sel_v0 + 1) {
                    found_moved = true;
                }
            }
            CHECK(found_moved);

            // Delete only selected CC events
            const size_t before_del = blk_cc->ccEvents().size();
            const size_t sel_cnt = pr->selectedControllerEventTicks().size();
            QKeyEvent kd(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
            QApplication::sendEvent(lc, &kd);
            pumpEventsMs(15);
            blk_cc = window.song().findBlock(cb_bid.toStdString());
            CHECK(blk_cc->ccEvents().size() == before_del - sel_cnt);
            undo->undo();
            blk_cc = window.song().findBlock(cb_bid.toStdString());
            CHECK(blk_cc->ccEvents().size() == before_del);

            // (f) PB lane curve with Min Delta 32 preserves exact endpoints
            pr->setControllerLaneMode(ControllerLaneMode::PitchBend);
            pr->setControllerMinDelta(32);
            pr->setControllerDrawMode(ControllerDrawMode::ExpEaseIn);
            pr->drawControllerRampProgrammatic(0, -4000, midiseq::kPPQ * 4, 4000, midiseq::kPPQ / 4);
            const auto* blk_pb = window.song().findBlock(cb_bid.toStdString());
            CHECK(blk_pb != nullptr && blk_pb->hasPitchBend());
            CHECK(blk_pb->pitchBendEvents().front().value == -4000);
            CHECK(blk_pb->pitchBendEvents().back().value == 4000);
            pr->selectControllerEventsInRange(0, midiseq::kPPQ * 2, -8192, 8191);
            CHECK(!pr->selectedControllerEventTicks().empty());
            CHECK(pr->nudgeSelectedControllerEvents(30, 128));
            window.openTrackTimeline();
        }

        // 5ab. Tracks Vol/Pan (Strategy V1), Overview Dual-Target Red Box & Keyboard, GlobalAutomationWidget
        {
            using midiseq::gui::GlobalAutoLane;
            using midiseq::gui::OverviewTarget;
            using midiseq::gui::TrackTimelineWidget;

            window.openTrackTimeline();
            pumpEventsMs(15);
            auto* ov = tl->songOverview();
            auto* ga = tl->globalAutoWidget();
            CHECK(ov != nullptr && ga != nullptr);
            auto* undo = window.undoStack();
            undo->clear();

            // (a) Vol / Pan default to "-" (Strategy V1), '+' / '-' adjusts, Del clears, Undo/Redo works
            window.song().tracks[0].initial_volume = -1;
            window.song().tracks[0].initial_pan = -1;
            tl->refreshAll();
            pumpEventsMs(10);
            CHECK(tl->trackTable()->item(0, 4)->text() == QStringLiteral("-"));
            CHECK(tl->trackTable()->item(0, 5)->text() == QStringLiteral("-"));
            tl->focusPane(TrackTimelineWidget::FocusPane::TrackTable);
            tl->trackTable()->setCurrentCell(0, 4);
            QKeyEvent plus_ev(QEvent::KeyPress, Qt::Key_Plus, Qt::NoModifier, QStringLiteral("+"));
            QApplication::sendEvent(tl->trackTable(), &plus_ev);
            pumpEventsMs(10);
            CHECK(window.song().tracks[0].initial_volume == 105);  // base 100 + 5
            QKeyEvent del_ev(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
            QApplication::sendEvent(tl->trackTable(), &del_ev);
            pumpEventsMs(10);
            CHECK(window.song().tracks[0].initial_volume == -1);
            undo->undo();
            CHECK(window.song().tracks[0].initial_volume == 105);
            undo->undo();
            CHECK(window.song().tracks[0].initial_volume == -1);

            // (b) GlobalAutomation defaults (Linear, 1/16, Vol Δ=2%, Tempo Δ=1 BPM, CC11)
            CHECK(ga->drawMode() == midiseq::gui::ControllerDrawMode::Linear);
            CHECK(ga->resolutionTicks() == midiseq::kPPQ / 4);
            CHECK(ga->volumeMinDelta() == 2);
            CHECK(ga->tempoMinDelta() == 1);
            CHECK(ga->globalVolumeMode() == midiseq::GlobalVolumeMode::CC11Expression);

            // (c) Expand Auto -> Overview red box switches to GlobalAutomation; Tab includes GlobalAutomation
            CHECK(ov->overviewTarget() == OverviewTarget::ClipTimeline);
            tl->setGlobalAutoVisible(true);
            pumpEventsMs(15);
            CHECK(tl->isGlobalAutoVisible());
            CHECK(ov->overviewTarget() == OverviewTarget::GlobalAutomation);

            tl->focusPane(TrackTimelineWidget::FocusPane::SongOverview);
            {
                QKeyEvent tab_down(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
                QApplication::sendEvent(ov, &tab_down);
                QKeyEvent s_ov(QEvent::ShortcutOverride, Qt::Key_S, Qt::NoModifier);
                QApplication::sendEvent(ov, &s_ov);
                QKeyEvent s_ev(QEvent::KeyPress, Qt::Key_S, Qt::NoModifier);
                QApplication::sendEvent(ov, &s_ev);
                QKeyEvent tab_up(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier);
                QApplication::sendEvent(QApplication::focusWidget() ? QApplication::focusWidget() : ov, &tab_up);
            }
            CHECK(tl->currentFocusPane() == TrackTimelineWidget::FocusPane::GlobalAutomation);

            // (d) Overview keyboard KP Del(.) / Ins(0) / Right / Home / End control Global Automation red box
            const midiseq::Tick total = ga->totalTicks();
            ga->setViewportRange(0, total);
            pumpEventsMs(10);
            const midiseq::Tick full_span = ov->viewportEndTick() - ov->viewportStartTick();
            CHECK(full_span == total);

            tl->focusPane(TrackTimelineWidget::FocusPane::SongOverview);
            CHECK(ov->handleKeyInput(Qt::Key_Period, Qt::KeypadModifier));  // KP Del narrows by 1 bar
            pumpEventsMs(10);
            const midiseq::Tick narrowed_span = ga->viewportEndTick() - ga->viewportStartTick();
            CHECK(narrowed_span == total - 4 * midiseq::kPPQ);
            CHECK(ov->viewportEndTick() - ov->viewportStartTick() == narrowed_span);

            CHECK(ov->handleKeyInput(Qt::Key_Right, Qt::NoModifier));  // pan right by snap
            pumpEventsMs(10);
            CHECK(ga->viewportStartTick() > 0);
            CHECK(ov->viewportStartTick() == ga->viewportStartTick());

            CHECK(ov->handleKeyInput(Qt::Key_0, Qt::KeypadModifier));  // KP Ins widens back by 1 bar
            pumpEventsMs(10);
            CHECK(ga->viewportEndTick() - ga->viewportStartTick() == total);

            // Ctrl+Wheel / Ctrl+= / Ctrl+0 contextual zoom on GlobalAutomation
            CHECK(window.handleContextualZoom(1, false));
            pumpEventsMs(10);
            CHECK(ga->viewportEndTick() - ga->viewportStartTick() < total);
            CHECK(window.handleContextualZoom(0, false));
            pumpEventsMs(10);
            CHECK(ga->viewportEndTick() - ga->viewportStartTick() == total);

            // (e) Draw Global Vol curve & Tempo curve + nudge + Undo/Redo + Init Vol
            window.song().global_volume_events.clear();
            window.song().tempo_events.clear();
            ga->setActiveLane(GlobalAutoLane::Volume);
            ga->drawCurveProgrammatic(0, 0, midiseq::kPPQ * 8, 100, midiseq::kPPQ / 2);
            CHECK(!window.song().global_volume_events.empty());
            CHECK(window.song().global_volume_events.front().percent == 0);
            CHECK(window.song().global_volume_events.back().percent == 100);

            ga->selectEventsInRange(0, midiseq::kPPQ * 4, 0, 100);
            CHECK(!ga->selectedEventTicks().empty());
            CHECK(ga->nudgeSelectedEvents(30, 5.0));

            ga->setActiveLane(GlobalAutoLane::Tempo);
            CHECK(ga->autoFillBackground());
            ga->drawCurveProgrammatic(0, 100.0, midiseq::kPPQ * 8, 160.0, midiseq::kPPQ);
            CHECK(window.song().tempo_nodes.size() == 2);
            CHECK(std::abs(window.song().tempo_nodes.front().bpm - 100.0) < 0.1);
            CHECK(std::abs(window.song().tempo_nodes.back().bpm - 160.0) < 0.1);
            CHECK(ga->setTempoNodeTensionProgrammatic(0, 0.6));
            CHECK(window.song().evaluateTempoAtTick(midiseq::kPPQ * 4) > 132.0);
            CHECK(ga->splitTempoNodeProgrammatic(0, 125.0));
            CHECK(std::abs(window.song().tempo_nodes[0].out_bpm - 125.0) < 0.1);
            CHECK(ga->toggleTempoNodeStepHoldProgrammatic(0, true));
            CHECK(std::abs(window.song().evaluateTempoAtTick(midiseq::kPPQ * 4) - 125.0) < 0.1);

            // Arrow-key micro-adjustment on selected Tempo node (standard + Shift + Keypad arrows)
            ga->setSelectedTempoNodeIndex(0, false);
            CHECK(ga->handleTempoKeyInput(Qt::Key_Right, Qt::NoModifier));
            CHECK(window.song().tempo_nodes[0].tick == 30);
            CHECK(ga->handleTempoKeyInput(Qt::Key_Left, Qt::NoModifier));
            CHECK(window.song().tempo_nodes[0].tick == 0);
            CHECK(ga->handleTempoKeyInput(Qt::Key_Up, Qt::NoModifier));
            CHECK(std::abs(window.song().tempo_nodes[0].bpm - 100.5) < 0.05);
            CHECK(ga->handleTempoKeyInput(Qt::Key_Down, Qt::ShiftModifier));
            CHECK(std::abs(window.song().tempo_nodes[0].bpm - 95.5) < 0.05);
            CHECK(ga->handleTempoKeyInput(Qt::Key_6, Qt::KeypadModifier));  // KP Right
            CHECK(window.song().tempo_nodes[0].tick == 30);
            // Split exit handle independent Up/Down nudge
            ga->setSelectedTempoNodeIndex(0, true);
            CHECK(ga->handleTempoKeyInput(Qt::Key_Up, Qt::ShiftModifier));
            CHECK(std::abs(window.song().tempo_nodes[0].out_bpm - 130.0) < 0.05);
            // Ensure readout label stays strictly within GlobalAutomationWidget bounds
            pumpEventsMs(10);
            for (auto* lbl : ga->findChildren<QLabel*>()) {
                if (lbl->isVisible()) {
                    CHECK(lbl->geometry().right() <= ga->width());
                }
            }

            CHECK(ga->removeTempoNodeProgrammatic(1));
            CHECK(ga->removeTempoNodeProgrammatic(0));
            CHECK(window.song().tempo_nodes.empty());
            CHECK(std::abs(window.song().evaluateTempoAtTick(midiseq::kPPQ * 4) - window.song().bpm) < 0.1);

            ga->setGlobalVolumeMode(midiseq::GlobalVolumeMode::CC7Volume);
            ga->initUnsetTrackVolumes();
            CHECK(window.song().tracks[0].initial_volume >= 0);

            // (f) Collapsing Auto restores Overview red box target to ClipTimeline
            tl->setGlobalAutoVisible(false);
            pumpEventsMs(15);
            CHECK(!tl->isGlobalAutoVisible());
            CHECK(ov->overviewTarget() == OverviewTarget::ClipTimeline);

            // KP Del / Ins on Overview while bound to ClipTimeline step ClipTimeline zoom
            const double z0 = tl->pixelsPerTick();
            CHECK(ov->handleKeyInput(Qt::Key_Period, Qt::KeypadModifier));
            pumpEventsMs(10);
            CHECK(tl->pixelsPerTick() > z0);
            CHECK(ov->handleKeyInput(Qt::Key_0, Qt::KeypadModifier));
            pumpEventsMs(10);
            CHECK(std::abs(tl->pixelsPerTick() - z0) < 1e-6);

            // Stage 1: MATE/X11 safe minimum size + ScrollBar parity + Overview resize sync
            CHECK(window.minimumSizeHint().width() <= 1100);
            CHECK(window.minimumSizeHint().height() <= 680);
            window.resize(1380, 760);
            pumpEventsMs(30);
            if (auto* tbl = tl->trackTableWidget(); tbl && tl->timelineScrollArea()) {
                CHECK(tbl->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOn);
                CHECK(tl->timelineScrollArea()->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOn);
            }
            if (auto* mpr = tl->melodyPianoRoll()) {
                auto* orig_sa = tl->timelineScrollArea();
                const int w_before = orig_sa ? orig_sa->viewport()->width() : 0;
                window.resize(1680, 900);
                pumpEventsMs(30);
                const int w_after = orig_sa ? orig_sa->viewport()->width() : 0;
                CHECK(w_after >= w_before);
                mpr->setMaximized(true);
                pumpEventsMs(20);
                mpr->setMaximized(false);
                pumpEventsMs(20);
            }

            // Stage 2: West tab Settings + Ctrl+` toggles Tracks <-> Blocks only + UiThemeManager persistence
            CHECK(window.mdiArea()->subWindowList().size() == 3);
            window.openSettings();
            pumpEventsMs(15);
            CHECK(window.mdiArea()->activeSubWindow() &&
                  window.mdiArea()->activeSubWindow()->windowTitle() == QStringLiteral("Settings"));
            window.toggleWorkspaceTab();  // Settings -> Tracks
            pumpEventsMs(15);
            CHECK(!window.isBlocksWorkspaceActive());
            window.toggleWorkspaceTab();  // Tracks -> Blocks
            pumpEventsMs(15);
            CHECK(window.isBlocksWorkspaceActive());
            window.toggleWorkspaceTab();  // Blocks -> Tracks
            pumpEventsMs(15);
            CHECK(!window.isBlocksWorkspaceActive());

            {
                auto& theme = midiseq::gui::UiThemeManager::instance();
                const QColor orig_box = theme.overviewBoxColor();
                const int orig_w = theme.overviewBoxLineWidth();
                const bool orig_show_clips = theme.showOverviewClips();
                const QColor orig_acc = theme.focusAccentColor();
                const QColor orig_bg = theme.selectionBgColor();
                CHECK(orig_show_clips);

                QTemporaryDir tdir;
                CHECK(tdir.isValid());
                QSettings ts(tdir.filePath(QStringLiteral("theme_test.ini")), QSettings::IniFormat);
                theme.applyPreset(QColor(0, 200, 120), 4, QColor(255, 160, 0), QColor(60, 40, 20), false);
                theme.setShowOverviewClips(false, false);
                theme.saveToSettings(ts);
                theme.resetToDefaults(false);
                CHECK(theme.overviewBoxLineWidth() == midiseq::gui::UiThemeManager::kDefaultOverviewBoxWidth);
                CHECK(theme.showOverviewClips());
                theme.loadFromSettings(ts);
                CHECK(theme.overviewBoxColor() == QColor(0, 200, 120));
                CHECK(theme.overviewBoxLineWidth() == 4);
                CHECK(!theme.showOverviewClips());
                CHECK(theme.focusAccentColor() == QColor(255, 160, 0));
                CHECK(theme.selectionBgColor() == QColor(60, 40, 20));

                // Sync SettingsWidget UI reflects theme values
                if (auto* sw = window.settingsWidget()) {
                    sw->syncFromWidgets();
                    CHECK(sw->overviewBoxWidthSpin()->value() == 4);
                    CHECK(sw->overviewShowClipsCheck() != nullptr && !sw->overviewShowClipsCheck()->isChecked());
                    CHECK(sw->focusAccentColorButton()->text() == QStringLiteral("#FFA000"));
                    CHECK(sw->spotlightDimSlider() != nullptr);
                    CHECK(sw->spotlightDimSpin() != nullptr);
                }

                theme.applyPreset(orig_box, orig_w, orig_acc, orig_bg, false);
                theme.setShowOverviewClips(orig_show_clips, false);

                // Spotlight Dim Opacity (%) default 82, INI round-trip 90, resetToDefaults -> 82, UI sync
                {
                    theme.resetToDefaults(false);
                    CHECK(theme.spotlightDimPercent() == 82);
                    theme.setSpotlightDimPercent(90, false);
                    CHECK(theme.spotlightDimPercent() == 90);
                    QSettings dim_s(QTemporaryDir().filePath(QStringLiteral("dim.ini")), QSettings::IniFormat);
                    theme.saveToSettings(dim_s);
                    theme.resetToDefaults(false);
                    CHECK(theme.spotlightDimPercent() == 82);
                    theme.loadFromSettings(dim_s);
                    CHECK(theme.spotlightDimPercent() == 90);
                    if (auto* sw = window.settingsWidget()) {
                        sw->syncFromWidgets();
                        CHECK(sw->spotlightDimSlider()->value() == 90);
                        CHECK(sw->spotlightDimSpin()->value() == 90);
                        sw->spotlightDimSlider()->setValue(75);
                        CHECK(theme.spotlightDimPercent() == 75);
                        CHECK(sw->spotlightDimSpin()->value() == 75);
                        sw->spotlightDimSpin()->setValue(88);
                        CHECK(theme.spotlightDimPercent() == 88);
                        CHECK(sw->spotlightDimSlider()->value() == 88);
                    }
                    theme.resetToDefaults(false);
                    CHECK(theme.spotlightDimPercent() == 82);
                }
            }

            // Regression tests: Bug 1 (Tab / Ctrl+3 -> Piano Roll arrow keys),
            //                   Bug 2 (Tracker COL01 header width fits text),
            //                   Bug 3 (Empty bar hides Melody Piano Roll / Tracker / Events)
            {
                window.openTrackTimeline();
                tl->setSnapGridTicks(midiseq::kPPQ * 4);  // 1 Bar
                // Pick an actual clip present in song_ so test is immune to earlier sub-lane expansion
                const midiseq::TrackClip* sample_clip = nullptr;
                for (const auto& c : window.song().clips) {
                    if (c.lane == 0 && c.track == 1) {
                        sample_clip = &c;
                        break;
                    }
                }
                if (!sample_clip && !window.song().clips.empty()) {
                    sample_clip = &window.song().clips.front();
                }
                CHECK(sample_clip != nullptr);
                const int target_ch = sample_clip ? sample_clip->track : 1;
                const midiseq::Tick clip_tick = sample_clip ? sample_clip->start_tick : 0;
                tl->selectTrack(target_ch, 0);
                const int target_vrow = tl->trackTable()->currentRow();
                tl->setTimelineCursor(clip_tick, target_vrow);
                pumpEventsMs(20);
                CHECK(tl->hasActiveClip());
                CHECK(tl->selectedClipId() != 0);
                CHECK(tl->melodyTabs()->isVisible());

                // Bug 1a: Hold-Tab + Down from Clip Timeline -> Piano Roll receives arrow keys
                tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);
                tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                pumpEventsMs(15);
                {
                    QKeyEvent tab_down(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
                    QApplication::sendEvent(tl->timelineCanvasWidget(), &tab_down);
                    QKeyEvent dn_ev(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
                    QApplication::sendEvent(tl->timelineCanvasWidget(), &dn_ev);
                    QKeyEvent tab_up(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier);
                    QApplication::sendEvent(QApplication::focusWidget() ? QApplication::focusWidget() : tl->timelineCanvasWidget(), &tab_up);
                }
                pumpEventsMs(15);
                auto* mpr = tl->melodyPianoRoll();
                CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);
                CHECK(QApplication::focusWidget() == mpr->canvasWidget());
                const midiseq::Tick t0 = mpr->cursorTick();
                const int p0 = mpr->cursorPitch();
                {
                    QKeyEvent rt_ev(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
                    QApplication::sendEvent(QApplication::focusWidget(), &rt_ev);
                    QKeyEvent up_ev(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
                    QApplication::sendEvent(QApplication::focusWidget(), &up_ev);
                }
                pumpEventsMs(10);
                CHECK(mpr->cursorTick() > t0);
                CHECK(mpr->cursorPitch() == p0 + 1);

                // Bug 1b: Ctrl+3 from Clip Timeline -> Piano Roll receives arrow keys
                tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                pumpEventsMs(15);
                CHECK(window.focusWorkspacePaneBySlot(3));
                pumpEventsMs(15);
                CHECK(QApplication::focusWidget() == mpr->canvasWidget());
                const midiseq::Tick t1 = mpr->cursorTick();
                {
                    QKeyEvent lt_ev(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
                    QApplication::sendEvent(QApplication::focusWidget(), &lt_ev);
                }
                CHECK(mpr->cursorTick() < t1);

                // Bug 2: Tracker COL01 header text never overflows column width at 12px & 19px
                if (auto* mtrk = tl->melodyTrackerEditor()) {
                    const int orig_px = mtrk->fontSizePx();
                    for (int px : {12, 19}) {
                        mtrk->setFontSizePx(px, false);
                        QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
                        mono.setPixelSize(px);
                        const int need_w = QFontMetrics(mono).horizontalAdvance(QStringLiteral("COL00 N V D")) + 16;
                        CHECK(mtrk->colWidthPx() >= need_w);
                    }
                    mtrk->setFontSizePx(orig_px, false);
                }

                // Bug 3: Moving cursor to an empty Bar on a channel WITH clips elsewhere hides all Melody editors
                tl->setTimelineCursor(midiseq::kPPQ * 4 * 60, target_vrow);  // far empty bar!
                pumpEventsMs(20);
                CHECK(!tl->hasActiveClip());
                CHECK(tl->selectedClipId() == 0);
                CHECK(!tl->melodyTabs()->isVisible());
                CHECK(!mpr->isVisible());
                CHECK(!tl->melodyTrackerEditor()->isVisible());
                CHECK(!tl->melodyEventList()->isVisible());

                // Spatial nav skips hidden Melody editors when on empty Bar
                tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                {
                    QKeyEvent tab_down(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
                    QApplication::sendEvent(tl->timelineCanvasWidget(), &tab_down);
                    QKeyEvent dn_ev(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
                    QApplication::sendEvent(tl->timelineCanvasWidget(), &dn_ev);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                    QKeyEvent rt_ev(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
                    QApplication::sendEvent(tl->timelineCanvasWidget(), &rt_ev);
                    QKeyEvent tab_up(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier);
                    QApplication::sendEvent(QApplication::focusWidget() ? QApplication::focusWidget() : tl->timelineCanvasWidget(), &tab_up);
                }
                pumpEventsMs(10);
                CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::ClipLibrary);

                // Moving back onto the clip bar restores Melody tabs immediately
                tl->setTimelineCursor(clip_tick, target_vrow);
                pumpEventsMs(20);
                CHECK(tl->hasActiveClip());
                CHECK(tl->selectedClipId() != 0);
                CHECK(tl->melodyTabs()->isVisible());

                // Hold-Tab Focus Spotlight overlay (Tracks & Blocks); main '/' no longer opens spotlight
                tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                pumpEventsMs(15);
                {
                    QKeyEvent p_slash(QEvent::KeyPress, Qt::Key_Slash, Qt::NoModifier, QStringLiteral("/"), false);
                    QApplication::sendEvent(tl->timelineCanvasWidget(), &p_slash);
                    CHECK(!window.isFocusSpotlightVisible());
                    if (auto* mc = tl->markerCombo(); mc && mc->lineEdit()) {
                        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                        QApplication::sendEvent(mc->lineEdit(), &esc);
                    }
                    tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                }
                {
                    QKeyEvent p_tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, QString(), false);
                    QApplication::sendEvent(tl->timelineCanvasWidget(), &p_tab);
                }
                CHECK(window.isFocusSpotlightVisible());
                CHECK(window.focusSpotlightLabel() == QStringLiteral("Tracks — Clip Timeline (Ctrl+2)"));
                {
                    // Auto-repeat release must NOT hide spotlight
                    QKeyEvent r_rep(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier, QString(), true);
                    QApplication::sendEvent(tl->timelineCanvasWidget(), &r_rep);
                    CHECK(window.isFocusSpotlightVisible());
                    // Real release hides spotlight
                    QKeyEvent r_real(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier, QString(), false);
                    QApplication::sendEvent(tl->timelineCanvasWidget(), &r_real);
                    CHECK(!window.isFocusSpotlightVisible());
                }

                // In Tracks Melody Piano Roll: Tab triggers spotlight, NOT shrink -1 bar; Keypad '/' still shrinks
                tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);
                pumpEventsMs(15);
                const QString pr_bid = mpr->blockId();
                if (auto* b = window.song().findBlock(pr_bid.toStdString())) {
                    const midiseq::Tick orig_len = b->length_ticks;
                    b->length_ticks = std::max<midiseq::Tick>(orig_len, midiseq::kPPQ * 8);
                    const midiseq::Tick before_tab = b->length_ticks;
                    QKeyEvent p_tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, QString(), false);
                    QApplication::sendEvent(mpr->canvasWidget(), &p_tab);
                    CHECK(window.isFocusSpotlightVisible());
                    CHECK(window.focusSpotlightLabel() == QStringLiteral("Tracks — Melody Piano Roll (Ctrl+3)"));
                    CHECK(b->length_ticks == before_tab);
                    QKeyEvent r_tab(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier, QString(), false);
                    QApplication::sendEvent(mpr->canvasWidget(), &r_tab);
                    CHECK(!window.isFocusSpotlightVisible());
                    // Main-keyboard '/' sent directly to handleKeyInput returns false (ignored)
                    CHECK(!mpr->handleKeyInput(Qt::Key_Slash, Qt::NoModifier));
                    // Keypad '/' STILL shrinks by 1 bar
                    CHECK(mpr->handleKeyInput(Qt::Key_Slash, Qt::KeypadModifier));
                    CHECK(b->length_ticks == before_tab - midiseq::kPPQ * 4);
                    b->length_ticks = orig_len;
                    mpr->refreshFromBlock();
                }

                // In Blocks workspace: Hold-Tab shows spotlight with Blocks label
                window.openBlockStudio(QString());
                pumpEventsMs(15);
                bs->focusPane(midiseq::gui::BlockStudioWidget::FocusPane::FxRack);
                pumpEventsMs(15);
                {
                    QKeyEvent p_bs(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, QString(), false);
                    QApplication::sendEvent(bs->fxListWidget(), &p_bs);
                    CHECK(window.isFocusSpotlightVisible());
                    CHECK(window.focusSpotlightLabel() == QStringLiteral("Blocks — Insert FX Rack (Ctrl+1)"));
                    QKeyEvent r_bs(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier, QString(), false);
                    QApplication::sendEvent(bs->fxListWidget(), &r_bs);
                    CHECK(!window.isFocusSpotlightVisible());
                }

                // Pressing Tab inside QLineEdit must NOT trigger spotlight
                if (auto* search = bs->findChild<QLineEdit*>()) {
                    search->setFocus(Qt::OtherFocusReason);
                    pumpEventsMs(10);
                    QKeyEvent p_txt(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, QString(), false);
                    QApplication::sendEvent(search, &p_txt);
                    CHECK(!window.isFocusSpotlightVisible());
                }
                window.openTrackTimeline();

                // Hold-Tab + Arrow keys / WASD 2D spatial navigation & Esc cancel (Tracks & Blocks)
                {
                    auto sendKey = [](QWidget* target, int key, Qt::KeyboardModifiers mods = Qt::NoModifier, const QString& text = {}) {
                        QKeyEvent ov(QEvent::ShortcutOverride, key, mods, text, false);
                        QApplication::sendEvent(target, &ov);
                        QKeyEvent ev(QEvent::KeyPress, key, mods, text, false);
                        QApplication::sendEvent(target, &ev);
                    };
                    auto sendRelease = [](QWidget* target, int key, Qt::KeyboardModifiers mods = Qt::NoModifier, const QString& text = {}) {
                        QKeyEvent ev(QEvent::KeyRelease, key, mods, text, false);
                        QApplication::sendEvent(target, &ev);
                    };

                    tl->setGlobalAutoVisible(false);
                    tl->setDrawerVisible(true);
                    tl->setTimelineCursor(clip_tick, target_vrow);
                    tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                    pumpEventsMs(15);
                    const midiseq::Tick saved_cursor_tick = tl->timelineCursorTick();
                    const int saved_cursor_vrow = tl->timelineCursorVisualRow();

                    // Seek to Bar 2 so we verify Tab+W does NOT trigger Rewind ('W')
                    window.seekToPosition(midiseq::kPPQ * 4);
                    const midiseq::Tick saved_pos_tick = window.transportPositionTick();
                    CHECK(saved_pos_tick > 0);
                    const bool orig_solo = window.song().tracks[static_cast<size_t>(target_ch)].solo;

                    // Hold Tab and navigate with Arrows & WASD:
                    // ClipTimeline -> TrackTable -> ClipTimeline -> ClipLibrary -> SongOverview
                    // -> ClipLibrary -> MelodyPianoRoll -> MelodyTracker -> MelodyEvents
                    sendKey(tl->timelineCanvasWidget(), Qt::Key_Tab);
                    CHECK(window.isFocusSpotlightVisible());

                    sendKey(QApplication::focusWidget(), Qt::Key_Left);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::TrackTable);
                    sendKey(QApplication::focusWidget(), Qt::Key_S);  // Must NOT toggle Solo on TrackTable
                    CHECK(window.song().tracks[static_cast<size_t>(target_ch)].solo == orig_solo);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);
                    sendKey(QApplication::focusWidget(), Qt::Key_W);  // Must NOT rewind transport
                    CHECK(window.transportPositionTick() == saved_pos_tick);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::TrackTable);
                    sendKey(QApplication::focusWidget(), Qt::Key_Right);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
                    sendKey(QApplication::focusWidget(), Qt::Key_D);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::ClipLibrary);
                    sendKey(QApplication::focusWidget(), Qt::Key_W);
                    CHECK(window.transportPositionTick() == saved_pos_tick);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::SongOverview);
                    sendKey(QApplication::focusWidget(), Qt::Key_Down);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::ClipLibrary);
                    sendKey(QApplication::focusWidget(), Qt::Key_Down);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyPianoRoll);
                    sendKey(QApplication::focusWidget(), Qt::Key_Right);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyTracker);
                    sendKey(QApplication::focusWidget(), Qt::Key_D);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyEvents);

                    // Underlying Clip Timeline cursor must NOT have moved
                    CHECK(tl->timelineCursorTick() == saved_cursor_tick);
                    CHECK(tl->timelineCursorVisualRow() == saved_cursor_vrow);

                    // Releasing Tab confirms MelodyEvents
                    sendRelease(QApplication::focusWidget(), Qt::Key_Tab);
                    CHECK(!window.isFocusSpotlightVisible());
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyEvents);

                    // Holding Tab, moving away, and pressing Esc cancels back to origin pane (MelodyEvents)
                    sendKey(QApplication::focusWidget(), Qt::Key_Tab);
                    CHECK(window.isFocusSpotlightVisible());
                    sendKey(QApplication::focusWidget(), Qt::Key_A);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyTracker);
                    sendKey(QApplication::focusWidget(), Qt::Key_Up);
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::ClipLibrary);
                    sendKey(QApplication::focusWidget(), Qt::Key_Escape);
                    CHECK(!window.isFocusSpotlightVisible());
                    CHECK(tl->currentFocusPane() == midiseq::gui::TrackTimelineWidget::FocusPane::MelodyEvents);

                    // Blocks workspace: BlockPool -> D(PianoRoll, no duplicate!) -> S(Tracker) -> Down(Events) -> Right(FxRack) -> A(Events)
                    window.openBlockStudio(QString());
                    pumpEventsMs(15);
                    bs->focusPane(midiseq::gui::BlockStudioWidget::FocusPane::PianoRoll);
                    bs->focusPane(midiseq::gui::BlockStudioWidget::FocusPane::BlockPool);
                    pumpEventsMs(15);
                    const int orig_block_count = bs->poolListWidget()->count();
                    sendKey(QApplication::focusWidget(), Qt::Key_Tab);
                    CHECK(window.isFocusSpotlightVisible());
                    sendKey(QApplication::focusWidget(), Qt::Key_D);  // Must NOT duplicate block in Pool
                    CHECK(bs->poolListWidget()->count() == orig_block_count);
                    CHECK(bs->currentFocusPane() == midiseq::gui::BlockStudioWidget::FocusPane::PianoRoll);
                    sendKey(QApplication::focusWidget(), Qt::Key_S);
                    CHECK(bs->currentFocusPane() == midiseq::gui::BlockStudioWidget::FocusPane::Tracker);
                    sendKey(QApplication::focusWidget(), Qt::Key_Down);
                    CHECK(bs->currentFocusPane() == midiseq::gui::BlockStudioWidget::FocusPane::Events);
                    sendKey(QApplication::focusWidget(), Qt::Key_Right);
                    CHECK(bs->currentFocusPane() == midiseq::gui::BlockStudioWidget::FocusPane::FxRack);
                    sendKey(QApplication::focusWidget(), Qt::Key_A);
                    CHECK(bs->currentFocusPane() == midiseq::gui::BlockStudioWidget::FocusPane::Events);
                    sendRelease(QApplication::focusWidget(), Qt::Key_Tab);
                    CHECK(!window.isFocusSpotlightVisible());
                    CHECK(bs->currentFocusPane() == midiseq::gui::BlockStudioWidget::FocusPane::Events);

                    // Esc cancel in Blocks also works with Keypad arrows
                    sendKey(QApplication::focusWidget(), Qt::Key_Tab);
                    sendKey(QApplication::focusWidget(), Qt::Key_8, Qt::KeypadModifier);
                    CHECK(bs->currentFocusPane() == midiseq::gui::BlockStudioWidget::FocusPane::Tracker);
                    sendKey(QApplication::focusWidget(), Qt::Key_Escape);
                    CHECK(!window.isFocusSpotlightVisible());
                    CHECK(bs->currentFocusPane() == midiseq::gui::BlockStudioWidget::FocusPane::Events);

                    window.openTrackTimeline();
                }
            }

            // Clean up test mutations
            window.song().global_volume_events.clear();
            window.song().clearTempoNodes();
            window.song().global_volume_mode = midiseq::GlobalVolumeMode::CC11Expression;
            ga->refreshFromSong();
        }
    }

    // 13. Clip Timeline Layout M1 Markers, Scheme K1 Bar Ruler Control Box, Inline Editor,
    //     Transport Marker(/) Search Combo ([Mark1, Mark2) cursor follow) & Lines Checkbox (Option L1)
    {
        window.openTrackTimeline();
        pumpEventsMs(15);
        window.song().markers.clear();
        tl->refreshMarkerCombo();

        auto* m_combo = tl->markerCombo();
        CHECK(m_combo != nullptr && !m_combo->toolTip().isEmpty());
        // Global 'Lines' checkbox removed; each Marker controls show_vertical_line independently
        CHECK(tl->findChild<QCheckBox*>(QStringLiteral("timelineMarkerLinesCheck")) == nullptr);

        // Scheme K1: Up from Track 1 enters Bar ruler; Down returns to Track 1
        tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
        tl->setTimelineCursor(0, 0);
        CHECK(!tl->isTimelineCursorOnRuler());
        CHECK(tl->handleTimelineKeyInput(Qt::Key_Up, Qt::NoModifier));
        CHECK(tl->isTimelineCursorOnRuler());
        CHECK(tl->handleTimelineKeyInput(Qt::Key_Down, Qt::NoModifier));
        CHECK(!tl->isTimelineCursorOnRuler());

        // Enter on Bar ruler opens inline floating Marker editor -> type name + Enter creates Marker
        CHECK(tl->handleTimelineKeyInput(Qt::Key_Up, Qt::NoModifier));
        CHECK(tl->isTimelineCursorOnRuler());
        CHECK(tl->handleTimelineKeyInput(Qt::Key_Return, Qt::NoModifier));
        CHECK(tl->isInlineMarkerEditorVisible());
        auto* inline_edit = tl->findChild<QLineEdit*>(QStringLiteral("markerInlineNameEdit"));
        CHECK(inline_edit != nullptr && !inline_edit->toolTip().isEmpty());
        if (inline_edit) {
            inline_edit->setText(QStringLiteral("Intro"));
            QKeyEvent ret(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(inline_edit, &ret);
            pumpEventsMs(10);
        }
        CHECK(!tl->isInlineMarkerEditorVisible());
        CHECK(window.song().markers.size() == 1);
        CHECK(window.song().findMarkerAtTick(0) != nullptr);
        CHECK(window.song().findMarkerAtTick(0)->name == "Intro");

        // Undo / Redo Marker creation
        undo->undo();
        CHECK(window.song().markers.empty());
        undo->redo();
        CHECK(window.song().markers.size() == 1);

        // Move right to Bar 3, press 'v' to toggle pure vertical divider line
        const midiseq::Tick bar1 = 0;
        const midiseq::Tick bar2 = midiseq::kPPQ * 4;
        const midiseq::Tick bar3 = midiseq::kPPQ * 8;
        const midiseq::Tick bar5 = midiseq::kPPQ * 16;
        tl->setSnapGridTicks(midiseq::kPPQ * 4);
        tl->setTimelineCursorOnRuler(true, bar3);
        CHECK(tl->handleTimelineKeyInput(Qt::Key_V, Qt::NoModifier));
        CHECK(window.song().findMarkerAtTick(bar3) != nullptr);
        CHECK(window.song().findMarkerAtTick(bar3)->name.empty());

        // Add Mark2 ("Chorus") at Bar 5
        tl->upsertMarkerProgrammatic(bar5, QStringLiteral("Chorus"), 0x66BB6A, true);
        pumpEventsMs(10);

        // Verify Marker combo follows cursor in [Mark1, Mark2) intervals
        tl->setTimelineCursor(bar1, 0);
        CHECK(m_combo->lineEdit()->text().contains(QStringLiteral("Intro")));
        tl->setTimelineCursor(bar2, 0);
        CHECK(m_combo->lineEdit()->text().contains(QStringLiteral("Intro")));
        tl->setTimelineCursor(bar3, 0);  // pure vertical line does not shadow Intro!
        CHECK(m_combo->lineEdit()->text().contains(QStringLiteral("Intro")));
        tl->setTimelineCursor(bar5, 0);
        CHECK(m_combo->lineEdit()->text().contains(QStringLiteral("Chorus")));

        // Save current Extend / MarkerFont / MarkerFillOpacity state and verify sync + B2 visual extend + O1 opacity + QSettings persistence
        const bool orig_extend = tl->showMarkerExtend();
        const int orig_marker_font = tl->markerFontSizePx();
        const int orig_marker_op = midiseq::gui::UiThemeManager::instance().markerFillOpacityPercent();
        auto* m_extend = tl->markerExtendCheck();
        CHECK(m_extend != nullptr && m_extend->text() == QStringLiteral("Fill") && !m_extend->toolTip().isEmpty());

        // Per-bar inline Marker Line default: empty bar -> checked; existing Marker with line=false -> unchecked
        {
            tl->openInlineMarkerEditor(midiseq::kPPQ * 28);  // Bar 8 (no marker)
            auto* il_cb = tl->findChild<QCheckBox*>(QStringLiteral("markerInlineLineCheck"));
            CHECK(il_cb != nullptr && il_cb->isChecked());
            tl->closeInlineMarkerEditor(false, false);

            tl->upsertMarkerProgrammatic(midiseq::kPPQ * 28, QStringLiteral("NoLine"), 0x4DD0E1, false);
            tl->openInlineMarkerEditor(midiseq::kPPQ * 28);
            CHECK(il_cb != nullptr && !il_cb->isChecked());
            tl->closeInlineMarkerEditor(false, false);
            tl->removeMarkerAtTickProgrammatic(midiseq::kPPQ * 28);
        }

        // Extend (B2): visibly changes BOTH SongOverviewWidget AND Clip Timeline Bar ruler capsule width
        tl->setShowMarkerExtend(false, false);
        CHECK(!tl->showMarkerExtend());
        CHECK(!window.songOverview()->showMarkerRegionFill());
        pumpEventsMs(10);
        const QImage ov_no_ext = window.songOverview()->grab().toImage();
        const QImage tl_no_ext = tl->timelineCanvasWidget()->grab().toImage();

        tl->setShowMarkerExtend(true, false);
        CHECK(tl->showMarkerExtend());
        CHECK(window.songOverview()->showMarkerRegionFill());
        pumpEventsMs(10);
        const QImage ov_with_ext = window.songOverview()->grab().toImage();
        const QImage tl_with_ext = tl->timelineCanvasWidget()->grab().toImage();
        CHECK(ov_no_ext != ov_with_ext);
        CHECK(tl_no_ext != tl_with_ext);

        // Unified Marker Fill Opacity (Option O1): Settings slider+spinbox (default 35%, 10%-100%)
        auto* settings_w = window.findChild<midiseq::gui::SettingsWidget*>();
        auto* mf_spin = settings_w ? settings_w->markerFontSpin() : nullptr;
        auto* mop_slider = settings_w ? settings_w->markerFillOpacitySlider() : nullptr;
        auto* mop_spin = settings_w ? settings_w->markerFillOpacitySpin() : nullptr;
        CHECK(mf_spin != nullptr && !mf_spin->toolTip().isEmpty());
        CHECK(mop_slider != nullptr && !mop_slider->toolTip().isEmpty());
        CHECK(mop_spin != nullptr && !mop_spin->toolTip().isEmpty());
        CHECK(midiseq::gui::UiThemeManager::kDefaultMarkerFillOpacityPct == 35);
        CHECK(mop_slider && mop_slider->minimum() == 10 && mop_slider->maximum() == 100);
        midiseq::gui::UiThemeManager::instance().setMarkerFillOpacityPercent(15, false);
        pumpEventsMs(10);
        const QImage ov_op15 = window.songOverview()->grab().toImage();
        const QImage tl_op15 = tl->timelineCanvasWidget()->grab().toImage();
        midiseq::gui::UiThemeManager::instance().setMarkerFillOpacityPercent(90, false);
        pumpEventsMs(10);
        const QImage ov_op90 = window.songOverview()->grab().toImage();
        const QImage tl_op90 = tl->timelineCanvasWidget()->grab().toImage();
        CHECK(ov_op15 != ov_op90);
        CHECK(tl_op15 != tl_op90);
        if (settings_w && mop_slider && mop_spin) {
            settings_w->syncFromWidgets();
            CHECK(mop_slider->value() == 90 && mop_spin->value() == 90);
        }

        // Scheme MF1: Bar ruler height alignment + Ctrl+Wheel on ruler
        tl->setMarkerFontSizePx(10, false);
        const double ppt_before_wheel = tl->pixelsPerTick();
        {
            QWheelEvent ruler_wheel(QPointF(24.0, 10.0), QPointF(24.0, 10.0),
                                    QPoint(0, 0), QPoint(0, 120),
                                    Qt::NoButton, Qt::ControlModifier,
                                    Qt::NoScrollPhase, false);
            QApplication::sendEvent(tl->timelineCanvasWidget(), &ruler_wheel);
            pumpEventsMs(5);
        }
        CHECK(tl->markerFontSizePx() == 11);
        CHECK(tl->pixelsPerTick() == ppt_before_wheel);
        tl->setMarkerFontSizePx(16, false);
        CHECK(tl->rulerHeightPx() == 34);
        CHECK(tl->trackTable()->horizontalHeader()->height() == tl->rulerHeightPx());
        if (settings_w && mf_spin) {
            settings_w->syncFromWidgets();
            CHECK(mf_spin->value() == 16);
        }

        // QSettings round-trip persistence (uses temp INI so user config is untouched)
        {
            QTemporaryDir tmp_dir;
            CHECK(tmp_dir.isValid());
            const QString ini_path = tmp_dir.path() + QStringLiteral("/marker_ui.ini");
            QSettings tmp_set(ini_path, QSettings::IniFormat);
            tl->setShowMarkerExtend(false, false);
            tl->setMarkerFontSizePx(14, false);
            midiseq::gui::UiThemeManager::instance().setMarkerFillOpacityPercent(60, false);
            tl->saveMarkerUiSettings(tmp_set);
            midiseq::gui::UiThemeManager::instance().saveToSettings(tmp_set);
            tmp_set.sync();
            tl->setShowMarkerExtend(true, false);
            tl->setMarkerFontSizePx(10, false);
            midiseq::gui::UiThemeManager::instance().setMarkerFillOpacityPercent(35, false);
            tl->loadMarkerUiSettings(tmp_set);
            midiseq::gui::UiThemeManager::instance().loadFromSettings(tmp_set);
            CHECK(!tl->showMarkerExtend());
            CHECK(tl->markerFontSizePx() == 14);
            CHECK(midiseq::gui::UiThemeManager::instance().markerFillOpacityPercent() == 60);
            CHECK(!window.songOverview()->showMarkerRegionFill());
        }
        tl->setShowMarkerExtend(orig_extend, false);
        tl->setMarkerFontSizePx(orig_marker_font, false);
        midiseq::gui::UiThemeManager::instance().setMarkerFillOpacityPercent(orig_marker_op, false);

        // Scheme SB1 + Option A1: global theme-linked scrollbar QSS with hidden arrows
        CHECK(qApp->styleSheet().contains(QStringLiteral("QScrollBar:vertical")));
        CHECK(qApp->styleSheet().contains(QStringLiteral("height: 0px; width: 0px;")));
        {
            const QColor orig_accent = midiseq::gui::UiThemeManager::instance().focusAccentColor();
            const QString orig_qss = qApp->styleSheet();
            midiseq::gui::UiThemeManager::instance().setFocusAccentColor(QColor(56, 217, 169), false);
            CHECK(qApp->styleSheet() != orig_qss);
            midiseq::gui::UiThemeManager::instance().setFocusAccentColor(orig_accent, false);
        }

        // SongOverview renders Marker vertical lines visibly even when Extend is OFF
        {
            const bool prev_ext = tl->showMarkerExtend();
            tl->setShowMarkerExtend(false, false);
            const auto saved_markers = window.song().markers;
            pumpEventsMs(10);
            const QImage ov_with_lines = window.songOverview()->grab().toImage();
            window.song().markers.clear();
            window.songOverview()->refreshFromSong();
            pumpEventsMs(10);
            const QImage ov_no_markers = window.songOverview()->grab().toImage();
            CHECK(ov_with_lines != ov_no_markers);
            window.song().markers = saved_markers;
            window.songOverview()->refreshFromSong();
            tl->refreshMarkerCombo();
            tl->setShowMarkerExtend(prev_ext, false);
        }

        // Direct showPopup() on Marker combo MUST NEVER open native QComboBox popup;
        // Down moves highlight to row 1 and Key_Return immediately jumps cursor & playhead!
        tl->setTimelineCursor(bar1, 0);
        window.seekToPosition(bar1);
        m_combo->showPopup();
        pumpEventsMs(10);
        CHECK(!m_combo->view()->isVisible());
        auto* m_popup = tl->findChild<QListView*>(QStringLiteral("timelineMarkerSearchPopup"));
        CHECK(m_popup != nullptr && m_popup->isVisible());
        if (m_popup && m_popup->selectionModel()) {
            const auto sel_init = m_popup->selectionModel()->selectedRows();
            CHECK(sel_init.size() == 1 && sel_init.front().row() == 0);
        }
        {
            QKeyEvent dn_ev(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &dn_ev);
            pumpEventsMs(5);
        }
        if (m_popup && m_popup->selectionModel()) {
            const auto sel_dn = m_popup->selectionModel()->selectedRows();
            CHECK(sel_dn.size() == 1 && sel_dn.front().row() == 1);
        }
        {
            QKeyEvent ret_ev(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &ret_ev);
            pumpEventsMs(10);
        }
        CHECK(tl->timelineCursorTick() == bar5);
        CHECK(window.transportPositionTick() == bar5);

        // '/' shortcut focuses searchable Marker combo, filters live with inline autocomplete,
        // never jumps until Enter/click (Option C2), and jumps BOTH cursor & playhead!
        tl->setTimelineCursor(bar1, 0);
        window.seekToPosition(bar1);
        tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
        pumpEventsMs(10);
        {
            QKeyEvent sl_ov(QEvent::ShortcutOverride, Qt::Key_Slash, Qt::NoModifier, QStringLiteral("/"));
            QApplication::sendEvent(tl->timelineCanvasWidget(), &sl_ov);
            QKeyEvent sl_kp(QEvent::KeyPress, Qt::Key_Slash, Qt::NoModifier, QStringLiteral("/"));
            QApplication::sendEvent(tl->timelineCanvasWidget(), &sl_kp);
            pumpEventsMs(10);
        }
        CHECK(m_combo->lineEdit()->hasFocus());
        // Down/Up browsing must update BOTH popup selection highlight AND NOT move cursor/playhead
        CHECK(m_popup != nullptr && m_popup->isVisible());
        if (m_popup && m_popup->selectionModel()) {
            const auto sel0 = m_popup->selectionModel()->selectedRows();
            CHECK(sel0.size() == 1 && sel0.front().row() == 0);
        }
        {
            QKeyEvent dn_ev(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &dn_ev);
            pumpEventsMs(5);
        }
        if (m_popup && m_popup->selectionModel()) {
            const auto sel1 = m_popup->selectionModel()->selectedRows();
            CHECK(sel1.size() == 1 && sel1.front().row() == 1);
        }
        {
            QKeyEvent up_ev(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &up_ev);
            pumpEventsMs(5);
        }
        if (m_popup && m_popup->selectionModel()) {
            const auto sel_back = m_popup->selectionModel()->selectedRows();
            CHECK(sel_back.size() == 1 && sel_back.front().row() == 0);
        }
        CHECK(tl->timelineCursorTick() == bar1);
        CHECK(window.transportPositionTick() == bar1);

        // Live prefix filter + inline autocomplete ("ch" -> "Chorus" with "orus" selected)
        m_combo->lineEdit()->setText(QStringLiteral("ch"));
        emit m_combo->lineEdit()->textEdited(QStringLiteral("ch"));
        pumpEventsMs(5);
        CHECK(m_combo->model()->rowCount() == 1);
        CHECK(m_combo->lineEdit()->text() == QStringLiteral("Chorus"));
        CHECK(m_combo->lineEdit()->selectedText() == QStringLiteral("orus"));

        // Option C2: single-click on completed lineEdit must NOT jump
        {
            const QPointF p(6.0, 6.0);
            QMouseEvent click_ev(QEvent::MouseButtonPress, p, p, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &click_ev);
            pumpEventsMs(5);
        }
        CHECK(tl->timelineCursorTick() == bar1);
        CHECK(window.transportPositionTick() == bar1);

        // Backspace skips forced re-completion
        {
            QKeyEvent bs_ev(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &bs_ev);
            m_combo->lineEdit()->setText(QStringLiteral("ch"));
            emit m_combo->lineEdit()->textEdited(QStringLiteral("ch"));
            pumpEventsMs(5);
        }
        CHECK(m_combo->lineEdit()->text() == QStringLiteral("ch"));
        CHECK(!m_combo->lineEdit()->hasSelectedText());

        // Enter confirms jump (BOTH timeline cursor AND transport playhead move to bar5!)
        {
            QKeyEvent enter_ev(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &enter_ev);
            pumpEventsMs(10);
        }
        CHECK(tl->timelineCursorTick() == bar5);
        CHECK(window.transportPositionTick() == bar5);
        CHECK(m_combo->lineEdit()->text().contains(QStringLiteral("Chorus")));

        // Verify Up/Down navigation + Esc cancel restores focus and keeps cursor tick, playhead & active marker synced
        tl->focusPane(midiseq::gui::TrackTimelineWidget::FocusPane::ClipTimeline);
        pumpEventsMs(10);
        {
            QKeyEvent sl_ov(QEvent::ShortcutOverride, Qt::Key_Slash, Qt::NoModifier, QStringLiteral("/"));
            QApplication::sendEvent(tl->timelineCanvasWidget(), &sl_ov);
            QKeyEvent sl_kp(QEvent::KeyPress, Qt::Key_Slash, Qt::NoModifier, QStringLiteral("/"));
            QApplication::sendEvent(tl->timelineCanvasWidget(), &sl_kp);
            pumpEventsMs(10);
        }
        CHECK(m_combo->lineEdit()->hasFocus());
        {
            QKeyEvent dn_ev(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &dn_ev);
            QKeyEvent up_ev(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &up_ev);
            QKeyEvent esc_ev(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(m_combo->lineEdit(), &esc_ev);
            pumpEventsMs(10);
        }
        CHECK(!m_combo->lineEdit()->hasFocus());
        CHECK(tl->timelineCursorTick() == bar5);
        CHECK(window.transportPositionTick() == bar5);
        CHECK(m_combo->lineEdit()->text().contains(QStringLiteral("Chorus")));

        // Verify 2-row Inline Marker Editor (Option E1): double-click Bar ruler, Down/Space/Right/Space/Up, Esc cancel, click outside commits
        {
            const int bar7_x = static_cast<int>(std::llround(static_cast<double>(midiseq::kPPQ * 24) * tl->pixelsPerTick()));
            const QPointF ruler_pt(bar7_x + 4.0, 12.0);
            QMouseEvent dbl_ev(QEvent::MouseButtonDblClick, ruler_pt, ruler_pt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(tl->timelineCanvasWidget(), &dbl_ev);
            pumpEventsMs(10);
            CHECK(tl->isInlineMarkerEditorVisible());

            auto* edit_w = tl->findChild<QLineEdit*>(QStringLiteral("markerInlineNameEdit"));
            auto* line_cb = tl->findChild<QCheckBox*>(QStringLiteral("markerInlineLineCheck"));
            auto* sw0 = tl->findChild<QPushButton*>(QStringLiteral("markerInlineSwatch0"));
            auto* sw1 = tl->findChild<QPushButton*>(QStringLiteral("markerInlineSwatch1"));
            CHECK(edit_w != nullptr && line_cb != nullptr && sw0 != nullptr && sw1 != nullptr);
            if (edit_w && line_cb && sw0 && sw1) {
                CHECK(edit_w->y() < line_cb->y());  // 2-row vertical layout!
                edit_w->setText(QStringLiteral("TempDrop"));
                QKeyEvent dn(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
                QApplication::sendEvent(edit_w, &dn);
                CHECK(line_cb->hasFocus());
                const bool prev_line = line_cb->isChecked();
                QKeyEvent sp_ov(QEvent::ShortcutOverride, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
                QApplication::sendEvent(line_cb, &sp_ov);
                CHECK(sp_ov.isAccepted());
                QKeyEvent sp(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
                QApplication::sendEvent(line_cb, &sp);
                CHECK(line_cb->isChecked() != prev_line);
                CHECK(!window.engine().isPlaying());
                QKeyEvent rt1(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
                QApplication::sendEvent(line_cb, &rt1);
                CHECK(sw0->hasFocus());
                QKeyEvent rt2(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
                QApplication::sendEvent(sw0, &rt2);
                CHECK(sw1->hasFocus());
                QKeyEvent sp2(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
                QApplication::sendEvent(sw1, &sp2);
                CHECK(sw1->text() == QStringLiteral("✓"));
                QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
                QApplication::sendEvent(sw1, &up);
                CHECK(edit_w->hasFocus());
                // Option E1: Esc cancels without creating marker
                QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QApplication::sendEvent(edit_w, &esc);
                pumpEventsMs(10);
                CHECK(!tl->isInlineMarkerEditorVisible());
                CHECK(window.song().findMarkerAtTick(midiseq::kPPQ * 24) == nullptr);

                // Re-open with double-click and click outside to commit!
                QMouseEvent dbl_ev2(QEvent::MouseButtonDblClick, ruler_pt, ruler_pt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(tl->timelineCanvasWidget(), &dbl_ev2);
                pumpEventsMs(10);
                CHECK(tl->isInlineMarkerEditorVisible());
                edit_w->setText(QStringLiteral("Bridge"));
                const QPointF outside_pt(10.0, 220.0);
                QMouseEvent out_press(QEvent::MouseButtonPress, outside_pt, outside_pt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(tl->timelineCanvasWidget(), &out_press);
                pumpEventsMs(10);
                CHECK(!tl->isInlineMarkerEditorVisible());
                const auto* m_bridge = window.song().findMarkerAtTick(midiseq::kPPQ * 24);
                CHECK(m_bridge != nullptr && m_bridge->name == "Bridge");
            }
        }

        // Shift+Right on Bar ruler creates full-track time-range selection spanning ALL visual rows
        tl->setTimelineCursorOnRuler(true, bar1);
        CHECK(tl->handleTimelineKeyInput(Qt::Key_Right, Qt::ShiftModifier));
        CHECK(tl->hasTimelineRangeSelection());

        // Delete on Bar ruler (after Esc clears range selection) removes pure vertical line at Bar 3
        CHECK(tl->handleTimelineKeyInput(Qt::Key_Escape, Qt::NoModifier));
        CHECK(!tl->hasTimelineRangeSelection());
        tl->setTimelineCursorOnRuler(true, bar3);
        CHECK(tl->handleTimelineKeyInput(Qt::Key_Delete, Qt::NoModifier));
        CHECK(window.song().findMarkerAtTick(bar3) == nullptr);

        // Clean up markers
        window.song().markers.clear();
        tl->refreshMarkerCombo();
        tl->setTimelineCursorOnRuler(false, 0);
    }

    // Batch 2 regression: P1-5 dynamic recompile debounce + P1-6 MIDI Clock default OFF & QSettings round-trip
    {
        window.engine().stop();
        pumpEventsMs(20);
        CHECK(window.currentRecompileDebounceMs() == 20);
        window.engine().play();
        pumpEventsMs(20);
        CHECK(window.currentRecompileDebounceMs() == 70);
        window.engine().stop();
        pumpEventsMs(20);
        CHECK(window.currentRecompileDebounceMs() == 20);

        const bool orig_clock = window.sendMidiClockEnabled();
        QTemporaryDir clk_tmp;
        CHECK(clk_tmp.isValid());
        {
            QSettings empty_clk(clk_tmp.filePath(QStringLiteral("empty_clk.ini")), QSettings::IniFormat);
            window.loadMidiClockSettings(empty_clk);
            CHECK(!window.sendMidiClockEnabled());
            CHECK(!window.sendClockAction()->isChecked());
        }
        {
            QSettings rt_clk(clk_tmp.filePath(QStringLiteral("rt_clk.ini")), QSettings::IniFormat);
            window.setSendMidiClock(true, false);
            CHECK(window.sendMidiClockEnabled());
            CHECK(window.sendClockAction()->isChecked());
            window.saveMidiClockSettings(rt_clk);
            window.setSendMidiClock(false, false);
            CHECK(!window.sendMidiClockEnabled());
            window.loadMidiClockSettings(rt_clk);
            CHECK(window.sendMidiClockEnabled());
            CHECK(window.sendClockAction()->isChecked());
        }
        window.setSendMidiClock(orig_clock, false);
    }

    // HybridSynths IPC v1.1 mock-QLocalServer integration test (Flow C + Stop Gate + Panic + Settings)
    {
        QTemporaryDir sock_dir;
        CHECK(sock_dir.isValid());
        const QString sock_path = sock_dir.filePath(QStringLiteral("control.sock"));
        qputenv("HYBRIDSYNTHS_CONTROL_SOCK", sock_path.toLocal8Bit());

        QLocalServer server;
        QLocalServer::removeServer(sock_path);
        CHECK(server.listen(sock_path));

        bool delay_apply = false;
        QLocalSocket* held_apply_sock = nullptr;
        QString next_apply_mode = QStringLiteral("ok_ready");
        QString last_cmd;

        QObject::connect(&server, &QLocalServer::newConnection, &server, [&]() {
            while (QLocalSocket* conn = server.nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                QObject::connect(conn, &QLocalSocket::readyRead, conn, [&, conn, buf]() {
                    buf->append(conn->readAll());
                    const int nl = buf->indexOf('\n');
                    if (nl < 0) return;
                    const QByteArray raw_line = buf->left(nl);
                    const QJsonObject req = QJsonDocument::fromJson(raw_line).object();
                    const QString cmd = req.value(QStringLiteral("cmd")).toString();
                    last_cmd = cmd;
                    QJsonObject resp;
                    if (cmd == QStringLiteral("ping")) {
                        resp[QStringLiteral("ok")] = true;
                        resp[QStringLiteral("running")] = true;
                        resp[QStringLiteral("starting")] = false;
                        resp[QStringLiteral("restarting")] = false;
                        resp[QStringLiteral("clientName")] = QStringLiteral("HybridSynths");
                        resp[QStringLiteral("alsaPort")] = QStringLiteral("128:0");
                        resp[QStringLiteral("instances")] = 2;
                        resp[QStringLiteral("engines")] = QJsonArray{QStringLiteral("syxg100"), QStringLiteral("vst3")};
                    } else if (cmd == QStringLiteral("ensure_running")) {
                        resp[QStringLiteral("ok")] = true;
                        resp[QStringLiteral("running")] = true;
                        resp[QStringLiteral("clientName")] = QStringLiteral("HybridSynths");
                        resp[QStringLiteral("alsaPort")] = QStringLiteral("128:0");
                    } else if (cmd == QStringLiteral("dump_state")) {
                        resp[QStringLiteral("ok")] = true;
                        resp[QStringLiteral("running")] = true;
                        resp[QStringLiteral("state")] = QJsonObject{{QStringLiteral("instances"), 2}, {QStringLiteral("outputGain"), 0.9}};
                    } else if (cmd == QStringLiteral("apply_state")) {
                        if (delay_apply) {
                            held_apply_sock = conn;
                            return;
                        }
                        if (next_apply_mode == QStringLiteral("busy")) {
                            resp[QStringLiteral("ok")] = false;
                            resp[QStringLiteral("code")] = QStringLiteral("BUSY");
                            resp[QStringLiteral("error")] = QStringLiteral("Busy");
                        } else if (next_apply_mode == QStringLiteral("engine_failed")) {
                            resp[QStringLiteral("ok")] = false;
                            resp[QStringLiteral("code")] = QStringLiteral("ENGINE_FAILED");
                            resp[QStringLiteral("error")] = QStringLiteral("Crashed");
                        } else if (next_apply_mode == QStringLiteral("vst_warn")) {
                            resp[QStringLiteral("ok")] = true;
                            resp[QStringLiteral("restarted")] = true;
                            resp[QStringLiteral("alsaPort")] = QStringLiteral("129:0");
                            resp[QStringLiteral("hasVstAsyncLoad")] = true;
                            resp[QStringLiteral("vstReady")] = false;
                            resp[QStringLiteral("vstErrors")] = QJsonArray{QStringLiteral("inst 1 timeout")};
                        } else {
                            resp[QStringLiteral("ok")] = true;
                            resp[QStringLiteral("restarted")] = false;
                            resp[QStringLiteral("alsaPort")] = QStringLiteral("128:0");
                            resp[QStringLiteral("hasVstAsyncLoad")] = false;
                            resp[QStringLiteral("vstReady")] = true;
                            resp[QStringLiteral("vstErrors")] = QJsonArray{};
                        }
                    }
                    QByteArray out = QJsonDocument(resp).toJson(QJsonDocument::Compact);
                    out.append('\n');
                    conn->write(out);
                    conn->flush();
                    conn->disconnectFromServer();
                });
            }
        });

        auto* client = window.hybridSynthsClient();
        CHECK(client != nullptr);
        {
            bool got = false;
            midiseq::gui::HybridSynthsClient::PingResult pr;
            client->ping([&](const auto& r) { pr = r; got = true; });
            pumpEventsMs(50);
            CHECK(got && pr.ok && pr.running && !pr.starting && pr.instances == 2);
        }
        {
            bool got = false;
            midiseq::gui::HybridSynthsClient::DumpStateResult dr;
            client->dumpState(true, [&](const auto& r) { dr = r; got = true; });
            pumpEventsMs(50);
            CHECK(got && dr.ok && dr.state_json.find("\"instances\":2") != std::string::npos);
        }
        {
            next_apply_mode = QStringLiteral("vst_warn");
            bool got = false;
            midiseq::gui::HybridSynthsClient::ApplyStateResult ar;
            client->applyState(R"({"instances":2})", QStringLiteral("test.msq.json"), true,
                               [&](const auto& r) { ar = r; got = true; });
            pumpEventsMs(50);
            CHECK(got && ar.ok && ar.restarted && !ar.vst_ready && ar.vst_errors.size() == 1);
        }
        {
            next_apply_mode = QStringLiteral("busy");
            bool got = false;
            midiseq::gui::HybridSynthsClient::ApplyStateResult ar;
            client->applyState(R"({"instances":2})", QStringLiteral("test.msq.json"), true,
                               [&](const auto& r) { ar = r; got = true; });
            pumpEventsMs(50);
            CHECK(got && !ar.ok && ar.code == QStringLiteral("BUSY"));
        }
        {
            next_apply_mode = QStringLiteral("engine_failed");
            bool got = false;
            midiseq::gui::HybridSynthsClient::ApplyStateResult ar;
            client->applyState(R"({"instances":2})", QStringLiteral("test.msq.json"), true,
                               [&](const auto& r) { ar = r; got = true; });
            pumpEventsMs(50);
            CHECK(got && !ar.ok && ar.code == QStringLiteral("ENGINE_FAILED"));
        }

        // Flow C Stop Gate + Panic escape valve
        {
            const bool orig_restore = window.hybridSynthsAutoRestoreEnabled();
            window.setHybridSynthsAutoRestore(true, false);
            delay_apply = true;
            held_apply_sock = nullptr;
            midiseq::Song hs_song = window.song();
            hs_song.setHybridSynthsStateJson(R"({"instances":2})");
            hs_song.clearStartupSysEx();
            window.applyLoadedSong(std::move(hs_song), QStringLiteral("/tmp/hs_test.msq.json"), true);
            CHECK(window.isHybridSynthsRestoring());
            window.togglePlayPause();
            pumpEventsMs(40);
            CHECK(!window.engine().isPlaying());
            CHECK(last_cmd == QStringLiteral("apply_state"));
            // Panic cancels in-flight restore and unlocks Play immediately
            window.panicAction()->trigger();
            pumpEventsMs(20);
            CHECK(!window.isHybridSynthsRestoring());
            if (held_apply_sock) {
                held_apply_sock->abort();
                held_apply_sock = nullptr;
            }
            delay_apply = false;
            next_apply_mode = QStringLiteral("ok_ready");
            window.setHybridSynthsAutoRestore(orig_restore, false);
        }

        // Flow C normal ok+vstReady immediately unlocks Play (no 800 ms wait)
        {
            const bool orig_restore = window.hybridSynthsAutoRestoreEnabled();
            window.setHybridSynthsAutoRestore(true, false);
            midiseq::Song hs_song = window.song();
            hs_song.setHybridSynthsStateJson(R"({"instances":2})");
            hs_song.clearStartupSysEx();
            window.applyLoadedSong(std::move(hs_song), QStringLiteral("/tmp/hs_test_ok.msq.json"), true);
            pumpEventsMs(60);
            CHECK(!window.isHybridSynthsRestoring());
            window.togglePlayPause();
            pumpEventsMs(20);
            CHECK(window.engine().isPlaying());
            window.engine().stop();
            pumpEventsMs(20);
            window.setHybridSynthsAutoRestore(orig_restore, false);
        }

        // Settings persistence round-trip on temp INI (user config untouched)
        {
            const bool orig_dump = window.hybridSynthsAutoDumpEnabled();
            const bool orig_rest = window.hybridSynthsAutoRestoreEnabled();
            QTemporaryDir ini_tmp;
            CHECK(ini_tmp.isValid());
            QSettings empty_hs(ini_tmp.filePath(QStringLiteral("empty_hs.ini")), QSettings::IniFormat);
            window.loadHybridSynthsSettings(empty_hs);
            CHECK(window.hybridSynthsAutoDumpEnabled());
            CHECK(window.hybridSynthsAutoRestoreEnabled());

            QSettings rt_hs(ini_tmp.filePath(QStringLiteral("rt_hs.ini")), QSettings::IniFormat);
            window.setHybridSynthsAutoDump(false, false);
            window.setHybridSynthsAutoRestore(false, false);
            window.saveHybridSynthsSettings(rt_hs);
            window.setHybridSynthsAutoDump(true, false);
            window.setHybridSynthsAutoRestore(true, false);
            window.loadHybridSynthsSettings(rt_hs);
            CHECK(!window.hybridSynthsAutoDumpEnabled());
            CHECK(!window.hybridSynthsAutoRestoreEnabled());

            window.setHybridSynthsAutoDump(orig_dump, false);
            window.setHybridSynthsAutoRestore(orig_rest, false);
        }

        server.close();
        QLocalServer::removeServer(sock_path);
        qunsetenv("HYBRIDSYNTHS_CONTROL_SOCK");
    }

    if (g_failures == 0) {
        std::cout << "All Phase 3 GUI tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " GUI test assertion(s) failed.\n";
    return 1;
}
