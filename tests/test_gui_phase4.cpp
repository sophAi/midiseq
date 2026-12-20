#include "MainWindow.hpp"
#include "PianoRollWidget.hpp"
#include "TrackMatrixWidget.hpp"
#include "TrackerEditorWidget.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QUndoStack>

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

    auto* matrix = window.trackMatrix();
    auto* undo = window.undoStack();
    CHECK(matrix != nullptr);
    CHECK(undo != nullptr);

    // 1. Open both Piano Roll and Tracker Editor on BS1 (step 0, ch 1)
    matrix->selectCell(0, 1);
    CHECK(matrix->selectedBlockId() == QStringLiteral("BS1"));
    window.openPianoRollForSelected();
    window.openTrackerForSelected();

    auto* pr = window.pianoRoll();
    auto* trk = window.trackerEditor();
    CHECK(pr != nullptr && pr->blockId() == QStringLiteral("BS1"));
    CHECK(trk != nullptr && trk->blockId() == QStringLiteral("BS1"));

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

    // 3. Create a fresh block on empty cell (0, 3) and test Tracker QWERTY entry
    matrix->selectCell(0, 3);
    const QString fresh_id = matrix->createNewBlockForSelectedCell();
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
    // Enter E (E-5 = 76) at row 2 -> cursor moves to row 4
    CHECK(trk->handleKeyInput(Qt::Key_E));
    CHECK(trk->cursorRow() == 4);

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

    // 8. Playback smoke check with both editors visible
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
