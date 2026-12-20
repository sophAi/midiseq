#include "BlockInspectorWidget.hpp"
#include "MainWindow.hpp"
#include "TrackMatrixWidget.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QThread>

#include <cstdlib>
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
    auto* inspector = window.blockInspector();
    CHECK(matrix != nullptr);
    CHECK(inspector != nullptr);

    // 1. Default 3-step, 16-channel Song Matrix loaded
    CHECK(window.song().steps.size() == 3);
    CHECK(matrix->trackRowCount() == 16);
    CHECK(matrix->matrixColumnCount() == 3);

    // 2. Selecting (step=1, ch=2) loads ARP block into BlockInspectorWidget
    matrix->selectCell(1, 2);
    CHECK(matrix->selectedBlockId() == QStringLiteral("ARP"));
    CHECK(inspector->currentBlockId() == QStringLiteral("ARP"));

    // 3. Clone Unique creates a divergent copy and assigns it to (1, 2)
    const size_t before_blocks = window.song().blocks.size();
    const QString cloned_id = matrix->cloneSelectedCellUnique();
    CHECK(!cloned_id.isEmpty());
    CHECK(cloned_id != QStringLiteral("ARP"));
    CHECK(window.song().blocks.size() == before_blocks + 1);
    CHECK(matrix->selectedBlockId() == cloned_id);
    CHECK(inspector->currentBlockId() == cloned_id);

    // Original ARP block remains algorithmic and intact
    const auto* orig_arp = window.song().findBlock("ARP");
    CHECK(orig_arp != nullptr && !orig_arp->processors().empty());

    // 4. Bake converts cloned ARP block's ProcessorChain into static editable notes
    CHECK(matrix->bakeSelectedCell());
    const auto* baked = window.song().findBlock(cloned_id.toStdString());
    CHECK(baked != nullptr);
    CHECK(baked->processors().empty());
    CHECK(baked->notes().size() > 10);

    // 5. Paced non-blocking project SysEx batch transmission while stopped
    window.song().startup_sysex = {
        {0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7},
        {0xF0, 0x7D, 0x53, 0x59, 0x58, 0x47, 0x01, 0x7F, 0xF7},
    };
    window.sendProjectSysExNow();
    CHECK(!window.engine().isPlaying());
    pumpEventsMs(80);
    CHECK(!window.isSendingSysEx());

    // 6. Playback starts and stops cleanly with zero hanging notes
    window.engine().play();
    pumpEventsMs(120);
    CHECK(window.engine().isPlaying());
    window.engine().stop();
    pumpEventsMs(60);
    CHECK(!window.engine().isPlaying());
    CHECK(window.engine().activeNoteCount() == 0);

    if (g_failures == 0) {
        std::cout << "All Phase 3 GUI tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " GUI test assertion(s) failed.\n";
    return 1;
}
