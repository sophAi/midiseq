#pragma once

#include "midiseq/AlsaMidiBackend.hpp"
#include "midiseq/SequencerEngine.hpp"
#include "midiseq/Song.hpp"
#include "midiseq/SysEx.hpp"

#include <QMainWindow>
#include <cstdint>
#include <vector>

class QAction;
class QCheckBox;
class QComboBox;
class QDockWidget;
class QDoubleSpinBox;
class QLabel;
class QMdiArea;
class QMdiSubWindow;
class QSpinBox;
class QTimer;
class QUndoStack;

namespace midiseq::gui {

class BlockInspectorWidget;
class PianoRollWidget;
class TrackerEditorWidget;
class TrackMatrixWidget;

// Cakewalk Pro Audio 9 inspired MDI Main Window integrating Track View,
// horizontal Tracker Song Pattern Matrix, Enhanced Piano Roll Editor,
// Keyboard-Driven Tracker Editor, Live MIDI-In Algorithmic Rack,
// ALSA Port Manager, shared QUndoStack, and dockable Block Inspector.
class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // Accessors for testing and external integration.
    Song& song() noexcept { return song_; }
    const Song& song() const noexcept { return song_; }
    SequencerEngine& engine() noexcept { return engine_; }
    QUndoStack* undoStack() const noexcept { return undo_stack_; }
    bool isSendingSysEx() const noexcept { return !sysex_tx_queue_.empty(); }
    void sendProjectSysExNow();
    TrackMatrixWidget* trackMatrix() const noexcept { return track_matrix_; }
    BlockInspectorWidget* blockInspector() const noexcept { return inspector_; }
    PianoRollWidget* pianoRoll() const noexcept { return piano_roll_; }
    TrackerEditorWidget* trackerEditor() const noexcept { return tracker_editor_; }

    void openPianoRollForSelected();
    void openTrackerForSelected();

private slots:
    void onPlay();
    void onStop();
    void onTogglePlay();
    void onPanic();
    void onBpmChanged(double bpm);
    void onKeyScaleChanged();
    void onOpenMidiPorts();
    void onNewSong();
    void onOpenProject();
    void onSaveProject();
    void onSaveProjectAs();
    void onImportMidi();
    void onExportMidi();
    void onImportSyxToProject();
    void onExportProjectSyx();
    void onClearProjectSyx();
    void onSendNextSysExPacket();
    void onSendSysExReset(SysExResetType type);
    void onSendCustomSysEx();
    void onReloadDemoSong();
    void onSendClockToggled(bool enabled);
    void onMidiThruToggled(bool enabled);
    void onLiveRackChanged();
    void onCellSelected(int step_idx, int channel, const QString& block_id);
    void onSongModified();
    void onBlockModified(const QString& block_id);
    void onBakeRequested(const QString& block_id);
    void onPreviewNote(uint8_t channel, uint8_t pitch, uint8_t velocity);
    void onPollTelemetry();

private:
    void setupMenus();
    void setupTransportToolBar();
    void setupLiveRackToolBar();
    void setupWorkspace();
    void openPianoRollForBlock(int step_idx, int channel, const QString& block_id);
    void openTrackerForBlock(int step_idx, int channel, const QString& block_id);
    void onBlockEditedUnified(const QString& block_id);
    void recompileSongToEngine();
    void rebuildLiveProcessorChain();
    void applyLoadedSong(Song new_song, const QString& project_path, bool trigger_startup_sysex = false);
    void syncMuteSoloToEngine();
    int computePlayingStepIndex(Tick tick, Tick* step_local_tick_out = nullptr) const noexcept;
    void updateAlsaStatusMessage();

    AlsaMidiBackend backend_;
    SequencerEngine engine_;
    Song song_;
    QString current_project_path_;
    QUndoStack* undo_stack_ = nullptr;

    QMdiArea* mdi_area_ = nullptr;
    QMdiSubWindow* track_subwindow_ = nullptr;
    TrackMatrixWidget* track_matrix_ = nullptr;
    QMdiSubWindow* piano_roll_subwindow_ = nullptr;
    PianoRollWidget* piano_roll_ = nullptr;
    QMdiSubWindow* tracker_subwindow_ = nullptr;
    TrackerEditorWidget* tracker_editor_ = nullptr;
    QDockWidget* inspector_dock_ = nullptr;
    BlockInspectorWidget* inspector_ = nullptr;

    // Transport toolbar widgets
    QAction* play_action_ = nullptr;
    QAction* stop_action_ = nullptr;
    QAction* panic_action_ = nullptr;
    QAction* send_clock_action_ = nullptr;
    QAction* midi_thru_action_ = nullptr;
    QAction* auto_send_sysex_action_ = nullptr;
    QDoubleSpinBox* bpm_spin_ = nullptr;
    QComboBox* key_combo_ = nullptr;
    QComboBox* scale_combo_ = nullptr;
    QLabel* position_label_ = nullptr;
    QLabel* active_notes_label_ = nullptr;

    // Live MIDI-In Algorithmic Rack toolbar widgets
    QCheckBox* live_in_check_ = nullptr;
    QComboBox* live_chord_combo_ = nullptr;
    QComboBox* live_arp_combo_ = nullptr;
    QComboBox* live_rate_combo_ = nullptr;
    QSpinBox* live_oct_spin_ = nullptr;
    QLabel* midi_in_label_ = nullptr;

    QTimer* telemetry_timer_ = nullptr;
    QTimer* sysex_timer_ = nullptr;
    std::vector<std::vector<uint8_t>> sysex_tx_queue_;
    size_t sysex_tx_index_ = 0;
    size_t sysex_tx_bytes_ = 0;
    bool syncing_ui_ = false;
};

}  // namespace midiseq::gui
