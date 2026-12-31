cmake_minimum_required(VERSION 3.20)
project(midiseq VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MIDISEQ_BUILD_GUI "Build Qt6 Widgets GUI application if Qt6Widgets is available" ON)

include(GNUInstallDirs)

find_package(ALSA REQUIRED)
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# Core Library (ALSA backend, RT sequencer engine, active note tracker)
# ---------------------------------------------------------------------------
add_library(midiseq_core STATIC
    src/core/ActiveNoteTracker.cpp
    src/core/AlsaMidiBackend.cpp
    src/core/AudioMetronome.cpp
    src/core/SequencerEngine.cpp
    src/core/MidiProcessor.cpp
    src/core/MidiBlock.cpp
    src/core/TrackerProjection.cpp
    src/core/Song.cpp
    src/core/AsyncSongCompiler.cpp
    src/core/DemoSong.cpp
    src/core/ProjectSerializer.cpp
    src/core/SmfIo.cpp
)

target_include_directories(midiseq_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(midiseq_core
    PUBLIC
        ALSA::ALSA
        Threads::Threads
)

target_compile_options(midiseq_core
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

# ---------------------------------------------------------------------------
# Phase 1 CLI Prototype
# ---------------------------------------------------------------------------
add_executable(midiseq_cli
    src/cli/main.cpp
)

target_link_libraries(midiseq_cli
    PRIVATE
        midiseq_core
)

target_compile_options(midiseq_cli
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

# ---------------------------------------------------------------------------
# Automated Tests
# ---------------------------------------------------------------------------
enable_testing()

add_executable(midiseq_tests
    tests/test_phase1.cpp
)

target_link_libraries(midiseq_tests
    PRIVATE
        midiseq_core
)

target_compile_options(midiseq_tests
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

add_test(NAME midiseq_phase1_tests COMMAND midiseq_tests)

add_executable(midiseq_phase2_tests
    tests/test_phase2.cpp
)

target_link_libraries(midiseq_phase2_tests
    PRIVATE
        midiseq_core
)

target_compile_options(midiseq_phase2_tests
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

add_test(NAME midiseq_phase2_tests COMMAND midiseq_phase2_tests)

add_executable(midiseq_phase5_tests
    tests/test_phase5.cpp
)

target_link_libraries(midiseq_phase5_tests
    PRIVATE
        midiseq_core
)

target_compile_definitions(midiseq_phase5_tests
    PRIVATE
        MIDISEQ_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

target_compile_options(midiseq_phase5_tests
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

add_test(NAME midiseq_phase5_tests COMMAND midiseq_phase5_tests)

# ---------------------------------------------------------------------------
# Qt6 Widgets GUI Skeleton (Cakewalk Pro Audio 9 style)
# ---------------------------------------------------------------------------
if(MIDISEQ_BUILD_GUI)
    find_package(Qt6 6.2 COMPONENTS Widgets Network QUIET)
    if(Qt6_FOUND)
        add_library(midiseq_gui_lib STATIC
            src/gui/EventListWidget.cpp
            src/gui/EventListWidget.hpp
            src/gui/GlobalAutomationWidget.cpp
            src/gui/GlobalAutomationWidget.hpp
            src/gui/HybridSynthsClient.cpp
            src/gui/HybridSynthsClient.hpp
            src/gui/MainWindow.cpp
            src/gui/MainWindow.hpp
            src/gui/MidiPortsDialog.cpp
            src/gui/MidiPortsDialog.hpp
            src/gui/SettingsWidget.cpp
            src/gui/SettingsWidget.hpp
            src/gui/SongOverviewWidget.cpp
            src/gui/SongOverviewWidget.hpp
            src/gui/TooltipManager.cpp
            src/gui/TooltipManager.hpp
            src/gui/TrackTimelineWidget.cpp
            src/gui/TrackTimelineWidget.hpp
            src/gui/UiThemeManager.cpp
            src/gui/UiThemeManager.hpp
            src/gui/BlockCcMatrixDialog.cpp
            src/gui/BlockCcMatrixDialog.hpp
            src/gui/BlockStudioWidget.cpp
            src/gui/BlockStudioWidget.hpp
            src/gui/ParamCcBindingUi.cpp
            src/gui/ParamCcBindingUi.hpp
            src/gui/ProcessorEditorDialog.cpp
            src/gui/ProcessorEditorDialog.hpp
            src/gui/PianoRollWidget.cpp
            src/gui/PianoRollWidget.hpp
            src/gui/TrackerEditorWidget.cpp
            src/gui/TrackerEditorWidget.hpp
            src/gui/UndoCommands.hpp
        )
        set_target_properties(midiseq_gui_lib PROPERTIES AUTOMOC ON)
        target_include_directories(midiseq_gui_lib
            PUBLIC
                ${CMAKE_CURRENT_SOURCE_DIR}/src/gui
        )
        target_link_libraries(midiseq_gui_lib
            PUBLIC
                midiseq_core
                Qt6::Widgets
                Qt6::Network
        )
        target_compile_options(midiseq_gui_lib
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
        )

        add_executable(midiseq_gui
            src/gui/main.cpp
        )
        target_link_libraries(midiseq_gui
            PRIVATE
                midiseq_gui_lib
        )
        target_compile_options(midiseq_gui
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
        )

        add_executable(midiseq_gui_tests
            tests/test_gui_phase3.cpp
        )
        target_link_libraries(midiseq_gui_tests
            PRIVATE
                midiseq_gui_lib
        )
        target_compile_options(midiseq_gui_tests
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
        )
        add_test(NAME midiseq_phase3_gui_tests COMMAND midiseq_gui_tests)
        set_tests_properties(midiseq_phase3_gui_tests PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        )

        add_executable(midiseq_gui_phase4_tests
            tests/test_gui_phase4.cpp
        )
        target_link_libraries(midiseq_gui_phase4_tests
            PRIVATE
                midiseq_gui_lib
        )
        target_compile_options(midiseq_gui_phase4_tests
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
        )
        add_test(NAME midiseq_phase4_gui_tests COMMAND midiseq_gui_phase4_tests)
        set_tests_properties(midiseq_phase4_gui_tests PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        )

        install(TARGETS midiseq_gui
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )

        message(STATUS "Qt6Widgets ${Qt6_VERSION} found: midiseq_gui and midiseq_gui_tests enabled.")
    else()
        message(STATUS "Qt6Widgets (>= 6.2) not found: skipping midiseq_gui. Install with: sudo apt install qt6-base-dev")
    endif()
endif()

# ---------------------------------------------------------------------------
# Install Rules (used by build_deb.sh / CMake install)
# ---------------------------------------------------------------------------
install(TARGETS midiseq_cli
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/packaging/midiseq.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
)

install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/packaging/midiseq.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
)

install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/packaging/midiseq-mime.xml
    DESTINATION ${CMAKE_INSTALL_DATADIR}/mime/packages
    RENAME midiseq.xml
)

install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/README.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
)
