#include "BlockCcMatrixDialog.hpp"
#include "BlockStudioWidget.hpp"
#include "EventListWidget.hpp"
#include "MainWindow.hpp"
#include "ParamCcBindingUi.hpp"
#include "PianoRollWidget.hpp"
#include "ProcessorEditorDialog.hpp"
#include "SettingsWidget.hpp"
#include "TrackTimelineWidget.hpp"
#include "TrackerEditorWidget.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QThread>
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

    QApplication app(argc, argv);

    midiseq::gui::MainWindow window;
    window.show();
    pumpEventsMs(30);

    auto* timeline = window.trackTimeline();
    auto* undo = window.undoStack();
    CHECK(timeline != nullptr);
    CHECK(undo != nullptr);

    // 1. Open both Piano Roll and Tracker Editor on a clip referencing BS1
    uint64_t bs1_clip = 0;
    for (const auto& c : window.song().clips) {
        if (c.block_id == "BS1") {
            bs1_clip = c.id;
            break;
        }
    }
    CHECK(bs1_clip != 0);
    timeline->selectClip(bs1_clip);
    CHECK(timeline->selectedBlockId() == QStringLiteral("BS1"));
    window.openPianoRollForSelected();
    window.openTrackerForSelected();

    auto* pr = window.pianoRoll();
    auto* trk = window.trackerEditor();
    CHECK(pr != nullptr && pr->blockId() == QStringLiteral("BS1"));
    CHECK(trk != nullptr && trk->blockId() == QStringLiteral("BS1"));

    // 1b. Regression: closing & reopening MDI subwindows must restore inner widget visibility
    {
        QWidget* pr_sub = pr->parentWidget();
        CHECK(pr_sub != nullptr);
        pr_sub->close();
        pumpEventsMs(20);
        CHECK(!pr_sub->isVisible());
        window.openPianoRollForSelected();
        pumpEventsMs(20);
        CHECK(pr_sub->isVisible() && pr->isVisible());

        QWidget* trk_sub = trk->parentWidget();
        CHECK(trk_sub != nullptr);
        trk_sub->close();
        pumpEventsMs(20);
        CHECK(!trk_sub->isVisible());
        window.openTrackerForSelected();
        pumpEventsMs(20);
        CHECK(trk_sub->isVisible() && trk->isVisible());
    }

    // 2. Piano Roll programmatic note add syncs immediately to BS1 and Tracker
    const size_t bs1_before = window.song().findBlock("BS1")->notes().size();
    const uint64_t added_id = pr->addNoteProgrammatic(0, 240, 72, 110);
    CHECK(added_id != 0);
    CHECK(window.song().findBlock("BS1")->notes().size() == bs1_before + 1);

    // Undo removes it
    undo->undo();
    CHECK(window.song().findBlock("BS1")->notes().size() == bs1_before);
    // Redo restores it
    undo->redo();
    CHECK(window.song().findBlock("BS1")->notes().size() == bs1_before + 1);

    // 3. Create a fresh block clip on track 3 and test Tracker QWERTY entry
    timeline->selectTrack(3);
    const uint64_t fresh_clip_id = timeline->createNewBlockClipOnSelectedTrack(0);
    CHECK(fresh_clip_id != 0);
    const QString fresh_id = timeline->selectedBlockId();
    CHECK(!fresh_id.isEmpty());
    window.openPianoRollForSelected();
    window.openTrackerForSelected();
    CHECK(pr->blockId() == fresh_id);
    CHECK(trk->blockId() == fresh_id);

    // Clear initial seed note so QWERTY entry results are deterministic
    trk->setCursor(0, 0);
    trk->setBaseOctave(4);
    trk->setEditStep(2);
    CHECK(trk->handleKeyInput(Qt::Key_Delete));
    CHECK(window.song().findBlock(fresh_id.toStdString())->notes().empty());

    // Enter Z (C-4 = 60) at row 0 -> cursor moves by editStep=2 to row 2
    CHECK(trk->handleKeyInput(Qt::Key_Z));
    CHECK(trk->cursorRow() == 2);
    // Scheme Q2: upper-row keys (E, Q, 2) are NOT bound in Tracker
    CHECK(!trk->handleKeyInput(Qt::Key_E));
    CHECK(!trk->handleKeyInput(Qt::Key_Q));
    CHECK(!trk->handleKeyInput(Qt::Key_2));
    // Press ] (+Oct -> Oct 5), then C (E-5 = 76) at row 2 -> cursor moves to row 4
    CHECK(trk->handleKeyInput(Qt::Key_BracketRight));
    CHECK(trk->baseOctave() == 5);
    CHECK(trk->handleKeyInput(Qt::Key_C));
    CHECK(trk->cursorRow() == 4);
    CHECK(trk->handleKeyInput(Qt::Key_BracketLeft));
    CHECK(trk->baseOctave() == 4);

    auto* fresh_blk = window.song().findBlock(fresh_id.toStdString());
    CHECK(fresh_blk != nullptr && fresh_blk->notes().size() == 2);
    CHECK(fresh_blk->notes()[0].pitch == 60);
    CHECK(fresh_blk->notes()[1].pitch == 76);

    // 4. Test Ctrl+Down delay nudge on row 0 note (+10 ticks)
    trk->setCursor(0, 0);
    CHECK(trk->handleKeyInput(Qt::Key_Down, Qt::ControlModifier));
    CHECK(window.song().findBlock(fresh_id.toStdString())->notes()[0].start_tick == 10);

    // 5. Test OFF insertion at row 1 -> trims row 0 note duration
    trk->setCursor(1, 0);
    CHECK(trk->handleKeyInput(Qt::Key_QuoteLeft));
    CHECK(window.song().findBlock(fresh_id.toStdString())->notes()[0].duration_tick ==
          (fresh_blk->ticksPerRow() - 10));

    // 6. Test Velocity Interpolation across rows 0..2
    trk->setCursor(0, 0, false);
    trk->setCursor(2, 0, true);
    trk->interpolateSelectionVelocity(40, 120);
    CHECK(window.song().findBlock(fresh_id.toStdString())->notes()[0].velocity == 40);
    CHECK(window.song().findBlock(fresh_id.toStdString())->notes()[1].velocity == 120);

    // 7. Undo reverts interpolation, OFF, and delay nudge identically
    undo->undo();  // Undo interpolate
    CHECK(window.song().findBlock(fresh_id.toStdString())->notes()[0].velocity == 100);
    undo->undo();  // Undo OFF
    undo->undo();  // Undo delay nudge
    CHECK(window.song().findBlock(fresh_id.toStdString())->notes()[0].start_tick == 0);
    undo->redo();  // Redo delay nudge
    CHECK(window.song().findBlock(fresh_id.toStdString())->notes()[0].start_tick == 10);

    // 7b. Controller Lane switching: Pitch Bend & CC 74 ramps + Clear + Undo/Redo + paint smoke
    pumpEventsMs(20);  // Velocity mode paint
    pr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::PitchBend);
    CHECK(pr->controllerLaneMode() == midiseq::gui::ControllerLaneMode::PitchBend);
    pr->drawControllerRampProgrammatic(0, 0, 960, 8191, 120);
    {
        const auto* blk = window.song().findBlock(fresh_id.toStdString());
        CHECK(blk != nullptr && blk->hasPitchBend());
        CHECK(blk->pitchBendEvents().front().tick == 0 && blk->pitchBendEvents().front().value == 0);
        CHECK(blk->pitchBendEvents().back().tick == 960 && blk->pitchBendEvents().back().value == 8191);
    }
    pumpEventsMs(20);  // Pitch Bend mode paint
    undo->undo();
    CHECK(!window.song().findBlock(fresh_id.toStdString())->hasPitchBend());
    undo->redo();
    CHECK(window.song().findBlock(fresh_id.toStdString())->hasPitchBend());

    pr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::ControlChange, 74);
    CHECK(pr->controllerLaneMode() == midiseq::gui::ControllerLaneMode::ControlChange);
    CHECK(pr->activeCcNumber() == 74);
    pr->drawControllerRampProgrammatic(0, 20, 960, 120, 120);
    {
        const auto* blk = window.song().findBlock(fresh_id.toStdString());
        CHECK(blk != nullptr && blk->hasCC(74));
        CHECK(blk->ccEvents().front().tick == 0 && blk->ccEvents().front().value == 20);
        CHECK(blk->ccEvents().back().tick == 960 && blk->ccEvents().back().value == 120);
    }
    pumpEventsMs(20);  // CC 74 mode paint

    pr->clearActiveControllerLane();
    CHECK(!window.song().findBlock(fresh_id.toStdString())->hasCC(74));
    undo->undo();
    CHECK(window.song().findBlock(fresh_id.toStdString())->hasCC(74));

    // Also smoke-test Custom CC selection (e.g. CC 16)
    pr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::ControlChange, 16);
    CHECK(pr->activeCcNumber() == 16);
    pumpEventsMs(20);

    // 7c. Full-keyboard grid editing in Piano Roll (Navigate + Note Edit Mode + Keypad NumLock)
    {
        auto* kbd_blk = window.song().findBlock(fresh_id.toStdString());
        CHECK(kbd_blk != nullptr);
        const QString kbd_id = QStringLiteral("PRKBD");
        window.song().createBlock(kbd_id.toStdString(), "Kbd Test", 0, 4 * midiseq::kPPQ, 4);
        pr->setContext(kbd_id, -1, 0);
        pr->setSnapGridTicks(midiseq::kPPQ / 4);  // 240 ticks (1/16)
        pr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::Velocity);
        pr->focusCanvas();
        pumpEventsMs(15);

        auto sendPrKey = [&](int key, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QKeyEvent ev(QEvent::KeyPress, key, mods);
            QApplication::sendEvent(pr->canvasWidget(), &ev);
        };

        // Arrow navigation
        CHECK(pr->cursorTick() == 0 && pr->cursorPitch() == 60);
        sendPrKey(Qt::Key_Right);
        sendPrKey(Qt::Key_Right);
        sendPrKey(Qt::Key_Up);
        sendPrKey(Qt::Key_Up);
        CHECK(pr->cursorTick() == 480 && pr->cursorPitch() == 62);

        // Keypad Ins (NumLock OFF) inserts note & STAYS in Navigate Mode
        sendPrKey(Qt::Key_Insert, Qt::KeypadModifier);
        CHECK(!pr->isNoteEditMode());
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().size() == 1);
        const auto n1 = window.song().findBlock(kbd_id.toStdString())->notes().front();
        CHECK(n1.start_tick == 480 && n1.pitch == 62 && n1.duration_tick == 240 && n1.velocity == 100);

        // Keypad 0 (NumLock ON) inserts another note & STAYS in Navigate Mode
        sendPrKey(Qt::Key_Right);
        sendPrKey(Qt::Key_0, Qt::KeypadModifier);
        CHECK(!pr->isNoteEditMode());
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().size() == 2);

        // Keypad . (NumLock ON) deletes note under cursor WITHOUT triggering MainWindow Forward (.)
        const midiseq::Tick pos_before = window.transportPositionTick();
        sendPrKey(Qt::Key_Period, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().size() == 1);
        CHECK(window.transportPositionTick() == pos_before);

        // Enter Note Edit Mode on remaining note (480, D4)
        sendPrKey(Qt::Key_Left);
        CHECK(pr->cursorTick() == 480 && pr->cursorPitch() == 62);
        sendPrKey(Qt::Key_Enter, Qt::KeypadModifier);
        CHECK(pr->isNoteEditMode());

        // In Note Edit Mode: Ins / Keypad 0 lengthens duration, Del / Keypad . shortens duration
        sendPrKey(Qt::Key_Insert, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().front().duration_tick == 480);
        sendPrKey(Qt::Key_0, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().front().duration_tick == 720);
        sendPrKey(Qt::Key_Period, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().front().duration_tick == 480);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().size() == 1);  // did NOT delete

        // Arrow keys move note
        sendPrKey(Qt::Key_Right);
        sendPrKey(Qt::Key_Up);
        {
            const auto& mn = window.song().findBlock(kbd_id.toStdString())->notes().front();
            CHECK(mn.start_tick == 720 && mn.pitch == 63);
        }

        // + / - adjust Velocity in Velocity lane mode
        sendPrKey(Qt::Key_Plus, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().front().velocity == 108);
        sendPrKey(Qt::Key_Minus, Qt::KeypadModifier);
        sendPrKey(Qt::Key_Minus, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().front().velocity == 92);

        // + / - adjust CC value in CC lane mode
        pr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::ControlChange, 74);
        sendPrKey(Qt::Key_Plus, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->hasCC(74));
        CHECK(window.song().findBlock(kbd_id.toStdString())->ccEvents().back().value == 72);
        sendPrKey(Qt::Key_Minus, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->ccEvents().back().value == 64);

        // + / - adjust Pitch Bend in PitchBend lane mode
        pr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::PitchBend);
        sendPrKey(Qt::Key_Plus, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->hasPitchBend());
        CHECK(window.song().findBlock(kbd_id.toStdString())->pitchBendEvents().back().value == 512);
        sendPrKey(Qt::Key_Minus, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->pitchBendEvents().back().value == 0);

        // Enter exits Note Edit Mode and commits a SINGLE Undo entry
        const int undo_before = undo->index();
        sendPrKey(Qt::Key_Return);
        CHECK(!pr->isNoteEditMode());
        CHECK(undo->index() == undo_before + 1);
        undo->undo();
        {
            const auto* restored = window.song().findBlock(kbd_id.toStdString());
            CHECK(restored->notes().size() == 1);
            CHECK(restored->notes().front().start_tick == 480);
            CHECK(restored->notes().front().pitch == 62);
            CHECK(restored->notes().front().duration_tick == 240);
            CHECK(restored->notes().front().velocity == 100);
            CHECK(!restored->hasCC(74));
            CHECK(!restored->hasPitchBend());
        }

        // Escape cancels in-progress edits without adding an Undo entry
        const int undo_pre_esc = undo->index();
        pr->setKeyboardCursor(480, 62);
        sendPrKey(Qt::Key_Return);
        CHECK(pr->isNoteEditMode());
        sendPrKey(Qt::Key_Up);
        sendPrKey(Qt::Key_Insert, Qt::KeypadModifier);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().front().pitch == 63);
        sendPrKey(Qt::Key_Escape);
        CHECK(!pr->isNoteEditMode());
        CHECK(undo->index() == undo_pre_esc);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().front().pitch == 62);
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().front().duration_tick == 240);

        // Top-row number keys (1..9 = 1..9 grid units, 0 = 10 grid units) insert notes directly
        // without changing Keypad 0 (Ins) semantics
        pr->setKeyboardCursor(960, 64);
        sendPrKey(Qt::Key_3, Qt::NoModifier);
        CHECK(!pr->isNoteEditMode());
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().back().duration_tick == 720);

        pr->setKeyboardCursor(0, 65);
        sendPrKey(Qt::Key_0, Qt::NoModifier);
        CHECK(!pr->isNoteEditMode());
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().back().duration_tick == 2400);

        // Keypad 0 (NumLock ON) reuses remembered 2400-tick duration when Remember Note Length is ON,
        // and falls back to 1 grid unit (240 ticks) when disabled.
        const bool saved_mem_opt = midiseq::gui::PianoRollWidget::rememberLastNoteLength();
        midiseq::gui::PianoRollWidget::setRememberLastNoteLength(true, false);
        pr->setKeyboardCursor(240, 66);
        sendPrKey(Qt::Key_0, Qt::KeypadModifier);
        CHECK(!pr->isNoteEditMode());
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().back().duration_tick == 2400);

        midiseq::gui::PianoRollWidget::setRememberLastNoteLength(false, false);
        pr->setKeyboardCursor(480, 67);
        sendPrKey(Qt::Key_0, Qt::KeypadModifier);
        CHECK(!pr->isNoteEditMode());
        CHECK(window.song().findBlock(kbd_id.toStdString())->notes().back().duration_tick == 240);
        midiseq::gui::PianoRollWidget::setRememberLastNoteLength(saved_mem_opt, false);

        // In Note Edit Mode, top-row digits buffer length (applied on Enter, staying in Note Edit Mode);
        // Keypad 0 still adds +step.
        sendPrKey(Qt::Key_Return);
        CHECK(pr->isNoteEditMode());
        sendPrKey(Qt::Key_4, Qt::NoModifier);
        CHECK(pr->lengthInputBuffer() == QStringLiteral("4"));
        sendPrKey(Qt::Key_Return);
        CHECK(pr->isNoteEditMode());
        CHECK(pr->lengthInputBuffer().isEmpty());
        {
            const auto* sn = window.song().findBlock(kbd_id.toStdString())->findNote(pr->selectedNoteId());
            CHECK(sn != nullptr && sn->duration_tick == 960);
        }
        sendPrKey(Qt::Key_0, Qt::KeypadModifier);
        {
            const auto* sn = window.song().findBlock(kbd_id.toStdString())->findNote(pr->selectedNoteId());
            CHECK(sn != nullptr && sn->duration_tick == 1200);
        }
        sendPrKey(Qt::Key_Escape);
        CHECK(!pr->isNoteEditMode());

        // Keypad * extends block by +1 bar; Keypad / shrinks by -1 bar (blocked if bar has notes or at 1 bar)
        const QString bar_id = QStringLiteral("PRBAR");
        window.song().createBlock(bar_id.toStdString(), "Bar Test", 0, 4 * midiseq::kPPQ, 4);
        pr->setContext(bar_id, -1, 0);
        pr->focusCanvas();
        pumpEventsMs(10);

        // At 1 bar minimum, / must NOT shrink
        sendPrKey(Qt::Key_Slash, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bar_id.toStdString())->length_ticks == 4 * midiseq::kPPQ);

        // * extends 1 -> 2 bars
        sendPrKey(Qt::Key_Asterisk, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bar_id.toStdString())->length_ticks == 8 * midiseq::kPPQ);

        // Add note in bar 2; / must be BLOCKED while bar 2 contains a note
        const uint64_t b2_note = pr->addNoteProgrammatic(4 * midiseq::kPPQ, 240, 60, 100);
        CHECK(b2_note != 0);
        sendPrKey(Qt::Key_Slash, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bar_id.toStdString())->length_ticks == 8 * midiseq::kPPQ);

        // Delete note in bar 2; now / shrinks 2 -> 1 bar
        CHECK(pr->deleteNoteProgrammatic(b2_note));
        sendPrKey(Qt::Key_Slash, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bar_id.toStdString())->length_ticks == 4 * midiseq::kPPQ);

        // Undo reverts shrink back to 2 bars
        undo->undo();
        CHECK(window.song().findBlock(bar_id.toStdString())->length_ticks == 8 * midiseq::kPPQ);

        // Clean up temporary blocks
        pr->setContext(fresh_id, -1, 0);
        window.song().deleteBlock(bar_id.toStdString());
        window.song().deleteBlock(kbd_id.toStdString());
    }

    // 8. Stage 1 Block Studio & modeless Insert-FX editor workflow
    window.openBlockStudio(QStringLiteral("ARP"));
    pumpEventsMs(25);
    auto* bs = window.blockStudio();
    CHECK(bs != nullptr && bs->isVisible());
    CHECK(bs->selectedBlockId() == QStringLiteral("ARP"));

    // Create a fresh block in Block Studio
    const QString studio_blk = bs->createNewBlockProgrammatic(QStringLiteral("ST"));
    CHECK(!studio_blk.isEmpty() && bs->selectedBlockId() == studio_blk);
    CHECK(window.song().findBlock(studio_blk.toStdString()) != nullptr);

    // Add ChordGenerator + Arpeggiator Insert FX slots
    CHECK(bs->addProcessorToSelected(QStringLiteral("ChordGenerator")));
    CHECK(bs->addProcessorToSelected(QStringLiteral("Arpeggiator")));
    CHECK(window.song().findBlock(studio_blk.toStdString())->processors().size() == 2);

    // Reorder & bypass FX slot
    CHECK(bs->moveProcessorInSelected(1, 0));
    CHECK(window.song().findBlock(studio_blk.toStdString())->processors().stage(0)->name() == "Arpeggiator");
    CHECK(bs->setProcessorEnabledInSelected(0, false));
    CHECK(!window.song().findBlock(studio_blk.toStdString())->processors().stage(0)->isEnabled());
    CHECK(bs->setProcessorEnabledInSelected(0, true));

    // Restore Chord -> Arp order and open modeless FX editor dialog
    CHECK(bs->moveProcessorInSelected(0, 1));
    bs->openProcessorEditor(1);
    pumpEventsMs(20);
    auto* fx_dlg = bs->processorEditor();
    CHECK(fx_dlg != nullptr && fx_dlg->isVisible());
    CHECK(fx_dlg->blockId() == studio_blk && fx_dlg->stageIndex() == 1);

    // Render to new static block (source algorithmic block stays intact)
    const QString rendered_id = bs->renderSelectedToNewBlock();
    CHECK(!rendered_id.isEmpty() && rendered_id != studio_blk);
    CHECK(window.song().findBlock(rendered_id.toStdString())->processors().empty());
    CHECK(window.song().findBlock(studio_blk.toStdString())->processors().size() == 2);
    CHECK(window.song().findBlock(rendered_id.toStdString())->notes().size() > 1);

    // Duplicate, rename, delete
    const QString dup_id = bs->duplicateSelectedBlock();
    CHECK(!dup_id.isEmpty() && dup_id != rendered_id);
    const QString renamed_id = dup_id + QStringLiteral("_REN");
    CHECK(bs->renameSelectedBlockProgrammatic(renamed_id));
    CHECK(window.song().findBlock(renamed_id.toStdString()) != nullptr);
    CHECK(bs->deleteSelectedBlockProgrammatic());
    CHECK(window.song().findBlock(renamed_id.toStdString()) == nullptr);

    // Clean up studio test blocks & verify Block Studio Piano Roll maximize + close/reopen
    bs->selectBlock(rendered_id);
    CHECK(bs->deleteSelectedBlockProgrammatic());
    bs->selectBlock(studio_blk);
    CHECK(bs->deleteSelectedBlockProgrammatic());
    {
        auto* bs_pr = bs->pianoRoll();
        CHECK(bs_pr != nullptr);
        bs_pr->setMaximized(true);
        CHECK(bs_pr->isMaximized());
        pumpEventsMs(20);
        bs_pr->setMaximized(false);
        CHECK(!bs_pr->isMaximized());
        pumpEventsMs(20);

        QWidget* bs_sub = bs->parentWidget();
        CHECK(bs_sub != nullptr);
        bs_sub->close();
        pumpEventsMs(20);
        CHECK(!bs_sub->isVisible());
        window.openBlockStudio(QStringLiteral("BS1"));
        pumpEventsMs(20);
        CHECK(bs_sub->isVisible() && bs->isVisible());
        CHECK(bs->selectedBlockId() == QStringLiteral("BS1"));

        // 8b. Verify Block Studio shares full Melody Piano Roll keyboard editing + Tab/Ctrl+Tab focus cycle
        using midiseq::gui::BlockStudioWidget;
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::PianoRoll);

        auto sendBsKey = [&](QWidget* target, int key, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            CHECK(target != nullptr);
            if (!target) return;
            QKeyEvent ev(QEvent::KeyPress, key, mods);
            QApplication::sendEvent(target, &ev);
        };

        // Verify bare Tab & Ctrl+Tab no longer cycle panes; Hold-Tab + Arrows / WASD navigates spatially
        QListWidget* bs_pool = bs->poolListWidget();
        QListWidget* bs_fx = bs->fxListWidget();
        CHECK(bs_pool != nullptr);
        CHECK(bs_fx != nullptr);
        CHECK(bs->eventList() != nullptr);
        auto sendBsRelease = [&](QWidget* target, int key = Qt::Key_Tab, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QKeyEvent ev(QEvent::KeyRelease, key, mods);
            QApplication::sendEvent(target, &ev);
        };
        bs->focusPane(BlockStudioWidget::FocusPane::PianoRoll);
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Tab);
        CHECK(window.isFocusSpotlightVisible());
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::PianoRoll);
        sendBsRelease(bs_pr->canvasWidget());
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::PianoRoll);

        // Ctrl+Tab toggles Blocks -> Tracks -> Blocks (preserving PianoRoll focus)
        CHECK(window.isBlocksWorkspaceActive());
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Tab, Qt::ControlModifier);
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(!window.isBlocksWorkspaceActive());
        sendBsKey(&window, Qt::Key_Tab, Qt::ControlModifier);
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(window.isBlocksWorkspaceActive());
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::PianoRoll);

        // Hold-Tab + WASD / Arrows across all 5 Block Studio panes
        auto bsTarget = [&]() -> QWidget* {
            if (auto* fw = QApplication::focusWidget()) return fw;
            return bs_pr->canvasWidget();
        };
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Tab);
        CHECK(window.isFocusSpotlightVisible());
        sendBsKey(bsTarget(), Qt::Key_S);
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::Tracker);
        sendBsKey(bsTarget(), Qt::Key_Down);
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::Events);
        sendBsKey(bsTarget(), Qt::Key_D);
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::FxRack);
        sendBsKey(bsTarget(), Qt::Key_A);
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::Events);
        sendBsKey(bsTarget(), Qt::Key_Left);
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::BlockPool);
        sendBsRelease(bsTarget());
        CHECK(!window.isFocusSpotlightVisible());
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::BlockPool);
        sendBsKey(bs_pool, Qt::Key_Return);
        CHECK(bs->currentFocusPane() == BlockStudioWidget::FocusPane::PianoRoll);

        // Full Melody-identical Piano Roll keyboard editing inside Block Studio
        const QString bs_kbd_id = bs->createNewBlockProgrammatic(QStringLiteral("BSK"));
        bs->selectBlock(bs_kbd_id);
        bs_pr->setSnapGridTicks(midiseq::kPPQ / 4);  // 240 ticks
        bs->focusPane(BlockStudioWidget::FocusPane::PianoRoll);
        pumpEventsMs(15);

        // Clear initial note, then verify top-row digit, Keypad 0/., Enter edit, +-, */, non-empty bar guard
        window.song().findBlock(bs_kbd_id.toStdString())->clearNotes();
        bs_pr->refreshFromBlock();
        bs_pr->setKeyboardCursor(0, 60);

        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Right);
        CHECK(bs_pr->cursorTick() == 240);
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_3, Qt::NoModifier);
        CHECK(!bs_pr->isNoteEditMode());
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->notes().size() == 1);
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->notes().front().duration_tick == 720);

        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Right);
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_0, Qt::KeypadModifier);  // NumLock ON Ins
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->notes().size() == 2);

        const midiseq::Tick pos_before = window.transportPositionTick();
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Period, Qt::KeypadModifier);  // NumLock ON Del
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->notes().size() == 1);
        CHECK(window.transportPositionTick() == pos_before);

        // Enter Note Edit Mode -> Ins/Del resize, +/- velocity, Enter commits single Undo
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Left);
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Return);
        CHECK(bs_pr->isNoteEditMode());
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Insert, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->notes().front().duration_tick == 960);
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Delete, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->notes().front().duration_tick == 720);
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Plus, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->notes().front().velocity == 108);
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Return);
        CHECK(!bs_pr->isNoteEditMode());

        // Keypad * extends 1 -> 2 bars; / blocked when bar 2 has note; succeeds after clearing bar 2
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Asterisk, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->length_ticks == 8 * midiseq::kPPQ);
        const uint64_t b2_id = bs_pr->addNoteProgrammatic(4 * midiseq::kPPQ, 240, 62, 100);
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Slash, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->length_ticks == 8 * midiseq::kPPQ);
        CHECK(bs_pr->deleteNoteProgrammatic(b2_id));
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Slash, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->length_ticks == 4 * midiseq::kPPQ);
        sendBsKey(bs_pr->canvasWidget(), Qt::Key_Slash, Qt::KeypadModifier);
        CHECK(window.song().findBlock(bs_kbd_id.toStdString())->length_ticks == 4 * midiseq::kPPQ);

        bs->deleteSelectedBlockProgrammatic();
    }

    // 8c. Block Studio ChordVariation Insert FX integration (add, editor dialog, bake, undo)
    {
        const QString cv_id = bs->createNewBlockProgrammatic(QStringLiteral("CVG"));
        bs->selectBlock(cv_id);
        auto* cv_blk = window.song().findBlock(cv_id.toStdString());
        CHECK(cv_blk != nullptr);
        if (cv_blk) {
            cv_blk->clearNotes();
            cv_blk->addNote(0, 960, 60, 90);
            cv_blk->addNote(0, 960, 64, 90);
            cv_blk->addNote(0, 960, 67, 90);
            cv_blk->addNote(0, 960, 71, 90);
            bs->refreshFromBlock(cv_id);
            CHECK(bs->addProcessorToSelected(QStringLiteral("ChordVariation")));
            CHECK(cv_blk->processors().size() == 1);
            bs->openProcessorEditor(0);
            pumpEventsMs(15);
            CHECK(bs->processorEditor() != nullptr && bs->processorEditor()->isVisible());
            CHECK(bs->fxListWidget()->count() == 1);
            CHECK(bs->fxListWidget()->item(0)->text().contains(QStringLiteral("ChordVariation")));
            CHECK(bs->fxListWidget()->item(0)->text().contains(QStringLiteral("Drop-2")));

            // Bake voiced chord & verify undo restores FX chain
            CHECK(bs->bakeSelectedInPlace());
            CHECK(cv_blk->processors().empty());
            CHECK(cv_blk->notes().size() == 4);
            window.undoStack()->undo();
            pumpEventsMs(10);
            CHECK(window.song().findBlock(cv_id.toStdString())->processors().size() == 1);
        }
        bs->deleteSelectedBlockProgrammatic();
    }

    // 8d. Block Studio ChordProgression -> ChordGenerator -> ChordVariation on empty Block (add, editor, bake, undo)
    {
        const QString cp_id = bs->createNewBlockProgrammatic(QStringLiteral("CPG"));
        bs->selectBlock(cp_id);
        auto* cp_blk = window.song().findBlock(cp_id.toStdString());
        CHECK(cp_blk != nullptr);
        if (cp_blk) {
            cp_blk->clearNotes();
            cp_blk->length_ticks = midiseq::kPPQ * 16;  // 4 bars
            bs->refreshFromBlock(cp_id);
            CHECK(bs->addProcessorToSelected(QStringLiteral("ChordProgression")));
            CHECK(bs->addProcessorToSelected(QStringLiteral("ChordGenerator")));
            CHECK(bs->addProcessorToSelected(QStringLiteral("ChordVariation")));
            CHECK(cp_blk->processors().size() == 3);
            bs->openProcessorEditor(0);
            pumpEventsMs(15);
            CHECK(bs->processorEditor() != nullptr && bs->processorEditor()->isVisible());
            CHECK(bs->fxListWidget()->count() == 3);
            CHECK(bs->fxListWidget()->item(0)->text().contains(QStringLiteral("ChordProgression")));

            CHECK(bs->bakeSelectedInPlace());
            CHECK(cp_blk->processors().empty());
            CHECK(cp_blk->notes().size() >= 12);  // 4 bars of voiced chords from empty source Block
            window.undoStack()->undo();
            pumpEventsMs(10);
            CHECK(window.song().findBlock(cp_id.toStdString())->processors().size() == 3);
        }
        bs->deleteSelectedBlockProgrammatic();
    }

    // 8e. Block Studio BasslineGenerator (Page 7) & RhythmComp (Page 8) add, editor, step edit, undo, bake
    {
        const QString bl_id = bs->createNewBlockProgrammatic(QStringLiteral("BLS"));
        bs->selectBlock(bl_id);
        auto* bl_blk = window.song().findBlock(bl_id.toStdString());
        CHECK(bl_blk != nullptr);
        if (bl_blk) {
            bl_blk->clearNotes();
            bl_blk->length_ticks = midiseq::kPPQ * 8;  // 2 bars
            bs->refreshFromBlock(bl_id);
            CHECK(bs->addProcessorToSelected(QStringLiteral("ChordProgression")));
            CHECK(bs->addProcessorToSelected(QStringLiteral("BasslineGenerator")));
            CHECK(bl_blk->processors().size() == 2);
            bs->openProcessorEditor(1);
            pumpEventsMs(15);
            CHECK(bs->processorEditor() != nullptr && bs->processorEditor()->isVisible());
            CHECK(bs->fxListWidget()->item(1)->text().contains(QStringLiteral("BasslineGenerator")));

            // Click first Bassline step mode button -> auto-switches to Custom in a single undo entry
            if (auto* dlg = bs->processorEditor()) {
                for (auto* btn : dlg->findChildren<QPushButton*>()) {
                    if (btn->toolTip().startsWith(QStringLiteral("Step 1 mode:"))) {
                        btn->click();
                        break;
                    }
                }
                pumpEventsMs(10);
                const auto* bp = dynamic_cast<const midiseq::BasslineProcessor*>(
                    window.song().findBlock(bl_id.toStdString())->processors().stage(1));
                CHECK(bp != nullptr && bp->params().source == midiseq::BassSource::Custom);
                window.undoStack()->undo();
                pumpEventsMs(10);
                const auto* bp_undo = dynamic_cast<const midiseq::BasslineProcessor*>(
                    window.song().findBlock(bl_id.toStdString())->processors().stage(1));
                CHECK(bp_undo != nullptr && bp_undo->params().source == midiseq::BassSource::Preset);
            }

            CHECK(bs->bakeSelectedInPlace());
            CHECK(bl_blk->processors().empty());
            CHECK(!bl_blk->notes().empty());
        }
        bs->deleteSelectedBlockProgrammatic();

        const QString rc_id = bs->createNewBlockProgrammatic(QStringLiteral("RCP"));
        bs->selectBlock(rc_id);
        auto* rc_blk = window.song().findBlock(rc_id.toStdString());
        CHECK(rc_blk != nullptr);
        if (rc_blk) {
            rc_blk->clearNotes();
            rc_blk->length_ticks = midiseq::kPPQ * 8;
            bs->refreshFromBlock(rc_id);
            CHECK(bs->addProcessorToSelected(QStringLiteral("ChordProgression")));
            CHECK(bs->addProcessorToSelected(QStringLiteral("ChordGenerator")));
            CHECK(bs->addProcessorToSelected(QStringLiteral("RhythmComp")));
            CHECK(rc_blk->processors().size() == 3);
            bs->openProcessorEditor(2);
            pumpEventsMs(15);
            CHECK(bs->processorEditor() != nullptr && bs->processorEditor()->isVisible());
            CHECK(bs->fxListWidget()->item(2)->text().contains(QStringLiteral("RhythmComp")));

            if (auto* dlg = bs->processorEditor()) {
                for (auto* btn : dlg->findChildren<QPushButton*>()) {
                    if (btn->toolTip().startsWith(QStringLiteral("Step 1:"))) {
                        btn->click();
                        break;
                    }
                }
                pumpEventsMs(10);
                const auto* rc = dynamic_cast<const midiseq::RhythmCompProcessor*>(
                    window.song().findBlock(rc_id.toStdString())->processors().stage(2));
                CHECK(rc != nullptr && rc->params().source == midiseq::RhythmSource::Custom);
                window.undoStack()->undo();
                pumpEventsMs(10);
                const auto* rc_undo = dynamic_cast<const midiseq::RhythmCompProcessor*>(
                    window.song().findBlock(rc_id.toStdString())->processors().stage(2));
                CHECK(rc_undo != nullptr && rc_undo->params().source == midiseq::RhythmSource::Preset);
            }

            CHECK(bs->bakeSelectedInPlace());
            CHECK(rc_blk->processors().empty());
            CHECK(rc_blk->notes().size() >= 8);
        }
        bs->deleteSelectedBlockProgrammatic();
    }

    // 8f. Block Studio GrooveHumanizer (Page 9) quick preset, undo, bake
    {
        const QString gh_id = bs->createNewBlockProgrammatic(QStringLiteral("GRV"));
        bs->selectBlock(gh_id);
        auto* gh_blk = window.song().findBlock(gh_id.toStdString());
        CHECK(gh_blk != nullptr);
        if (gh_blk) {
            gh_blk->clearNotes();
            gh_blk->addNote(0, 200, 60, 100, 0, 0);
            gh_blk->addNote(240, 200, 64, 100, 0, 0);
            gh_blk->length_ticks = midiseq::kPPQ * 4;
            bs->refreshFromBlock(gh_id);
            CHECK(bs->addProcessorToSelected(QStringLiteral("GrooveHumanizer")));
            bs->openProcessorEditor(0);
            pumpEventsMs(15);
            CHECK(bs->processorEditor() != nullptr && bs->processorEditor()->isVisible());
            CHECK(bs->fxListWidget()->item(0)->text().contains(QStringLiteral("GrooveHumanizer")));

            if (auto* dlg = bs->processorEditor()) {
                for (auto* btn : dlg->findChildren<QPushButton*>()) {
                    if (btn->text() == QStringLiteral("Funk Pocket")) {
                        btn->click();
                        break;
                    }
                }
                pumpEventsMs(10);
                const auto* gh = dynamic_cast<const midiseq::GrooveHumanizerProcessor*>(
                    window.song().findBlock(gh_id.toStdString())->processors().stage(0));
                CHECK(gh != nullptr && gh->params().pocket_ticks == 8 && gh->params().swing_pct == 58);
                window.undoStack()->undo();
                pumpEventsMs(10);
                const auto* gh_undo = dynamic_cast<const midiseq::GrooveHumanizerProcessor*>(
                    window.song().findBlock(gh_id.toStdString())->processors().stage(0));
                CHECK(gh_undo != nullptr && gh_undo->params().pocket_ticks == 0);
                // Re-apply Funk Pocket and bake
                window.undoStack()->redo();
                pumpEventsMs(10);
            }

            CHECK(bs->bakeSelectedInPlace());
            CHECK(gh_blk->processors().empty());
            CHECK(gh_blk->notes().size() == 2);
            CHECK(gh_blk->notes()[0].start_tick >= 8);
            CHECK(gh_blk->notes()[1].start_tick > 248);
        }
        bs->deleteSelectedBlockProgrammatic();
    }

    // 8g. Block Studio MidiModulator (Page 10) & MidiNoteEcho (Page 11) quick presets, undo, bake
    {
        const QString mm_id = bs->createNewBlockProgrammatic(QStringLiteral("MOD"));
        bs->selectBlock(mm_id);
        auto* mm_blk = window.song().findBlock(mm_id.toStdString());
        CHECK(mm_blk != nullptr);
        if (mm_blk) {
            mm_blk->clearNotes();
            mm_blk->length_ticks = midiseq::kPPQ * 4;
            bs->refreshFromBlock(mm_id);
            CHECK(bs->addProcessorToSelected(QStringLiteral("MidiModulator")));
            bs->openProcessorEditor(0);
            pumpEventsMs(15);
            CHECK(bs->processorEditor() != nullptr && bs->processorEditor()->isVisible());
            CHECK(bs->fxListWidget()->item(0)->text().contains(QStringLiteral("MidiModulator")));

            if (auto* dlg = bs->processorEditor()) {
                for (auto* btn : dlg->findChildren<QPushButton*>()) {
                    if (btn->text() == QStringLiteral("EDM Sidechain")) {
                        btn->click();
                        break;
                    }
                }
                pumpEventsMs(10);
                const auto* mm = dynamic_cast<const midiseq::MidiModulatorProcessor*>(
                    window.song().findBlock(mm_id.toStdString())->processors().stage(0));
                CHECK(mm != nullptr && mm->params().cc_number == 11 &&
                      mm->params().waveform == midiseq::ModWaveform::SidechainPump);
                window.undoStack()->undo();
                pumpEventsMs(10);
                const auto* mm_undo = dynamic_cast<const midiseq::MidiModulatorProcessor*>(
                    window.song().findBlock(mm_id.toStdString())->processors().stage(0));
                CHECK(mm_undo != nullptr && mm_undo->params().cc_number == 74);
                window.undoStack()->redo();
                pumpEventsMs(10);
            }

            CHECK(bs->bakeSelectedInPlace());
            CHECK(mm_blk->processors().empty());
            CHECK(mm_blk->hasCC(11));
        }
        bs->deleteSelectedBlockProgrammatic();

        const QString me_id = bs->createNewBlockProgrammatic(QStringLiteral("ECH"));
        bs->selectBlock(me_id);
        auto* me_blk = window.song().findBlock(me_id.toStdString());
        CHECK(me_blk != nullptr);
        if (me_blk) {
            me_blk->clearNotes();
            me_blk->addNote(0, 200, 60, 100, 0, 0);
            me_blk->length_ticks = midiseq::kPPQ * 4;
            bs->refreshFromBlock(me_id);
            CHECK(bs->addProcessorToSelected(QStringLiteral("MidiNoteEcho")));
            bs->openProcessorEditor(0);
            pumpEventsMs(15);
            CHECK(bs->processorEditor() != nullptr && bs->processorEditor()->isVisible());
            CHECK(bs->fxListWidget()->item(0)->text().contains(QStringLiteral("MidiNoteEcho")));

            if (auto* dlg = bs->processorEditor()) {
                for (auto* btn : dlg->findChildren<QPushButton*>()) {
                    if (btn->text() == QStringLiteral("Shimmer +Oct")) {
                        btn->click();
                        break;
                    }
                }
                pumpEventsMs(10);
                const auto* me = dynamic_cast<const midiseq::MidiNoteEchoProcessor*>(
                    window.song().findBlock(me_id.toStdString())->processors().stage(0));
                CHECK(me != nullptr && me->params().pitch_step == 12);
            }

            CHECK(bs->bakeSelectedInPlace());
            CHECK(me_blk->processors().empty());
            CHECK(me_blk->notes().size() == 4);
            CHECK(me_blk->notes()[1].pitch == 72);
        }
        bs->deleteSelectedBlockProgrammatic();
    }

    // 8h. Block Studio MIDI Insert FX Rack font zoom (A-/A+, Ctrl+=/Ctrl+-/Ctrl+0, Ctrl+Wheel, INI, Settings sync)
    {
        const int orig_fx_px = bs->fxFontSizePx();
        bs->resetFxFontSize(false);
        CHECK(bs->fxFontSizePx() == midiseq::gui::BlockStudioWidget::kDefaultFxFontPx);

        if (auto* dlg = bs->processorEditor()) {
            dlg->hide();
        }
        window.activateWindow();
        bs->focusPane(midiseq::gui::BlockStudioWidget::FocusPane::FxRack);
        bs->fxListWidget()->setFocus(Qt::OtherFocusReason);
        pumpEventsMs(15);
        CHECK(window.handleContextualZoom(+1, false));
        CHECK(bs->fxFontSizePx() == 12);
        CHECK(window.handleContextualZoom(+1, false));
        CHECK(bs->fxFontSizePx() == 13);
        CHECK(window.handleContextualZoom(-1, false));
        CHECK(bs->fxFontSizePx() == 12);
        CHECK(window.handleContextualZoom(0, false));
        CHECK(bs->fxFontSizePx() == 11);

        // Ctrl+Wheel up/down on fx_list_ viewport
        {
            QWheelEvent wu(QPointF(10, 10), QPointF(10, 10), QPoint(), QPoint(0, 120),
                           Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(bs->fxListWidget()->viewport(), &wu);
            CHECK(bs->fxFontSizePx() == 12);
            QWheelEvent wd(QPointF(10, 10), QPointF(10, 10), QPoint(), QPoint(0, -120),
                           Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(bs->fxListWidget()->viewport(), &wd);
            CHECK(bs->fxFontSizePx() == 11);
        }

        // QSettings round-trip
        {
            QTemporaryDir td;
            QSettings s(td.filePath(QStringLiteral("fx_font.ini")), QSettings::IniFormat);
            bs->setFxFontSizePx(16, false);
            bs->saveFxFontSize(s);
            bs->resetFxFontSize(false);
            CHECK(bs->fxFontSizePx() == 11);
            bs->loadFxFontSize(s);
            CHECK(bs->fxFontSizePx() == 16);
        }

        // SettingsWidget spinbox sync
        if (auto* sw = window.settingsWidget()) {
            sw->syncFromWidgets();
            CHECK(sw->fxRackFontSpin() != nullptr);
            CHECK(sw->fxRackFontSpin()->value() == 16);
            sw->fxRackFontSpin()->setValue(14);
            CHECK(bs->fxFontSizePx() == 14);
        }

        bs->setFxFontSizePx(orig_fx_px, false);
    }

    // 8i. Extensible FX Chain Presets (.mfx.json): Settings sync, starters, Replace/Append Undo, Save/Reload
    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        const bool had_orig_dir = settings.contains(QStringLiteral("paths/fx_preset_dir"));
        const QString orig_dir_val = settings.value(QStringLiteral("paths/fx_preset_dir")).toString();

        QTemporaryDir preset_tmp;
        CHECK(preset_tmp.isValid());
        const QString tmp_dir = preset_tmp.path();
        midiseq::gui::BlockStudioWidget::setFxPresetDirectory(tmp_dir, true);
        CHECK(midiseq::gui::BlockStudioWidget::fxPresetDirectory() == tmp_dir);

        if (auto* sw = window.settingsWidget()) {
            sw->syncFromWidgets();
            CHECK(sw->fxPresetDirEdit() != nullptr);
            CHECK(sw->fxPresetDirEdit()->text() == tmp_dir);
        }

        // Install 12 starter presets once -> returns 12; second call -> returns 0 (no overwrite)
        CHECK(bs->installStarterFxPresets() == 12);
        CHECK(bs->installStarterFxPresets() == 0);

        // Verify Presets menu populates from folder
        CHECK(bs->fxPresetsButton() != nullptr);
        CHECK(bs->fxPresetsButton()->menu() != nullptr);
        QMetaObject::invokeMethod(bs->fxPresetsButton()->menu(), "aboutToShow");
        pumpEventsMs(5);
        CHECK(!bs->fxPresetsButton()->menu()->actions().isEmpty());

        const QString p_jazz = QDir(tmp_dir).filePath(QStringLiteral("Jazz/Jazz_Rootless_Comp.mfx.json"));
        const QString p_echo = QDir(tmp_dir).filePath(QStringLiteral("Electronica/Electronica_Acid_303_Echo.mfx.json"));
        CHECK(QFileInfo::exists(p_jazz));
        CHECK(QFileInfo::exists(p_echo));

        // Create clean target block
        const QString bid_a = bs->createNewBlockProgrammatic(QStringLiteral("PSTA"));
        bs->selectBlock(bid_a);
        CHECK(bs->addProcessorToSelected(QStringLiteral("ScaleQuantizer")));
        CHECK(window.song().findBlock(bid_a.toStdString())->processors().size() == 1);

        // Replace preset (single Undo entry)
        QStringList skipped;
        CHECK(bs->loadFxPresetFromFile(p_jazz, false, &skipped));
        CHECK(skipped.isEmpty());
        const size_t jazz_fx_count = window.song().findBlock(bid_a.toStdString())->processors().size();
        CHECK(jazz_fx_count >= 2);

        window.undoStack()->undo();
        pumpEventsMs(5);
        CHECK(window.song().findBlock(bid_a.toStdString())->processors().size() == 1);
        window.undoStack()->redo();
        pumpEventsMs(5);
        CHECK(window.song().findBlock(bid_a.toStdString())->processors().size() == jazz_fx_count);

        // Append preset (single Undo entry)
        CHECK(bs->loadFxPresetFromFile(p_echo, true, &skipped));
        CHECK(skipped.isEmpty());
        const size_t combined_count = window.song().findBlock(bid_a.toStdString())->processors().size();
        CHECK(combined_count > jazz_fx_count);

        window.undoStack()->undo();
        pumpEventsMs(5);
        CHECK(window.song().findBlock(bid_a.toStdString())->processors().size() == jazz_fx_count);

        // Save current FX chain to custom file & reload into another block
        const QString saved_path = QDir(tmp_dir).filePath(QStringLiteral("User/Custom_Chain.mfx.json"));
        CHECK(bs->saveFxPresetToFile(saved_path,
                                     QStringLiteral("Custom Chain"),
                                     QStringLiteral("User"),
                                     QStringLiteral("Saved in GUI test"),
                                     QStringList{QStringLiteral("test"), QStringLiteral("jazz")}));
        CHECK(QFileInfo::exists(saved_path));

        const QString bid_b = bs->createNewBlockProgrammatic(QStringLiteral("PSTB"));
        bs->selectBlock(bid_b);
        CHECK(window.song().findBlock(bid_b.toStdString())->processors().empty());
        CHECK(bs->loadFxPresetFromFile(saved_path, false, &skipped));
        CHECK(skipped.isEmpty());
        CHECK(window.song().findBlock(bid_b.toStdString())->processors().size() == jazz_fx_count);

        bs->selectBlock(bid_b);
        bs->deleteSelectedBlockProgrammatic();
        bs->selectBlock(bid_a);
        bs->deleteSelectedBlockProgrammatic();

        // Restore original FX preset dir setting
        if (had_orig_dir) {
            midiseq::gui::BlockStudioWidget::setFxPresetDirectory(orig_dir_val, true);
        } else {
            midiseq::gui::BlockStudioWidget::setFxPresetDirectory(QString(), true);
        }
        if (auto* sw = window.settingsWidget()) {
            sw->syncFromWidgets();
        }
    }

    // 8j. Audition Ch (default 16) + GM Program Change dropdown + Description/Tags + synced Tag filtering
    {
        auto* tl = window.trackTimeline();
        CHECK(tl != nullptr);

        // Create two blocks via Block Studio (default channel must be Ch 16 -> 0-based 15)
        const QString bid_j = bs->createNewBlockProgrammatic(QStringLiteral("JZZ"));
        bs->selectBlock(bid_j);
        auto* blk_j = window.song().findBlock(bid_j.toStdString());
        CHECK(blk_j != nullptr);
        CHECK(blk_j->default_channel == 15);
        CHECK(bs->channelSpin() != nullptr && bs->channelSpin()->value() == 16);

        // GM Program Change dropdown has "GM: --" + 128 GM1 patches (0..127)
        CHECK(bs->gmProgramCombo() != nullptr && bs->gmProgramCombo()->count() == 129);
        int pc_ch = -1;
        int pc_prog = -1;
        auto pc_conn = QObject::connect(
            bs, &midiseq::gui::BlockStudioWidget::programChangeRequested,
            [&](uint8_t ch, uint8_t prog) {
                pc_ch = ch;
                pc_prog = prog;
            });
        CHECK(bs->sendAuditionProgramChange(33));
        CHECK(pc_ch == 15 && pc_prog == 33);
        CHECK(bs->gmProgramCombo()->currentData().toInt() == 33);
        QObject::disconnect(pc_conn);

        // Edit tags (with duplicate & # prefix) and description -> single Undo/Redo entry
        CHECK(bs->tagsEdit() != nullptr && bs->descriptionEdit() != nullptr);
        bs->tagsEdit()->setText(QStringLiteral("#jazz, comp, Rhodes, JAZZ"));
        bs->descriptionEdit()->setText(QStringLiteral("ii-V-I rootless voicing"));
        QMetaObject::invokeMethod(bs->tagsEdit(), "editingFinished");
        pumpEventsMs(5);
        blk_j = window.song().findBlock(bid_j.toStdString());
        CHECK(blk_j->tags.size() == 3);
        CHECK(blk_j->description == "ii-V-I rootless voicing");
        CHECK(bs->tagsEdit()->text() == QStringLiteral("jazz, comp, Rhodes"));

        window.undoStack()->undo();
        pumpEventsMs(5);
        CHECK(window.song().findBlock(bid_j.toStdString())->tags.empty());
        window.undoStack()->redo();
        pumpEventsMs(5);
        CHECK(window.song().findBlock(bid_j.toStdString())->tags.size() == 3);

        // Second block with different tag
        const QString bid_f = bs->createNewBlockProgrammatic(QStringLiteral("FNK"));
        bs->selectBlock(bid_f);
        bs->tagsEdit()->setText(QStringLiteral("funk, bass"));
        bs->descriptionEdit()->setText(QStringLiteral("slap pocket groove"));
        QMetaObject::invokeMethod(bs->tagsEdit(), "editingFinished");
        pumpEventsMs(5);

        // Refresh Clip Library & verify dynamic Tag dropdown populated on both sides
        tl->refreshAll();
        CHECK(bs->poolTagFilterCombo() != nullptr);
        CHECK(tl->drawerTagFilterCombo() != nullptr);
        CHECK(bs->poolTagFilterCombo()->findData(QStringLiteral("jazz")) >= 0);
        CHECK(tl->drawerTagFilterCombo()->findData(QStringLiteral("funk")) >= 0);

        // Block Pool #tag + AND description search
        bs->poolSearchEdit()->setText(QStringLiteral("#jazz rootless"));
        pumpEventsMs(5);
        CHECK(bs->poolListWidget()->count() == 1);
        CHECK(bs->poolListWidget()->item(0)->data(Qt::UserRole).toString() == bid_j);
        bs->poolSearchEdit()->setText(QStringLiteral("#funk nonexist"));
        pumpEventsMs(5);
        CHECK(bs->poolListWidget()->count() == 0);
        bs->poolSearchEdit()->clear();
        bs->poolTagFilterCombo()->setCurrentIndex(
            bs->poolTagFilterCombo()->findData(QStringLiteral("funk")));
        pumpEventsMs(5);
        CHECK(bs->poolListWidget()->count() == 1);
        CHECK(bs->poolListWidget()->item(0)->data(Qt::UserRole).toString() == bid_f);
        bs->poolTagFilterCombo()->setCurrentIndex(0);

        // Clip Library synced #tag + Tag dropdown filtering
        tl->drawerSearchEdit()->setText(QStringLiteral("#jazz rootless"));
        pumpEventsMs(5);
        CHECK(tl->drawerListWidget()->count() == 1);
        CHECK(tl->drawerListWidget()->item(0)->data(Qt::UserRole).toString() == bid_j);
        tl->drawerSearchEdit()->clear();
        tl->drawerTagFilterCombo()->setCurrentIndex(
            tl->drawerTagFilterCombo()->findData(QStringLiteral("funk")));
        pumpEventsMs(5);
        CHECK(tl->drawerListWidget()->count() == 1);
        CHECK(tl->drawerListWidget()->item(0)->data(Qt::UserRole).toString() == bid_f);
        tl->drawerTagFilterCombo()->setCurrentIndex(0);

        // Clean up test blocks
        bs->selectBlock(bid_f);
        bs->deleteSelectedBlockProgrammatic();
        bs->selectBlock(bid_j);
        bs->deleteSelectedBlockProgrammatic();
        tl->refreshAll();
    }

    // 8k. Block Studio splitter resizability + Auto-pause on tab switch + Blocks Transport & Loop (l)
    {
        window.resize(1280, 720);
        window.openBlockStudio(QString());
        pumpEventsMs(30);

        CHECK(bs->minimumSizeHint().width() <= 900);
        auto* sp = bs->splitter();
        CHECK(sp != nullptr);
        if (sp) {
            sp->setSizes({210, 620, 360});
            pumpEventsMs(20);
            const auto sz = sp->sizes();
            CHECK(sz.size() == 3);
            if (sz.size() == 3) {
                CHECK(sz[2] >= 320);
            }
            // Also verify right pane stays >= 220px
            sp->setSizes({210, 780, 260});
            pumpEventsMs(20);
            CHECK(sp->sizes()[2] >= 220);
        }

        // Start playback in Tracks -> switch to Blocks -> must auto-pause
        window.openTrackTimeline();
        pumpEventsMs(20);
        window.togglePlayPause();
        pumpEventsMs(40);
        CHECK(window.engine().isPlaying());
        window.openBlockStudio(QString());
        pumpEventsMs(40);
        CHECK(!window.engine().isPlaying());

        // In Blocks: Space (togglePlayPause) plays the selected Block & Loop (l) toggles cleanly
        CHECK(bs->loopCheckBox() != nullptr);
        CHECK(bs->isAuditionLoopEnabled());
        const QString pbid = bs->createNewBlockProgrammatic(QStringLiteral("BPL"));
        bs->selectBlock(pbid);
        auto* pblk = window.song().findBlock(pbid.toStdString());
        if (pblk) {
            pblk->length_ticks = 4 * 4 * midiseq::kPPQ;
        }
        bs->refreshFromBlock(pbid);
        pumpEventsMs(15);

        window.togglePlayPause();
        pumpEventsMs(40);
        CHECK(window.engine().isPlaying());
        CHECK(bs->isAuditionActive());

        // Transport forward / backward / rewind while active in Blocks
        window.stepForward();
        window.stepBackward();
        window.rewindToStart();
        pumpEventsMs(15);

        // Toggle Loop (l) via key event on Blocks canvas
        QWidget* target = bs->activeFocusTargetWidget() ? bs->activeFocusTargetWidget() : bs;
        if (bs->pianoRoll() && bs->pianoRoll()->canvasWidget()) {
            bs->focusPane(midiseq::gui::BlockStudioWidget::FocusPane::PianoRoll);
            target = bs->pianoRoll()->canvasWidget();
        }
        QKeyEvent l_ov(QEvent::ShortcutOverride, Qt::Key_L, Qt::NoModifier);
        QApplication::sendEvent(target, &l_ov);
        QKeyEvent l_ev(QEvent::KeyPress, Qt::Key_L, Qt::NoModifier);
        QApplication::sendEvent(target, &l_ev);
        pumpEventsMs(15);
        CHECK(!bs->isAuditionLoopEnabled());

        QKeyEvent l_ov2(QEvent::ShortcutOverride, Qt::Key_L, Qt::NoModifier);
        QApplication::sendEvent(target, &l_ov2);
        QKeyEvent l_ev2(QEvent::KeyPress, Qt::Key_L, Qt::NoModifier);
        QApplication::sendEvent(target, &l_ev2);
        pumpEventsMs(15);
        CHECK(bs->isAuditionLoopEnabled());

        // Switching back to Tracks auto-pauses Block playback
        window.openTrackTimeline();
        pumpEventsMs(40);
        CHECK(!window.engine().isPlaying());
        CHECK(!bs->isAuditionActive());

        bs->selectBlock(pbid);
        bs->deleteSelectedBlockProgrammatic();
        window.trackTimeline()->refreshAll();
    }

    // 8l. Settings: Piano Roll remember last edited / Ctrl+C-captured note length
    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        const bool had_orig_key = settings.contains(QStringLiteral("ui/piano_roll_remember_note_length"));
        const bool orig_ini_val = settings.value(QStringLiteral("ui/piano_roll_remember_note_length"), true).toBool();
        const bool orig_mem_opt = midiseq::gui::PianoRollWidget::rememberLastNoteLength();
        const midiseq::Tick orig_mem_dur = midiseq::gui::PianoRollWidget::rememberedNoteDurationTicks();

        midiseq::gui::PianoRollWidget::setRememberLastNoteLength(true, false);
        midiseq::gui::PianoRollWidget::resetRememberedNoteDuration();

        auto* sw = window.settingsWidget();
        CHECK(sw != nullptr && sw->pianoRollRememberLengthCheck() != nullptr);
        if (sw && sw->pianoRollRememberLengthCheck()) {
            sw->syncFromWidgets();
            CHECK(sw->pianoRollRememberLengthCheck()->isChecked());
        }

        window.openBlockStudio(QString());
        const QString mbid = bs->createNewBlockProgrammatic(QStringLiteral("RLEN"));
        bs->selectBlock(mbid);
        auto* mblk = window.song().findBlock(mbid.toStdString());
        CHECK(mblk != nullptr);
        if (mblk) {
            mblk->clearNotes();
            mblk->length_ticks = 4 * 4 * midiseq::kPPQ;
            bs->refreshFromBlock(mbid);
        }
        auto* pr = bs->pianoRoll();
        CHECK(pr != nullptr);
        if (pr) {
            pr->setSnapGridTicks(midiseq::kPPQ / 4);  // 240 ticks
            const uint64_t n1 = pr->addNoteProgrammatic(0, 720, 60, 100);
            const uint64_t n2 = pr->addNoteProgrammatic(960, 480, 64, 100);
            CHECK(pr->resizeNoteProgrammatic(n2, 1440));
            CHECK(midiseq::gui::PianoRollWidget::rememberedNoteDurationTicks() == 1440);

            auto clickEmptyCell = [pr](midiseq::Tick tick, int pitch) {
                QWidget* canvas = pr->canvasWidget();
                const double ppt = pr->pixelsPerTick();
                const QPointF pos(60.0 + static_cast<double>(tick) * ppt + 2.0,
                                  24.0 + static_cast<double>(127 - pitch) * 14.0 + 7.0);
                QMouseEvent mp(QEvent::MouseButtonPress, pos, pos,
                               Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent mr(QEvent::MouseButtonRelease, pos, pos,
                               Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(canvas, &mp);
                QApplication::sendEvent(canvas, &mr);
            };

            // 1. Mouse draw reuses last resized duration (1440 ticks)
            clickEmptyCell(midiseq::kPPQ * 4, 67);
            mblk = window.song().findBlock(mbid.toStdString());
            CHECK(mblk != nullptr && mblk->notes().size() == 3);
            if (mblk && mblk->notes().size() == 3) {
                CHECK(mblk->notes()[2].duration_tick == 1440);
            }

            // 2. Select n1 (720 ticks) via cursor and press Ctrl+C -> captures 720
            pr->setKeyboardCursor(0, 60);
            CHECK(n1 != 0);
            CHECK(pr->handleKeyInput(Qt::Key_C, Qt::ControlModifier));
            CHECK(midiseq::gui::PianoRollWidget::rememberedNoteDurationTicks() == 720);

            // 3. Mouse draw reuses Ctrl+C captured duration (720 ticks)
            clickEmptyCell(midiseq::kPPQ * 6, 72);
            mblk = window.song().findBlock(mbid.toStdString());
            CHECK(mblk != nullptr && mblk->notes().size() == 4);
            if (mblk && mblk->notes().size() == 4) {
                CHECK(mblk->notes()[3].duration_tick == 720);
            }

            // 4. Disable option in Settings -> mouse draw reverts to Snap (240 ticks)
            if (sw && sw->pianoRollRememberLengthCheck()) {
                sw->pianoRollRememberLengthCheck()->setChecked(false);
                CHECK(!midiseq::gui::PianoRollWidget::rememberLastNoteLength());
            } else {
                midiseq::gui::PianoRollWidget::setRememberLastNoteLength(false, false);
            }
            clickEmptyCell(midiseq::kPPQ * 8, 74);
            mblk = window.song().findBlock(mbid.toStdString());
            CHECK(mblk != nullptr && mblk->notes().size() == 5);
            if (mblk && mblk->notes().size() == 5) {
                CHECK(mblk->notes()[4].duration_tick == midiseq::kPPQ / 4);
            }
        }

        bs->selectBlock(mbid);
        bs->deleteSelectedBlockProgrammatic();
        window.openTrackTimeline();
        window.trackTimeline()->refreshAll();

        // Restore original option & remembered duration without polluting user config
        midiseq::gui::PianoRollWidget::setRememberLastNoteLength(orig_mem_opt, false);
        midiseq::gui::PianoRollWidget::setRememberedNoteDurationTicks(orig_mem_dur);
        if (had_orig_key) {
            settings.setValue(QStringLiteral("ui/piano_roll_remember_note_length"), orig_ini_val);
        } else {
            settings.remove(QStringLiteral("ui/piano_roll_remember_note_length"));
        }
        if (sw) {
            sw->syncFromWidgets();
        }
    }

    // 8m. FX Help System (Scheme A1, all 11 FX) + Ins remembered length + 2-digit length entry (1..99 + Enter)
    {
        window.openBlockStudio(QString());
        const QString hbid = bs->createNewBlockProgrammatic(QStringLiteral("HLP"));
        bs->selectBlock(hbid);
        auto* hblk = window.song().findBlock(hbid.toStdString());
        CHECK(hblk != nullptr);
        if (hblk) {
            hblk->clearNotes();
            hblk->length_ticks = 8 * 4 * midiseq::kPPQ;  // 8 bars so 16-step notes fit comfortably
            bs->refreshFromBlock(hbid);
        }

        // Verify all 11 FX processors have rich help docs & auto-sync on slot switch
        const QStringList all_fx = {
            QStringLiteral("ScaleQuantizer"),
            QStringLiteral("ChordGenerator"),
            QStringLiteral("Arpeggiator"),
            QStringLiteral("ChordVariation"),
            QStringLiteral("ChordProgression"),
            QStringLiteral("DrumPattern"),
            QStringLiteral("BasslineGenerator"),
            QStringLiteral("RhythmComp"),
            QStringLiteral("GrooveHumanizer"),
            QStringLiteral("MidiModulator"),
            QStringLiteral("MidiNoteEcho"),
        };
        for (const QString& fx : all_fx) {
            CHECK(bs->addProcessorToSelected(fx));
        }
        auto* dlg = bs->processorEditor();
        CHECK(dlg != nullptr && dlg->helpButton() != nullptr);
        if (dlg && dlg->helpButton()) {
            bs->openProcessorEditor(0);
            pumpEventsMs(10);
            dlg->helpButton()->click();
            pumpEventsMs(10);
            CHECK(dlg->helpDialog() != nullptr && dlg->helpDialog()->isVisible());
            for (int i = 0; i < all_fx.size(); ++i) {
                bs->openProcessorEditor(static_cast<size_t>(i));
                pumpEventsMs(5);
                CHECK(dlg->helpBrowser() != nullptr);
                const QString txt = dlg->helpBrowser()->toPlainText();
                CHECK(txt.size() > 150);
                CHECK(dlg->helpDialog()->windowTitle().contains(QStringLiteral("FX Guide")));
            }
            dlg->hide();
            pumpEventsMs(10);
            CHECK(!dlg->helpDialog()->isVisible());

            // F1 opens help dialog while editor is shown
            bs->openProcessorEditor(0);
            pumpEventsMs(10);
            QKeyEvent f1_ev(QEvent::KeyPress, Qt::Key_F1, Qt::NoModifier);
            QApplication::sendEvent(dlg, &f1_ev);
            pumpEventsMs(10);
            CHECK(dlg->helpDialog()->isVisible());

            // Settings FX Help Font spinbox live-updates help window HTML font size & persists cleanly
            QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                               QStringLiteral("midiseq"), QStringLiteral("midiseq"));
            const bool had_orig_help_px = settings.contains(QStringLiteral("ui/fx_help_font_px"));
            const int orig_help_ini = settings.value(QStringLiteral("ui/fx_help_font_px"),
                                                     midiseq::gui::ProcessorEditorDialog::kDefaultHelpFontPx).toInt();
            const int orig_help_px = midiseq::gui::ProcessorEditorDialog::helpFontSizePx();
            if (auto* sw = window.settingsWidget()) {
                sw->syncFromWidgets();
                CHECK(sw->fxHelpFontSpin() != nullptr);
                if (sw->fxHelpFontSpin()) {
                    CHECK(sw->fxHelpFontSpin()->value() == orig_help_px);
                    sw->fxHelpFontSpin()->setValue(19);
                    pumpEventsMs(10);
                    CHECK(midiseq::gui::ProcessorEditorDialog::helpFontSizePx() == 19);
                    CHECK(dlg->helpBrowser()->toHtml().contains(QStringLiteral("19px")));
                }
            }
            midiseq::gui::ProcessorEditorDialog::setHelpFontSizePx(orig_help_px, false);
            if (had_orig_help_px) {
                settings.setValue(QStringLiteral("ui/fx_help_font_px"), orig_help_ini);
            } else {
                settings.remove(QStringLiteral("ui/fx_help_font_px"));
            }
            if (auto* sw = window.settingsWidget()) {
                sw->syncFromWidgets();
            }

            dlg->hide();
            pumpEventsMs(10);
        }

        // Ins remembered length + 2-digit duration entry (keyboard Enter & mouse-click selection)
        const bool orig_mem_opt = midiseq::gui::PianoRollWidget::rememberLastNoteLength();
        const midiseq::Tick orig_mem_dur = midiseq::gui::PianoRollWidget::rememberedNoteDurationTicks();
        midiseq::gui::PianoRollWidget::setRememberLastNoteLength(true, false);
        midiseq::gui::PianoRollWidget::resetRememberedNoteDuration();

        auto* pr = bs->pianoRoll();
        CHECK(pr != nullptr);
        if (pr) {
            pr->setSnapGridTicks(midiseq::kPPQ / 4);  // 240 ticks
            const uint64_t seed_id = pr->addNoteProgrammatic(0, 720, 60, 100);
            pr->setKeyboardCursor(0, 60);
            CHECK(seed_id != 0);
            CHECK(pr->handleKeyInput(Qt::Key_C, Qt::ControlModifier));
            CHECK(midiseq::gui::PianoRollWidget::rememberedNoteDurationTicks() == 720);

            // Ins inserts remembered 720 ticks when enabled
            pr->setKeyboardCursor(960, 62);
            CHECK(pr->handleKeyInput(Qt::Key_Insert, Qt::NoModifier));
            CHECK(window.song().findBlock(hbid.toStdString())->notes().back().duration_tick == 720);

            // Keyboard Enter-selected note: type 1, 6, Backspace, 2, Enter => 12 * 240 = 2880 ticks
            const int undo_before_edit = window.undoStack()->count();
            CHECK(pr->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
            CHECK(pr->isNoteEditMode());
            CHECK(pr->handleKeyInput(Qt::Key_1, Qt::NoModifier));
            CHECK(pr->handleKeyInput(Qt::Key_6, Qt::NoModifier));
            CHECK(pr->lengthInputBuffer() == QStringLiteral("16"));
            CHECK(pr->handleKeyInput(Qt::Key_Backspace, Qt::NoModifier));
            CHECK(pr->lengthInputBuffer() == QStringLiteral("1"));
            CHECK(pr->handleKeyInput(Qt::Key_2, Qt::NoModifier));
            CHECK(pr->lengthInputBuffer() == QStringLiteral("12"));
            CHECK(pr->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
            CHECK(pr->isNoteEditMode());
            CHECK(pr->lengthInputBuffer().isEmpty());
            CHECK(window.song().findBlock(hbid.toStdString())->notes().back().duration_tick == 2880);
            CHECK(midiseq::gui::PianoRollWidget::rememberedNoteDurationTicks() == 2880);
            // Second Enter commits single Undo & exits Note Edit Mode
            CHECK(pr->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
            CHECK(!pr->isNoteEditMode());
            CHECK(window.undoStack()->count() == undo_before_edit + 1);

            // Mouse-selected note: click seed note at tick 0 pitch 60 -> type 1, 6, Enter => 3840 ticks
            QWidget* canvas = pr->canvasWidget();
            const QPointF npos(60.0 + 10.0, 24.0 + static_cast<double>(127 - 60) * 14.0 + 7.0);
            QMouseEvent mp(QEvent::MouseButtonPress, npos, npos,
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent mr(QEvent::MouseButtonRelease, npos, npos,
                           Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(canvas, &mp);
            QApplication::sendEvent(canvas, &mr);
            CHECK(pr->isMouseNoteSelected());
            CHECK(pr->handleKeyInput(Qt::Key_1, Qt::NoModifier));
            CHECK(pr->handleKeyInput(Qt::Key_6, Qt::NoModifier));
            CHECK(pr->lengthInputBuffer() == QStringLiteral("16"));
            CHECK(pr->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
            CHECK(pr->lengthInputBuffer().isEmpty());
            CHECK(window.song().findBlock(hbid.toStdString())->findNote(seed_id)->duration_tick == 3840);
            CHECK(midiseq::gui::PianoRollWidget::rememberedNoteDurationTicks() == 3840);
            window.undoStack()->undo();
            CHECK(window.song().findBlock(hbid.toStdString())->findNote(seed_id)->duration_tick == 720);
            window.undoStack()->redo();
            CHECK(window.song().findBlock(hbid.toStdString())->findNote(seed_id)->duration_tick == 3840);

            // Verify Blocks Piano Roll splits Lane/CC controls between note roll and controller lane
            CHECK(pr->hasSplitLaneToolbar());
            CHECK(!window.trackTimeline()->melodyPianoRoll()->hasSplitLaneToolbar());
            pumpEventsMs(10);
            if (auto* lane_combo = pr->findChild<QComboBox*>(QStringLiteral("pianoRollLaneCombo"))) {
                const int lane_y = lane_combo->mapTo(pr, QPoint(0, 0)).y();
                const int lane_canvas_y = pr->controllerLaneCanvasWidget()->mapTo(pr, QPoint(0, 0)).y();
                const int top_snap_y = pr->findChild<QLabel*>(QStringLiteral("pianoRollTitleLabel"))
                                           ->mapTo(pr, QPoint(0, 0)).y();
                CHECK(lane_y > top_snap_y);
                CHECK(lane_y <= lane_canvas_y);
            } else {
                CHECK(false);
            }

            // Mouse-selected note: click seed note, type 1, 4, then click empty cell =>
            // MUST commit length (14 * 240 = 3360) and NOT insert a new note!
            QApplication::sendEvent(canvas, &mp);
            QApplication::sendEvent(canvas, &mr);
            const size_t notes_before_click_commit =
                window.song().findBlock(hbid.toStdString())->notes().size();
            CHECK(pr->isMouseNoteSelected());
            CHECK(pr->handleKeyInput(Qt::Key_1, Qt::NoModifier));
            CHECK(pr->handleKeyInput(Qt::Key_4, Qt::NoModifier));
            CHECK(pr->lengthInputBuffer() == QStringLiteral("14"));
            const QPointF empty_pos(60.0 + 4800.0 * pr->pixelsPerTick(),
                                    24.0 + static_cast<double>(127 - 75) * 14.0 + 7.0);
            QMouseEvent emp(QEvent::MouseButtonPress, empty_pos, empty_pos,
                            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent emr(QEvent::MouseButtonRelease, empty_pos, empty_pos,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(canvas, &emp);
            QApplication::sendEvent(canvas, &emr);
            CHECK(pr->lengthInputBuffer().isEmpty());
            CHECK(window.song().findBlock(hbid.toStdString())->notes().size() == notes_before_click_commit);
            CHECK(window.song().findBlock(hbid.toStdString())->findNote(seed_id)->duration_tick == 3360);
            CHECK(midiseq::gui::PianoRollWidget::rememberedNoteDurationTicks() == 3360);

            // Arrow move exits mouse_note_selected_ so top-row digit 3 inserts a 720-tick note
            CHECK(pr->handleKeyInput(Qt::Key_Right, Qt::NoModifier));
            CHECK(!pr->isMouseNoteSelected());
            pr->setKeyboardCursor(midiseq::kPPQ * 16, 70);
            CHECK(pr->handleKeyInput(Qt::Key_3, Qt::NoModifier));
            CHECK(window.song().findBlock(hbid.toStdString())->notes().back().duration_tick == 720);
        }

        midiseq::gui::PianoRollWidget::setRememberLastNoteLength(orig_mem_opt, false);
        midiseq::gui::PianoRollWidget::setRememberedNoteDurationTicks(orig_mem_dur);

        bs->selectBlock(hbid);
        bs->deleteSelectedBlockProgrammatic();
        window.openTrackTimeline();
        window.trackTimeline()->refreshAll();
    }

    // 8n. Blocks Rec (Live) (r) / Overdub / Auto-Q / Step In / Rest / |< + no "Editing " status label
    {
        window.trackTimeline()->selectTrack(2, 0);
        window.openBlockStudio(QString());
        pumpEventsMs(20);

        const QString rbid = bs->createNewBlockProgrammatic(QStringLiteral("REC"));
        bs->selectBlock(rbid);
        auto* rblk = window.song().findBlock(rbid.toStdString());
        CHECK(rblk != nullptr);
        if (rblk) {
            rblk->clearNotes();
            rblk->length_ticks = 4 * 4 * midiseq::kPPQ;
            rblk->default_channel = 15;  // Ch 16
            bs->refreshFromBlock(rbid);
        }
        pumpEventsMs(20);

        // Monitor channel tracks active Block default channel
        CHECK(window.engine().recordMonitorChannel() == 15);

        // Verify all 6 recording/step controls exist right of GM combo, and no "Editing " label remains
        auto* tbar = bs->transportBarWidget();
        CHECK(tbar != nullptr);
        auto* gm_cb = tbar->findChild<QComboBox*>(QStringLiteral("blockAuditionGmProgramCombo"));
        auto* rec_btn = tbar->findChild<QPushButton*>(QStringLiteral("blockRecLiveBtn"));
        auto* mode_cb = tbar->findChild<QComboBox*>(QStringLiteral("blockRecModeCombo"));
        auto* autoq_cb = tbar->findChild<QCheckBox*>(QStringLiteral("blockAutoQCheck"));
        auto* step_btn = tbar->findChild<QPushButton*>(QStringLiteral("blockStepInBtn"));
        auto* rest_btn = tbar->findChild<QPushButton*>(QStringLiteral("blockStepRestBtn"));
        auto* rew_btn = tbar->findChild<QPushButton*>(QStringLiteral("blockStepRewindBtn"));
        CHECK(gm_cb && rec_btn && mode_cb && autoq_cb && step_btn && rest_btn && rew_btn);
        if (gm_cb && rec_btn) {
            CHECK(rec_btn->geometry().left() >= gm_cb->geometry().right());
        }
        bool found_editing_label = false;
        for (auto* lbl : tbar->findChildren<QLabel*>()) {
            if (lbl->text().contains(QStringLiteral("Editing "))) {
                found_editing_label = true;
            }
        }
        CHECK(!found_editing_label);

        // Scheme Q2: 'r' is freed from Tracker note entry, so 'r' toggles Rec (Live) in BOTH Piano Roll and Tracker
        bs->setLiveRecordArmed(false);
        bs->focusPane(midiseq::gui::BlockStudioWidget::FocusPane::PianoRoll);
        pumpEventsMs(10);
        {
            QKeyEvent ov(QEvent::ShortcutOverride, Qt::Key_R, Qt::NoModifier);
            QApplication::sendEvent(bs->pianoRoll()->canvasWidget(), &ov);
            QKeyEvent ev(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier);
            QApplication::sendEvent(bs->pianoRoll()->canvasWidget(), &ev);
        }
        CHECK(bs->isLiveRecordArmed());
        bs->focusPane(midiseq::gui::BlockStudioWidget::FocusPane::Tracker);
        pumpEventsMs(10);
        {
            QKeyEvent ov(QEvent::ShortcutOverride, Qt::Key_R, Qt::NoModifier);
            QApplication::sendEvent(bs->trackerEditor()->canvasWidget(), &ov);
            QKeyEvent ev(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier);
            QApplication::sendEvent(bs->trackerEditor()->canvasWidget(), &ev);
        }
        CHECK(!bs->isLiveRecordArmed());  // toggled OFF consistently inside Tracker
        bs->setLiveRecordArmed(false);
        if (auto* tblk = window.song().findBlock(rbid.toStdString())) {
            // Tracker's QWERTY note entry may have inserted a note for 'R' (F+1); reset before Step Input
            tblk->clearNotes();
            bs->refreshFromBlock(rbid);
        }

        // Step Input + Rest + |<
        bs->pianoRoll()->setSnapGridTicks(midiseq::kPPQ / 4);  // 240 ticks
        bs->setStepInputActive(true);
        bs->setStepCursorTick(0);
        bs->processRecordedMidiIn({0, midiseq::MidiMessage::noteOn(0, 64, 98)}, false);
        CHECK(bs->stepCursorTick() == 240);
        rest_btn->click();
        CHECK(bs->stepCursorTick() == 480);
        bs->processRecordedMidiIn({0, midiseq::MidiMessage::noteOn(0, 67, 102)}, false);
        CHECK(bs->stepCursorTick() == 720);
        rew_btn->click();
        CHECK(bs->stepCursorTick() == 0);
        bs->setStepInputActive(false);

        rblk = window.song().findBlock(rbid.toStdString());
        CHECK(rblk != nullptr && rblk->notes().size() == 2);
        if (rblk && rblk->notes().size() == 2) {
            CHECK(rblk->notes()[0].channel == 15 && rblk->notes()[0].start_tick == 0);
            CHECK(rblk->notes()[1].channel == 15 && rblk->notes()[1].start_tick == 480);
        }

        // Live Recording (Overdub + Auto-Q) with NoteOn/NoteOff/CC/PitchBend -> single Undo entry
        const int undo_before_rec = window.undoStack()->count();
        bs->setRecordReplaceMode(false);
        bs->setAutoQuantizeRecorded(true);
        bs->setLiveRecordArmed(true);
        bs->processRecordedMidiIn({110, midiseq::MidiMessage::noteOn(0, 72, 110)}, true);
        bs->processRecordedMidiIn({200, midiseq::MidiMessage::cc(0, 74, 90)}, true);
        bs->processRecordedMidiIn({200, midiseq::MidiMessage::pitchBend(0, 1024)}, true);
        bs->processRecordedMidiIn({590, midiseq::MidiMessage::noteOff(0, 72, 0)}, true);
        bs->finalizeActiveLiveRecording();
        bs->setLiveRecordArmed(false);
        CHECK(window.undoStack()->count() == undo_before_rec + 1);

        rblk = window.song().findBlock(rbid.toStdString());
        CHECK(rblk != nullptr && rblk->notes().size() == 3);
        CHECK(rblk != nullptr && rblk->hasCC(74) && rblk->hasPitchBend());
        if (rblk && rblk->notes().size() == 3) {
            CHECK(rblk->notes()[2].start_tick == 0);  // Auto-Q snapped 110 -> 0
            CHECK(rblk->notes()[2].channel == 15);
        }

        // Undo / Redo live recording session cleanly
        window.undoStack()->undo();
        CHECK(window.song().findBlock(rbid.toStdString())->notes().size() == 2);
        window.undoStack()->redo();
        CHECK(window.song().findBlock(rbid.toStdString())->notes().size() == 3);

        // Switching back to Tracks restores Track monitor channel
        bs->selectBlock(rbid);
        bs->deleteSelectedBlockProgrammatic();
        window.openTrackTimeline();
        pumpEventsMs(15);
        CHECK(window.engine().recordMonitorChannel() == 2);
        window.trackTimeline()->refreshAll();
    }

    // 8b. Rec-Live-gated Metronome UI (Tracks & Blocks synced dropdowns + Settings Volume + QSettings)
    {
        auto* tl = window.trackTimeline();
        auto* bs = window.blockStudio();
        auto* sw = window.settingsWidget();
        CHECK(tl && bs && sw);

        // Backup user's existing metronome keys so tests never pollute ~/.config/midiseq/midiseq.ini
        QSettings user_settings(QSettings::IniFormat, QSettings::UserScope,
                                QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        const bool had_mode = user_settings.contains(QStringLiteral("audio/metronome_mode"));
        const QVariant saved_mode = user_settings.value(QStringLiteral("audio/metronome_mode"));
        const bool had_vol = user_settings.contains(QStringLiteral("audio/metronome_volume_pct"));
        const QVariant saved_vol = user_settings.value(QStringLiteral("audio/metronome_volume_pct"));
        const bool had_ci = user_settings.contains(QStringLiteral("audio/count_in_bars"));
        const QVariant saved_ci = user_settings.value(QStringLiteral("audio/count_in_bars"));

        // Verify defaults from an empty temporary QSettings
        QTemporaryDir met_tmp_dir;
        CHECK(met_tmp_dir.isValid());
        {
            QSettings empty_cfg(met_tmp_dir.filePath(QStringLiteral("empty.ini")), QSettings::IniFormat);
            window.loadMetronomeSettings(empty_cfg);
        }
        CHECK(window.metronomeMode() == midiseq::MetronomeMode::Audio);
        CHECK(window.engine().metronomeMode() == midiseq::MetronomeMode::Audio);
        CHECK(window.metronomeVolumePercent() == 75);
        CHECK(window.engine().metronomeVolumePercent() == 75);
        CHECK(window.countInBars() == 1);
        CHECK(window.engine().countInBars() == 1);

        auto* t_combo = tl->metronomeCombo();
        auto* b_combo = bs->metronomeCombo();
        auto* v_slider = sw->metronomeVolumeSlider();
        auto* v_spin = sw->metronomeVolumeSpin();
        auto* ci_combo = sw->countInCombo();
        CHECK(t_combo && b_combo && v_slider && v_spin && ci_combo);
        if (t_combo && b_combo && v_slider && v_spin && ci_combo) {
            CHECK(ci_combo->objectName() == QStringLiteral("settingsCountInCombo"));
            CHECK(!ci_combo->toolTip().isEmpty());
            CHECK(ci_combo->currentData().toInt() == 1);
            ci_combo->setCurrentIndex(2);  // 2 Bars
            CHECK(window.countInBars() == 2);
            CHECK(window.engine().countInBars() == 2);
            CHECK(t_combo->objectName() == QStringLiteral("tracksMetronomeCombo"));
            CHECK(b_combo->objectName() == QStringLiteral("blockMetronomeCombo"));
            CHECK(!t_combo->toolTip().isEmpty());
            CHECK(!b_combo->toolTip().isEmpty());
            CHECK(!v_slider->toolTip().isEmpty());
            CHECK(!v_spin->toolTip().isEmpty());
            CHECK(t_combo->currentData().toInt() == 1);
            CHECK(b_combo->currentData().toInt() == 1);
            CHECK(v_slider->value() == 75);
            CHECK(v_spin->value() == 75);

            // Dropdown sits immediately to the right of Rec (Live) (r) in both Tracks and Blocks
            window.openTrackTimeline();
            pumpEventsMs(15);
            QPushButton* t_rec = nullptr;
            for (auto* btn : tl->findChildren<QPushButton*>()) {
                if (btn->text() == QStringLiteral("Rec (Live) (r)")) {
                    t_rec = btn;
                    break;
                }
            }
            CHECK(t_rec != nullptr);
            if (t_rec) {
                CHECK(t_combo->geometry().left() >= t_rec->geometry().right());
            }

            window.openBlockStudio();
            pumpEventsMs(15);
            auto* b_rec = bs->transportBarWidget()->findChild<QPushButton*>(QStringLiteral("blockRecLiveBtn"));
            CHECK(b_rec != nullptr);
            if (b_rec) {
                CHECK(b_combo->geometry().left() >= b_rec->geometry().right());
            }

            // Bidirectional sync: Tracks -> Blocks + Engine, Blocks -> Tracks + Engine
            t_combo->setCurrentIndex(2);  // Ch10 HH
            CHECK(b_combo->currentData().toInt() == 2);
            CHECK(window.engine().metronomeMode() == midiseq::MetronomeMode::MidiCh10HiHat);
            b_combo->setCurrentIndex(0);  // Off
            CHECK(t_combo->currentData().toInt() == 0);
            CHECK(window.engine().metronomeMode() == midiseq::MetronomeMode::Off);
            b_combo->setCurrentIndex(2);  // Ch10 HH

            // Settings Volume slider <-> spinbox <-> Engine sync
            v_slider->setValue(42);
            CHECK(v_spin->value() == 42);
            CHECK(window.engine().metronomeVolumePercent() == 42);
            v_spin->setValue(88);
            CHECK(v_slider->value() == 88);
            CHECK(window.engine().metronomeVolumePercent() == 88);

            // Rec-Live gating follows active workspace tab (Tracks / Blocks / Settings)
            tl->setLiveRecordArmed(false);
            bs->setLiveRecordArmed(false);
            window.openTrackTimeline();
            pumpEventsMs(15);
            CHECK(!window.engine().isLiveRecordingActive());
            tl->setLiveRecordArmed(true);
            CHECK(window.engine().isLiveRecordingActive());
            window.openSettings();
            pumpEventsMs(15);
            CHECK(!window.engine().isLiveRecordingActive());
            window.openBlockStudio();
            pumpEventsMs(15);
            CHECK(!window.engine().isLiveRecordingActive());
            bs->setLiveRecordArmed(true);
            CHECK(window.engine().isLiveRecordingActive());
            bs->setStepInputActive(true);  // disarms Rec (Live)
            CHECK(!window.engine().isLiveRecordingActive());
            bs->setStepInputActive(false);
            window.openTrackTimeline();
            pumpEventsMs(15);
            CHECK(window.engine().isLiveRecordingActive());
            tl->setLiveRecordArmed(false);
            CHECK(!window.engine().isLiveRecordingActive());

            // Round-trip save/load via temporary QSettings
            QSettings rt_cfg(met_tmp_dir.filePath(QStringLiteral("roundtrip.ini")), QSettings::IniFormat);
            window.saveMetronomeSettings(rt_cfg);
            window.setMetronomeMode(midiseq::MetronomeMode::Audio, false);
            window.setMetronomeVolumePercent(15, false);
            window.setCountInBars(0, false);
            window.loadMetronomeSettings(rt_cfg);
            CHECK(window.metronomeMode() == midiseq::MetronomeMode::MidiCh10HiHat);
            CHECK(window.metronomeVolumePercent() == 88);
            CHECK(window.countInBars() == 2);
            CHECK(t_combo->currentData().toInt() == 2);
            CHECK(b_combo->currentData().toInt() == 2);
            CHECK(v_spin->value() == 88);
            CHECK(ci_combo->currentData().toInt() == 2);
        }

        // Restore user's original settings
        if (had_mode) {
            user_settings.setValue(QStringLiteral("audio/metronome_mode"), saved_mode);
        } else {
            user_settings.remove(QStringLiteral("audio/metronome_mode"));
        }
        if (had_vol) {
            user_settings.setValue(QStringLiteral("audio/metronome_volume_pct"), saved_vol);
        } else {
            user_settings.remove(QStringLiteral("audio/metronome_volume_pct"));
        }
        if (had_ci) {
            user_settings.setValue(QStringLiteral("audio/count_in_bars"), saved_ci);
        } else {
            user_settings.remove(QStringLiteral("audio/count_in_bars"));
        }
        user_settings.sync();
    }

    // 8c. Stage 1 Flattened FX Dummy-CC Matrix UI + FX Rack CC button + removed A-/A+ buttons
    {
        auto* bs = window.blockStudio();
        CHECK(bs != nullptr);
        CHECK(bs->findChild<QPushButton*>(QStringLiteral("fxRackFontDecBtn")) == nullptr);
        CHECK(bs->findChild<QPushButton*>(QStringLiteral("fxRackFontIncBtn")) == nullptr);
        CHECK(bs->findChild<QPushButton*>(QStringLiteral("blockPoolFontDecBtn")) == nullptr);
        CHECK(bs->findChild<QPushButton*>(QStringLiteral("blockPoolFontIncBtn")) == nullptr);

        auto* cc_btn = bs->fxCcMatrixButton();
        CHECK(cc_btn != nullptr && cc_btn->objectName() == QStringLiteral("fxRackCcMatrixBtn"));
        CHECK(!cc_btn->toolTip().isEmpty());

        window.openBlockStudio();
        const QString ccbid = bs->createNewBlockProgrammatic(QStringLiteral("CCM"));
        bs->selectBlock(ccbid);
        CHECK(cc_btn->text() == QStringLiteral("CC"));
        CHECK(bs->addProcessorToSelected(QStringLiteral("ChordGenerator")));
        CHECK(bs->addProcessorToSelected(QStringLiteral("ChordVariation")));

        auto* dlg = bs->processorEditor();
        CHECK(dlg != nullptr);
        bs->openProcessorEditor(0);
        pumpEventsMs(15);

        auto* q_lbl = dlg->paramBindLabel(QStringLiteral("ChordGenerator"), QStringLiteral("quality"));
        auto* d2_btn = dlg->checkBoxCcButton(QStringLiteral("ChordGenerator"), QStringLiteral("drop2"));
        CHECK(q_lbl != nullptr && !q_lbl->toolTip().isEmpty());
        CHECK(d2_btn != nullptr && !d2_btn->toolTip().isEmpty());

        // Bind CC50 -> ChordGenerator::quality, CC51 -> ChordGenerator::drop2
        midiseq::CcParamBinding b50;
        b50.cc_number = 50;
        b50.param_id = "quality";
        b50.mode = midiseq::CcMapMode::Direct;
        CHECK(dlg->setParameterCcBindingProgrammatic(QStringLiteral("quality"), b50));
        CHECK(q_lbl->text().contains(QStringLiteral("CC50")));

        midiseq::CcParamBinding b51;
        b51.cc_number = 51;
        b51.param_id = "drop2";
        b51.mode = midiseq::CcMapMode::Direct;
        CHECK(dlg->setParameterCcBindingProgrammatic(QStringLiteral("drop2"), b51));
        CHECK(d2_btn->text() == QStringLiteral("CC51"));

        // Bind CC50 -> ChordVariation::style (1-to-N across two FX stages)
        bs->openProcessorEditor(1);
        pumpEventsMs(15);
        auto* st_lbl = dlg->paramBindLabel(QStringLiteral("ChordVariation"), QStringLiteral("style"));
        CHECK(st_lbl != nullptr);
        midiseq::CcParamBinding b50_cv;
        b50_cv.cc_number = 50;
        b50_cv.param_id = "style";
        b50_cv.mode = midiseq::CcMapMode::Direct;
        CHECK(dlg->setParameterCcBindingProgrammatic(QStringLiteral("style"), b50_cv));
        CHECK(st_lbl->text().contains(QStringLiteral("CC50")));
        CHECK(cc_btn->text() == QStringLiteral("CC (3)"));

        // Undo / Redo binding cleanly
        window.undoStack()->undo();
        CHECK(cc_btn->text() == QStringLiteral("CC (2)"));
        window.undoStack()->redo();
        CHECK(cc_btn->text() == QStringLiteral("CC (3)"));

        // Open non-modal BlockCcMatrixDialog & test 3 grouped rows + one-click [Lane] jump
        bs->openCcMatrixDialog();
        pumpEventsMs(15);
        auto* mdlg = bs->ccMatrixDialog();
        CHECK(mdlg != nullptr && mdlg->isVisible());
        auto* tbl = mdlg->tableWidget();
        CHECK(tbl != nullptr && tbl->rowCount() == 3);
        if (tbl && tbl->rowCount() == 3) {
            CHECK(tbl->item(0, 0)->text() == QStringLiteral("CC50"));
            CHECK(tbl->item(1, 0)->text() == QStringLiteral("CC50"));
            CHECK(tbl->item(2, 0)->text() == QStringLiteral("CC51"));
            auto* lane_btn = mdlg->findChild<QPushButton*>(QStringLiteral("matrixLaneBtn_50_0"));
            CHECK(lane_btn != nullptr && !lane_btn->toolTip().isEmpty());
            if (lane_btn) {
                lane_btn->click();
                pumpEventsMs(15);
                CHECK(bs->editorTabs()->currentIndex() == 0);
                CHECK(bs->pianoRoll()->controllerLaneMode() == midiseq::gui::ControllerLaneMode::ControlChange);
                CHECK(bs->pianoRoll()->activeCcNumber() == 50);
                auto* lane_cb = bs->pianoRoll()->findChild<QComboBox*>(QStringLiteral("pianoRollLaneCombo"));
                CHECK(lane_cb != nullptr && lane_cb->currentText().contains(QStringLiteral("ChordGen")));

                // Adaptive discrete Combo lane: 0..24, auto StepHold, decoded label, delta-1 preserved, nudge clamped
                CHECK(bs->pianoRoll()->activeCcMaxValue() == 24);
                CHECK(bs->pianoRoll()->controllerDrawMode() == midiseq::gui::ControllerDrawMode::StepHold);
                CHECK(bs->pianoRoll()->activeCcValueLabel(2).contains(QStringLiteral("Maj7")));

                // Draw sequential 0 -> 1 -> 2 even with default ccMinDelta == 2 (bound Dummy CC uses delta 1)
                CHECK(bs->pianoRoll()->ccMinDelta() == 2);
                bs->pianoRoll()->setControllerDrawMode(midiseq::gui::ControllerDrawMode::Linear);
                bs->pianoRoll()->drawControllerRampProgrammatic(0, 0, midiseq::kPPQ * 2, 2, midiseq::kPPQ);
                auto* cblk = window.song().findBlock(ccbid.toStdString());
                CHECK(cblk != nullptr);
                if (cblk) {
                    bool has_0 = false, has_1 = false, has_2 = false;
                    for (const auto& ev : cblk->ccEvents()) {
                        if (ev.cc_number == 50 && ev.value == 0) has_0 = true;
                        if (ev.cc_number == 50 && ev.value == 1) has_1 = true;
                        if (ev.cc_number == 50 && ev.value == 2) has_2 = true;
                    }
                    CHECK(has_0 && has_1 && has_2);
                }

                // Nudge clamp stays inside [0, 24]
                bs->pianoRoll()->selectControllerEventsInRange(midiseq::kPPQ * 2, midiseq::kPPQ * 2, 0, 24);
                CHECK(bs->pianoRoll()->nudgeSelectedControllerEvents(0, 100));
                if (cblk) {
                    int max_seen = -1;
                    for (const auto& ev : cblk->ccEvents()) {
                        if (ev.cc_number == 50) max_seen = std::max(max_seen, static_cast<int>(ev.value));
                    }
                    CHECK(max_seen == 24);
                }

                // Event List 6th column 'FX Param' (Scheme E1 bidirectional edit, ColDur stays "—")
                cblk->setCCEvent(midiseq::kPPQ, 50, 2);  // Maj7
                cblk->setCCEvent(midiseq::kPPQ * 2, 51, 0);  // drop2 = OFF
                bs->eventList()->setBlock(ccbid);
                bs->eventList()->setShowAlgorithmic(false);
                bs->eventList()->refreshFromBlock();
                auto* evt_tbl = bs->eventList()->findChild<QTableWidget*>();
                CHECK(evt_tbl != nullptr && evt_tbl->columnCount() == 6);
                int maj7_row = -1;
                int drop2_row = -1;
                if (evt_tbl) {
                    for (int r = 0; r < evt_tbl->rowCount(); ++r) {
                        auto* k_it = evt_tbl->item(r, 1);
                        auto* c_it = evt_tbl->item(r, 2);
                        auto* v_it = evt_tbl->item(r, 3);
                        auto* d_it = evt_tbl->item(r, 4);
                        auto* fx_it = evt_tbl->item(r, 5);
                        if (k_it && c_it && v_it && d_it && fx_it &&
                            k_it->text() == QStringLiteral("CC")) {
                            CHECK(d_it->text() == QStringLiteral("—"));
                            if (c_it->text().contains(QStringLiteral("50")) &&
                                v_it->text() == QStringLiteral("2") &&
                                fx_it->text().contains(QStringLiteral("Maj7"))) {
                                maj7_row = r;
                            } else if (c_it->text().contains(QStringLiteral("51"))) {
                                drop2_row = r;
                            }
                        }
                    }
                }
                CHECK(maj7_row >= 0);
                CHECK(drop2_row >= 0);
                // Scheme E1: edit FX Param directly -> inverse writes Data 2 & refreshes all 1-to-N readouts
                if (maj7_row >= 0 && evt_tbl) {
                    CHECK(bs->eventList()->setFxParamValueProgrammatic(maj7_row, 4.0));  // Dom7
                    CHECK(evt_tbl->item(maj7_row, 3)->text() == QStringLiteral("4"));
                    CHECK(evt_tbl->item(maj7_row, 5)->text().contains(QStringLiteral("Dom7")));
                    CHECK(evt_tbl->item(maj7_row, 5)->text().contains(QStringLiteral("ChordVar")));
                    window.undoStack()->undo();
                    bs->eventList()->refreshFromBlock();
                    CHECK(evt_tbl->item(maj7_row, 3)->text() == QStringLiteral("2"));
                    CHECK(evt_tbl->item(maj7_row, 5)->text().contains(QStringLiteral("Maj7")));
                }
                if (drop2_row >= 0 && evt_tbl) {
                    CHECK(bs->eventList()->setFxParamValueProgrammatic(drop2_row, 1.0));  // ON -> 127
                    CHECK(evt_tbl->item(drop2_row, 3)->text() == QStringLiteral("127"));
                    CHECK(evt_tbl->item(drop2_row, 5)->text().contains(QStringLiteral("ON")));
                    CHECK(bs->eventList()->setFxParamValueProgrammatic(drop2_row, 0.0));  // OFF -> 0
                    CHECK(evt_tbl->item(drop2_row, 3)->text() == QStringLiteral("0"));
                    CHECK(evt_tbl->item(drop2_row, 5)->text().contains(QStringLiteral("OFF")));
                }
            }
        }
        mdlg->hide();
        dlg->hide();
        bs->selectBlock(ccbid);
        bs->deleteSelectedBlockProgrammatic();
    }

    // 8d. Stage 2 Dummy-CC Matrix UI coverage across remaining 7 FX pages
    {
        auto* bs = window.blockStudio();
        auto* dlg = bs->processorEditor();
        auto* cc_btn = bs->fxCcMatrixButton();
        const QString s2bid = bs->createNewBlockProgrammatic(QStringLiteral("CC2"));
        bs->selectBlock(s2bid);

        const QStringList stage2_types = {
            QStringLiteral("ScaleQuantizer"),
            QStringLiteral("ChordProgression"),
            QStringLiteral("DrumPattern"),
            QStringLiteral("BasslineGenerator"),
            QStringLiteral("RhythmComp"),
            QStringLiteral("MidiModulator"),
            QStringLiteral("MidiNoteEcho"),
        };
        for (const QString& t : stage2_types) {
            CHECK(bs->addProcessorToSelected(t));
        }

        struct ExpectedControl {
            int stage;
            const char* fx_type;
            const char* param_id;
            bool is_check;
        };
        const ExpectedControl checks[] = {
            {0, "ScaleQuantizer", "scale", false},
            {0, "ScaleQuantizer", "follow_song_scale", true},
            {1, "ChordProgression", "preset", false},
            {1, "ChordProgression", "follow_song_scale", true},
            {2, "DrumPattern", "kick_density", false},
            {2, "DrumPattern", "force_channel_10", true},
            {2, "DrumPattern", "crash_after_fill", true},
            {2, "DrumPattern", "hihat_choke", true},
            {3, "BasslineGenerator", "octave_shift", false},
            {3, "BasslineGenerator", "follow_song_scale", true},
            {4, "RhythmComp", "strum_ticks", false},
            {5, "MidiModulator", "waveform", false},
            {5, "MidiModulator", "min_val", false},
            {6, "MidiNoteEcho", "repeats", false},
            {6, "MidiNoteEcho", "dry_through", true},
        };
        for (const auto& c : checks) {
            bs->openProcessorEditor(static_cast<size_t>(c.stage));
            pumpEventsMs(5);
            const QString fx = QString::fromLatin1(c.fx_type);
            const QString pid = QString::fromLatin1(c.param_id);
            if (c.is_check) {
                auto* b = dlg->checkBoxCcButton(fx, pid);
                CHECK(b != nullptr && !b->toolTip().isEmpty());
            } else {
                auto* l = dlg->paramBindLabel(fx, pid);
                CHECK(l != nullptr && !l->toolTip().isEmpty());
            }
        }

        // Spot-bind DrumPattern::kick_density (CC50) & MidiNoteEcho::dry_through (CC51)
        bs->openProcessorEditor(2);
        midiseq::CcParamBinding dk{50, "kick_density", midiseq::CcMapMode::Linear, 0.0, 100.0, false, true};
        CHECK(dlg->setParameterCcBindingProgrammatic(QStringLiteral("kick_density"), dk));
        bs->openProcessorEditor(6);
        midiseq::CcParamBinding ed{51, "dry_through", midiseq::CcMapMode::Direct, 0.0, 1.0, false, true};
        CHECK(dlg->setParameterCcBindingProgrammatic(QStringLiteral("dry_through"), ed));
        CHECK(cc_btn->text() == QStringLiteral("CC (2)"));

        bs->openCcMatrixDialog();
        pumpEventsMs(10);
        CHECK(bs->ccMatrixDialog()->tableWidget()->rowCount() == 2);
        bs->ccMatrixDialog()->hide();
        dlg->hide();
        bs->selectBlock(s2bid);
        bs->deleteSelectedBlockProgrammatic();
    }

    // 8e. ChordOptimizer FX Editor, live stats summary, Undo/Redo, Help & Tooltips
    {
        const QString cobid = bs->createNewBlockProgrammatic(QStringLiteral("COPT"));
        bs->selectBlock(cobid);
        auto* blk = window.song().findBlock(cobid.toStdString());
        CHECK(blk != nullptr);
        if (blk) {
            blk->length_ticks = midiseq::kPPQ * 16;
            // Jumpy chords (C4, G2, A4, F2) so optimizer reduces voice motion noticeably
            auto addC = [&](midiseq::Tick t, std::initializer_list<uint8_t> ps) {
                for (uint8_t p : ps) blk->addNote(t, midiseq::kPPQ * 4, p, 96);
            };
            addC(0, {60, 64, 67, 71});
            addC(midiseq::kPPQ * 4, {43, 47, 50, 53});
            addC(midiseq::kPPQ * 8, {69, 72, 76, 79});
            addC(midiseq::kPPQ * 12, {41, 45, 48, 52});
        }
        CHECK(bs->addProcessorToSelected(QStringLiteral("ChordOptimizer")));
        bs->openProcessorEditor(0);
        pumpEventsMs(15);

        auto* dlg = bs->processorEditor();
        CHECK(dlg != nullptr);
        auto* stats_lbl = dlg->findChild<QLabel*>(QStringLiteral("coStatsLabel"));
        CHECK(stats_lbl != nullptr);
        if (stats_lbl) {
            CHECK(stats_lbl->text().contains(QStringLiteral("Analyzed 4 chords")));
            CHECK(stats_lbl->text().contains(QStringLiteral("→")));
        }

        // Verify bindable labels & checkbox CC buttons exist with tooltips
        auto* pool_lbl = dlg->paramBindLabel(QStringLiteral("ChordOptimizer"), QStringLiteral("voicing_pool"));
        auto* bass_lbl = dlg->paramBindLabel(QStringLiteral("ChordOptimizer"), QStringLiteral("bass_strategy"));
        auto* top_cc = dlg->checkBoxCcButton(QStringLiteral("ChordOptimizer"), QStringLiteral("keep_top_melody"));
        auto* loop_cc = dlg->checkBoxCcButton(QStringLiteral("ChordOptimizer"), QStringLiteral("loop_aware"));
        auto* lil_cc = dlg->checkBoxCcButton(QStringLiteral("ChordOptimizer"), QStringLiteral("low_interval_guard"));
        CHECK(pool_lbl != nullptr && !pool_lbl->toolTip().isEmpty());
        CHECK(bass_lbl != nullptr && !bass_lbl->toolTip().isEmpty());
        CHECK(top_cc != nullptr && !top_cc->toolTip().isEmpty());
        CHECK(loop_cc != nullptr && !loop_cc->toolTip().isEmpty());
        CHECK(lil_cc != nullptr && !lil_cc->toolTip().isEmpty());

        // Tooltip audit on every interactive widget inside ChordOptimizer page
        for (auto* w : dlg->findChildren<QWidget*>()) {
            if (!w->isVisible()) continue;
            if (qobject_cast<QPushButton*>(w) || qobject_cast<QComboBox*>(w) ||
                qobject_cast<QSpinBox*>(w) || qobject_cast<QCheckBox*>(w)) {
                CHECK(!w->toolTip().isEmpty());
            }
        }

        // Toggle Keep Top Melody -> Undo/Redo
        auto* keep_top_cb = [&]() -> QCheckBox* {
            for (auto* cb : dlg->findChildren<QCheckBox*>()) {
                if (cb->text().contains(QStringLiteral("Keep Top Melody"))) return cb;
            }
            return nullptr;
        }();
        CHECK(keep_top_cb != nullptr);
        if (keep_top_cb) {
            keep_top_cb->setChecked(true);
            pumpEventsMs(5);
            const auto* co = dynamic_cast<const midiseq::ChordOptimizerProcessor*>(
                window.song().findBlock(cobid.toStdString())->processors().stage(0));
            CHECK(co != nullptr && co->params().keep_top_melody);
            window.undoStack()->undo();
            pumpEventsMs(5);
            co = dynamic_cast<const midiseq::ChordOptimizerProcessor*>(
                window.song().findBlock(cobid.toStdString())->processors().stage(0));
            CHECK(co != nullptr && !co->params().keep_top_melody);
            window.undoStack()->redo();
            pumpEventsMs(5);
        }

        // Bind Dummy CC52 -> openness_pct
        midiseq::CcParamBinding ob{52, "openness_pct", midiseq::CcMapMode::Linear, 0.0, 100.0, false, true};
        CHECK(dlg->setParameterCcBindingProgrammatic(QStringLiteral("openness_pct"), ob));

        // Open Help dialog and verify content
        dlg->showHelpDialog();
        pumpEventsMs(5);
        CHECK(dlg->helpDialog() != nullptr && dlg->helpDialog()->isVisible());
        CHECK(dlg->helpBrowser() != nullptr);
        CHECK(dlg->helpBrowser()->toPlainText().contains(QStringLiteral("Chord Optimizer")));
        dlg->helpDialog()->hide();

        dlg->hide();
        bs->selectBlock(cobid);
        bs->deleteSelectedBlockProgrammatic();
    }

    // 8f. Stage 1-3 Performance Integration: async debounced edits + persistent render cache hits
    {
        window.flushPendingRecompile();
        const uint64_t submitted_before = window.asyncCompiler().jobsSubmitted();
        const QString pbid = bs->createNewBlockProgrammatic(QStringLiteral("PFBK"));
        bs->selectBlock(pbid);
        auto* pblk = window.song().findBlock(pbid.toStdString());
        CHECK(pblk != nullptr);
        if (pblk) {
            pblk->addNote(0, midiseq::kPPQ, 60, 100);
        }
        // Trigger rapid burst of edits (leading-edge submits immediately, trailing coalesced)
        for (int i = 0; i < 6; ++i) {
            bs->addProcessorToSelected(QStringLiteral("GrooveHumanizer"));
            window.undoStack()->undo();
        }
        // Let the 20ms trailing-edge debounce fire and submit to the background compiler
        pumpEventsMs(40);
        window.flushPendingRecompile();
        CHECK(window.asyncCompiler().jobsSubmitted() > submitted_before);
        CHECK(window.song().lastCompileStats().total_cache_hits > 0);
        bs->selectBlock(pbid);
        bs->deleteSelectedBlockProgrammatic();
        window.flushPendingRecompile();
    }

    // 8g. Piano Roll Scheme A+A1 (cursor on start cell direct 2-digit len + arrow auto-commit),
    //     Unified Scheme Q2 single-octave QWERTY entry + [ / ] + Oct spinbox + Follow checkbox
    {
        window.openBlockStudio(QString());
        const QString q2bid = bs->createNewBlockProgrammatic(QStringLiteral("Q2PR"));
        bs->selectBlock(q2bid);
        auto* q2_pr = bs->pianoRoll();
        CHECK(q2_pr != nullptr);
        auto* q2_blk = window.song().findBlock(q2bid.toStdString());
        CHECK(q2_blk != nullptr);
        if (q2_pr && q2_blk) {
            q2_blk->clearNotes();
            q2_blk->length_ticks = midiseq::kPPQ * 16;
            q2_pr->setSnapGridTicks(midiseq::kPPQ / 4);  // 240t step
            q2_pr->refreshFromBlock();

            // Verify exact 12-key Q2 parity between Tracker & Piano Roll
            const int q2_keys[12] = {
                Qt::Key_Z, Qt::Key_S, Qt::Key_X, Qt::Key_D, Qt::Key_C, Qt::Key_V,
                Qt::Key_G, Qt::Key_B, Qt::Key_H, Qt::Key_N, Qt::Key_J, Qt::Key_M
            };
            for (int i = 0; i < 12; ++i) {
                CHECK(midiseq::gui::TrackerEditorWidget::qwertyKeyToSemitoneOffset(q2_keys[i]) == i);
                CHECK(midiseq::gui::PianoRollWidget::qwertyKeyToSemitoneOffset(q2_keys[i]) == i);
            }
            const int unmapped_keys[] = {
                Qt::Key_Q, Qt::Key_W, Qt::Key_E, Qt::Key_R, Qt::Key_T, Qt::Key_Y, Qt::Key_U, Qt::Key_I,
                Qt::Key_2, Qt::Key_3, Qt::Key_5, Qt::Key_6, Qt::Key_7
            };
            for (int uk : unmapped_keys) {
                CHECK(midiseq::gui::TrackerEditorWidget::qwertyKeyToSemitoneOffset(uk) == -1);
                CHECK(midiseq::gui::PianoRollWidget::qwertyKeyToSemitoneOffset(uk) == -1);
            }

            // Toolbar Oct spinbox & Follow checkbox exist with tooltips
            auto* oct_spin = q2_pr->findChild<QSpinBox*>(QStringLiteral("pianoRollOctSpin"));
            auto* follow_cb = q2_pr->findChild<QCheckBox*>(QStringLiteral("pianoRollFollowNoteCheck"));
            CHECK(oct_spin != nullptr && !oct_spin->toolTip().isEmpty());
            CHECK(follow_cb != nullptr && !follow_cb->toolTip().isEmpty());
            CHECK(oct_spin && oct_spin->value() == 4);
            CHECK(follow_cb && follow_cb->isChecked());

            // Temporarily turn off Remember Note Length for predictable 240t insertion
            const bool saved_mem = midiseq::gui::PianoRollWidget::rememberLastNoteLength();
            midiseq::gui::PianoRollWidget::setRememberLastNoteLength(false, false);

            // Q2 entry: Z inserts C4 (60); ] -> Oct 5; C inserts E5 (76); [ -> Oct 4
            q2_pr->setKeyboardCursor(0, 60);
            CHECK(q2_pr->handleKeyInput(Qt::Key_Z, Qt::NoModifier));
            CHECK(q2_blk->notes().size() == 1);
            CHECK(q2_blk->notes().back().pitch == 60);
            CHECK(q2_blk->notes().back().duration_tick == 240);
            const uint64_t nid_c4 = q2_blk->notes().back().id;

            // Scheme A: cursor sits on newly inserted C4 start cell -> press 1, 2, Enter => 12*240=2880t
            const int u_before = window.undoStack()->count();
            CHECK(q2_pr->handleKeyInput(Qt::Key_1, Qt::NoModifier));
            CHECK(q2_pr->handleKeyInput(Qt::Key_2, Qt::NoModifier));
            CHECK(q2_pr->lengthInputBuffer() == QStringLiteral("12"));
            CHECK(q2_blk->notes().size() == 1);  // No duplicate note!
            CHECK(q2_pr->handleKeyInput(Qt::Key_Return, Qt::NoModifier));
            CHECK(q2_pr->lengthInputBuffer().isEmpty());
            CHECK(q2_blk->findNote(nid_c4)->duration_tick == 2880);
            CHECK(window.undoStack()->count() == u_before + 1);

            // Scheme A1: cursor on start cell -> type 8 -> press Right arrow => auto-commits 1920t AND moves right!
            q2_pr->setKeyboardCursor(0, 60);
            CHECK(q2_pr->handleKeyInput(Qt::Key_8, Qt::NoModifier));
            CHECK(q2_pr->lengthInputBuffer() == QStringLiteral("8"));
            CHECK(q2_pr->handleKeyInput(Qt::Key_Right, Qt::NoModifier));
            CHECK(q2_pr->lengthInputBuffer().isEmpty());
            CHECK(q2_blk->findNote(nid_c4)->duration_tick == 1920);
            CHECK(q2_pr->cursorTick() == 240);

            // Cursor on middle of long note (tick 480, pitch 60) -> top-row 2 still inserts a new note!
            q2_pr->setKeyboardCursor(480, 60);
            CHECK(q2_pr->handleKeyInput(Qt::Key_2, Qt::NoModifier));
            CHECK(q2_pr->lengthInputBuffer().isEmpty());
            CHECK(q2_blk->notes().size() == 2);

            // Cursor on start cell -> type 6 -> Esc cancels without changing note
            q2_pr->setKeyboardCursor(0, 60);
            CHECK(q2_pr->handleKeyInput(Qt::Key_6, Qt::NoModifier));
            CHECK(q2_pr->handleKeyInput(Qt::Key_Escape, Qt::NoModifier));
            CHECK(q2_pr->lengthInputBuffer().isEmpty());
            CHECK(q2_blk->findNote(nid_c4)->duration_tick == 1920);

            // +Oct (]) and -Oct ([) + C5/E5 check
            q2_pr->setKeyboardCursor(960, 60);
            CHECK(q2_pr->handleKeyInput(Qt::Key_BracketRight, Qt::NoModifier));
            CHECK(q2_pr->baseOctave() == 5);
            CHECK(oct_spin && oct_spin->value() == 5);
            CHECK(q2_pr->handleKeyInput(Qt::Key_C, Qt::NoModifier));
            CHECK(q2_blk->notes().back().pitch == 76);  // E5
            CHECK(q2_pr->handleKeyInput(Qt::Key_BracketLeft, Qt::NoModifier));
            CHECK(q2_pr->baseOctave() == 4);

            // Follow checkbox controls vertical viewport scrolling on octave change & note entry
            QScrollArea* sa = nullptr;
            for (auto* a : q2_pr->findChildren<QScrollArea*>()) {
                if (a->widget() == q2_pr->canvasWidget()) { sa = a; break; }
            }
            CHECK(sa != nullptr);
            if (sa && sa->verticalScrollBar() && sa->verticalScrollBar()->maximum() > 0) {
                q2_pr->setFollowNoteOnInput(true);
                q2_pr->setBaseOctave(1);
                pumpEventsMs(5);
                const int v_oct1 = sa->verticalScrollBar()->value();
                q2_pr->setBaseOctave(7);
                pumpEventsMs(5);
                const int v_oct7 = sa->verticalScrollBar()->value();
                CHECK(v_oct7 < v_oct1);  // Higher pitch = smaller vertical scroll value

                q2_pr->setFollowNoteOnInput(false);
                q2_pr->setBaseOctave(1);
                pumpEventsMs(5);
                CHECK(sa->verticalScrollBar()->value() == v_oct7);  // Did NOT scroll!
                q2_pr->setFollowNoteOnInput(true);
            }

            midiseq::gui::PianoRollWidget::setRememberLastNoteLength(saved_mem, false);
        }
        bs->selectBlock(q2bid);
        bs->deleteSelectedBlockProgrammatic();
        window.flushPendingRecompile();
    }

    // 8h. Piano Roll Navigate-Mode +/- (Option 1 + Option V2 + Shift+Arrows multi-select + Undo merge)
    {
        window.openBlockStudio(QString());
        const QString vbid = bs->createNewBlockProgrammatic(QStringLiteral("NVEL"));
        bs->selectBlock(vbid);
        auto* vpr = bs->pianoRoll();
        auto* vblk = window.song().findBlock(vbid.toStdString());
        CHECK(vpr != nullptr && vblk != nullptr);
        if (vpr && vblk) {
            vblk->clearNotes();
            vblk->length_ticks = midiseq::kPPQ * 16;
            vpr->setSnapGridTicks(midiseq::kPPQ / 4);  // 240t step
            vpr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::Velocity);
            const uint64_t n1 = vblk->addNote(0, 960, 60, 100, 0, 0);
            const uint64_t n2 = vblk->addNote(480, 480, 64, 90, 0, 0);
            vpr->refreshFromBlock();
            CHECK(!vpr->isNoteEditMode());

            // Empty cell & middle of long note: +/- returns false and changes nothing
            vpr->setKeyboardCursor(1920, 72);
            CHECK(!vpr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
            vpr->setKeyboardCursor(240, 60);  // middle of n1 (starts at 0, dur 960)
            CHECK(!vpr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
            CHECK(vblk->findNote(n1)->velocity == 100);

            // Start cell (0, 60): Keypad +, main +, =, Shift+Keypad - merge into 1 Undo step!
            vpr->setKeyboardCursor(0, 60);
            const int u0 = window.undoStack()->count();
            CHECK(vpr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));   // 100 -> 108
            CHECK(vpr->handleKeyInput(Qt::Key_Plus, Qt::NoModifier));       // 108 -> 116
            CHECK(vpr->handleKeyInput(Qt::Key_Equal, Qt::NoModifier));      // 116 -> 124
            CHECK(vpr->handleKeyInput(Qt::Key_Minus, Qt::KeypadModifier | Qt::ShiftModifier));  // 124 -> 123
            CHECK(vblk->findNote(n1)->velocity == 123);
            CHECK(window.undoStack()->count() == u0 + 1);
            window.undoStack()->undo();
            CHECK(vblk->findNote(n1)->velocity == 100);
            window.undoStack()->redo();
            CHECK(vblk->findNote(n1)->velocity == 123);

            // Scheme A1 continuity: type '6' on start cell, then Keypad + auto-commits length (1440t) AND raises velocity
            vpr->setKeyboardCursor(0, 60);
            CHECK(vpr->handleKeyInput(Qt::Key_6, Qt::NoModifier));
            CHECK(vpr->lengthInputBuffer() == QStringLiteral("6"));
            CHECK(vpr->handleKeyInput(Qt::Key_Minus, Qt::KeypadModifier));
            CHECK(vpr->lengthInputBuffer().isEmpty());
            CHECK(vblk->findNote(n1)->duration_tick == 1440);
            CHECK(vblk->findNote(n1)->velocity == 115);

            // Option V2: CC 74 lane on single note start cell (default 64 -> +8 = 72 -> -8 = 64)
            vpr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::ControlChange, 74);
            vpr->setKeyboardCursor(0, 60);
            CHECK(vpr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
            CHECK(vblk->hasCC(74));
            CHECK(vblk->ccEvents().back().value == 72);
            CHECK(vpr->handleKeyInput(Qt::Key_Minus, Qt::KeypadModifier));
            CHECK(vblk->ccEvents().back().value == 64);

            // Option V2: PitchBend lane on single note start cell (0 -> +512 -> -64 = 448)
            vpr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::PitchBend);
            vpr->setKeyboardCursor(0, 60);
            CHECK(vpr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
            CHECK(vblk->hasPitchBend());
            CHECK(vblk->pitchBendEvents().back().value == 512);
            CHECK(vpr->handleKeyInput(Qt::Key_Minus, Qt::KeypadModifier | Qt::ShiftModifier));
            CHECK(vblk->pitchBendEvents().back().value == 448);

            // Un-locked Shift+Arrows multi-select (NO Enter!): adjusts BOTH n1 and n2
            vpr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::Velocity);
            vpr->setRangeSelection(0, 60, 480, 64);
            CHECK(!vpr->isNoteEditMode());
            CHECK(vpr->hasRangeSelection());
            const int v1_b = vblk->findNote(n1)->velocity;
            const int v2_b = vblk->findNote(n2)->velocity;
            CHECK(vpr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
            CHECK(vblk->findNote(n1)->velocity == v1_b + 8);
            CHECK(vblk->findNote(n2)->velocity == v2_b + 8);

            // Multi-select CC 74 (adjusts BOTH tick 0 and tick 480)
            vpr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::ControlChange, 74);
            vpr->setRangeSelection(0, 60, 480, 64);
            CHECK(vpr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
            int cc74_at_0 = -1;
            int cc74_at_480 = -1;
            for (const auto& ev : vblk->ccEvents()) {
                if (ev.cc_number == 74 && ev.tick == 0) cc74_at_0 = ev.value;
                if (ev.cc_number == 74 && ev.tick == 480) cc74_at_480 = ev.value;
            }
            CHECK(cc74_at_0 == 72 && cc74_at_480 == 72);

            // Multi-select PitchBend (adjusts BOTH tick 0 and tick 480)
            vpr->setControllerLaneMode(midiseq::gui::ControllerLaneMode::PitchBend);
            vpr->setRangeSelection(0, 60, 480, 64);
            CHECK(vpr->handleKeyInput(Qt::Key_Plus, Qt::KeypadModifier));
            int pb_at_0 = -99999;
            int pb_at_480 = -99999;
            for (const auto& ev : vblk->pitchBendEvents()) {
                if (ev.tick == 0) pb_at_0 = ev.value;
                if (ev.tick == 480) pb_at_480 = ev.value;
            }
            CHECK(pb_at_0 == 960 && pb_at_480 == 960);

            vpr->clearRangeSelection();
        }
        bs->selectBlock(vbid);
        bs->deleteSelectedBlockProgrammatic();
        window.flushPendingRecompile();
    }

    // 9. Playback smoke check with both editors visible
    window.engine().play();
    pumpEventsMs(100);
    CHECK(window.engine().isPlaying());
    window.engine().stop();
    pumpEventsMs(50);
    CHECK(!window.engine().isPlaying());
    CHECK(window.engine().activeNoteCount() == 0);

    if (g_failures == 0) {
        std::cout << "All Phase 4 GUI tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " Phase 4 GUI test assertion(s) failed.\n";
    return 1;
}
