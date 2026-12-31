#pragma once

#include "midiseq/AlsaMidiBackend.hpp"
#include "midiseq/AsyncSongCompiler.hpp"
#include "midiseq/SequencerEngine.hpp"
#include "midiseq/Song.hpp"
#include "midiseq/SysEx.hpp"

#include <QIcon>
#include <QMainWindow>
#include <QPointer>
#include <array>
#include <cstdint>
#include <functional>
#include <vector>

class QAction;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QMdiArea;
class QMdiSubWindow;
class QPushButton;
class QSettings;
class QSpinBox;
class QTimer;
class QUndoStack;

namespace midiseq::gui {

class BlockStudioWidget;
class FocusSpotlightOverlay;
class HybridSynthsClient;
class PianoRollWidget;
class SettingsWidget;
class SongOverviewWidget;
class TrackerEditorWidget;
class TrackTimelineWidget;

// Cakewalk Pro Audio 9 inspired Two-Workspace Tabbed MDI Main Window:
// - Workspace 1 (F1): Block Studio (Block Pool, Source PR/Tracker, Insert-FX Rack, Render/Bake)
// - Workspace 2 (F2): Tracks & Melody Arranger (16-Track free-placement Clip Timeline)
// Plus standalone Piano Roll (F5) / Tracker Editor (F6) views and shared QUndoStack.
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
    QMdiArea* mdiArea() const noexcept { return mdi_area_; }
    bool isSendingSysEx() const noexcept {
        return (sysex_tx_queue_ && sysex_tx_index_ < sysex_tx_queue_->size()) ||
               sysex_cooldown_active_;
    }
    bool isSysExCooldownActive() const noexcept { return sysex_cooldown_active_; }
    bool isHybridSynthsRestoring() const noexcept { return hs_restore_active_; }
    void cancelSysExSend();
    void cancelHybridSynthsRestore();
    void sendProjectSysExNow();
    HybridSynthsClient* hybridSynthsClient() const noexcept { return hs_client_; }
    bool hybridSynthsAutoDumpEnabled() const noexcept { return hs_auto_dump_on_save_; }
    bool hybridSynthsAutoRestoreEnabled() const noexcept { return hs_auto_restore_on_open_; }
    void setHybridSynthsAutoDump(bool enabled, bool persist = true);
    void setHybridSynthsAutoRestore(bool enabled, bool persist = true);
    void saveHybridSynthsSettings(QSettings& settings) const;
    void loadHybridSynthsSettings(QSettings& settings);
    int currentRecompileDebounceMs() const noexcept { return engine_.isPlaying() ? 70 : 20; }
    bool sendMidiClockEnabled() const noexcept { return engine_.sendMidiClock(); }
    void setSendMidiClock(bool enabled, bool persist = true);
    void saveMidiClockSettings(QSettings& settings) const;
    void loadMidiClockSettings(QSettings& settings);
    QAction* sendClockAction() const noexcept { return send_clock_action_; }
    // Exposed for automated GUI integration tests.
    void applyLoadedSong(Song new_song, const QString& project_path, bool trigger_startup_sysex = false);

    TrackTimelineWidget* trackTimeline() const noexcept { return track_timeline_; }
    BlockStudioWidget* blockStudio() const noexcept { return block_studio_; }
    SettingsWidget* settingsWidget() const noexcept { return settings_widget_; }
    SongOverviewWidget* songOverview() const noexcept { return song_overview_; }
    QLabel* activeBlockStatusLabel() const noexcept { return active_block_status_label_; }
    PianoRollWidget* pianoRoll() const noexcept { return piano_roll_; }
    TrackerEditorWidget* trackerEditor() const noexcept { return tracker_editor_; }

    void openTrackTimeline();
    void openBlockStudio(const QString& block_id = {});
    void openSettings();
    void toggleWorkspaceTab();
    bool focusWorkspacePaneBySlot(int slot);
    bool isBlocksWorkspaceActive() const noexcept;
    void openPianoRollForSelected();
    void openTrackerForSelected();

    // Transport control API (shared by toolbar icons, shortcuts, and tests).
    void togglePlayPause();
    void rewindToStart();
    void stepForward();
    void stepBackward();
    void stepForwardBars(int bars = 4);
    void stepBackwardBars(int bars = 4);
    void seekToPosition(Tick tick);
    void focusPositionEdit();
    void flushPendingRecompile();
    const AsyncSongCompiler& asyncCompiler() const noexcept { return async_compiler_; }
    static bool parsePositionText(const QString& text, Tick& out_tick, int beats_per_bar = 4);
    void saveMidiPortSettings(QSettings& settings);
    void restoreMidiPortSettings(QSettings& settings);
    MetronomeMode metronomeMode() const noexcept { return metronome_mode_; }
    void setMetronomeMode(MetronomeMode mode, bool persist = false);
    int metronomeVolumePercent() const noexcept { return metronome_volume_pct_; }
    void setMetronomeVolumePercent(int pct, bool persist = false);
    int countInBars() const noexcept { return count_in_bars_; }
    void setCountInBars(int bars, bool persist = false);
    void saveMetronomeSettings(QSettings& settings) const;
    void loadMetronomeSettings(QSettings& settings);
    Tick transportPositionTick() const noexcept { return ui_position_tick_; }
    QAction* rewindAction() const noexcept { return rewind_action_; }
    QAction* backwardAction() const noexcept { return backward_action_; }
    QAction* backward4BarsAction() const noexcept { return backward_4bars_action_; }
    QAction* playPauseAction() const noexcept { return play_pause_action_; }
    QAction* forwardAction() const noexcept { return forward_action_; }
    QAction* forward4BarsAction() const noexcept { return forward_4bars_action_; }
    QAction* focusPositionAction() const noexcept { return focus_position_action_; }
    QAction* focusLoopStartAction() const noexcept { return focus_loop_start_action_; }
    QAction* focusLoopEndAction() const noexcept { return focus_loop_end_action_; }
    QAction* zoomInAction() const noexcept { return zoom_in_action_; }
    QAction* zoomOutAction() const noexcept { return zoom_out_action_; }
    QAction* zoomResetAction() const noexcept { return zoom_reset_action_; }
    QAction* panicAction() const noexcept { return panic_action_; }
    bool handleContextualZoom(int delta, bool persist = true);
    QLineEdit* positionEdit() const noexcept { return position_edit_; }
    QDoubleSpinBox* tooltipDelaySpin() const noexcept;
    void showFocusSpotlight();
    void hideFocusSpotlight();
    void cancelFocusSpotlight();
    bool isFocusSpotlightVisible() const noexcept;
    QString focusSpotlightLabel() const;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private slots:
    void onPlay();
    void onStop();
    void onTogglePlay();
    void onRewindToStart();
    void onStepBackward();
    void onStepForward();
    void onStepBackward4Bars();
    void onStepForward4Bars();
    void onFocusPositionEdit();
    void onFocusLoopStartEdit();
    void onFocusLoopEndEdit();
    void onPositionEditCommitted();
    void onAppFocusChanged(QWidget* old_w, QWidget* now_w);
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
    void onSysExCooldownFinished();
    void onSendSysExReset(SysExResetType type);
    void onSendCustomSysEx();
    void onReloadDemoSong();
    void onSendClockToggled(bool enabled);
    void onSongModified();
    void onBlockAuditionRequested(const QString& block_id, bool active);
    void onBlockRenamed(const QString& old_id, const QString& new_id);
    void onBlockDeleted(const QString& block_id);
    void onProgramChangeRequested(uint8_t channel, uint8_t program);
    void onPreviewNote(uint8_t channel, uint8_t pitch, uint8_t velocity);
    void onPollTelemetry();

private:
    void setupMenus();
    void setupTransportToolBar();
    void setupWorkspace();
    void showMdiSubWindow(QMdiSubWindow* sub);
    void openPianoRollForClip(uint64_t clip_id, const QString& block_id);
    void openTrackerForClip(uint64_t clip_id, const QString& block_id);
    void onBlockEditedUnified(const QString& block_id);
    void startBlockPlayback();
    void seekBlockPosition(Tick tick);
    Tick blockStepTicks() const;
    void recompileSongToEngine(bool immediate = false);
    void scheduleBlockAuditionRecompile(const QString& block_id, bool immediate = false);
    void onRecompileDebounceTimeout();
    void syncMuteSoloToEngine();
    void connectHybridSynthsInteractive(std::function<void(bool ok, const QString& status)> cb);
    bool connectHybridSynthsExclusiveByPort(const QString& alsa_port, QString* matched_desc = nullptr);
    void startHybridSynthsRestore(const std::string& state_json,
                                  const QString& source_label,
                                  bool chain_startup_sysex);
    void saveProjectToPathAsync(const QString& path, bool update_current_path);
    void finishSaveProjectToPath(const QString& path, bool update_current_path, const QString& dump_warning);
    void updateTransportPlayIcon(bool playing);
    void syncPositionToViews(Tick display_tick);
    void restoreFocusAfterPositionEdit();
    void focusLoopSpinBox(QSpinBox* spin);
    bool isLoopEditorWidget(QWidget* w) const noexcept;
    QMdiSubWindow* subWindowForWidget(QWidget* w) const noexcept;
    void saveMidiPortSettings();
    void restoreMidiPortSettings();
    void syncLiveRecordingToEngine();
    Tick computeEditorPlayheadTick(const QString& block_id, Tick song_tick) const noexcept;
    void updateAlsaStatusMessage();
    void updateActiveBlockStatusLabel();
    void showTransientStatusMessage(const QString& message, int timeout_ms = 3000, bool highlight_warn = false);
    void clearTransientStatusMessage();

    AlsaMidiBackend backend_;
    SequencerEngine engine_;
    Song song_;
    QString current_project_path_;
    QUndoStack* undo_stack_ = nullptr;

    QMdiArea* mdi_area_ = nullptr;
    QMdiSubWindow* timeline_subwindow_ = nullptr;
    TrackTimelineWidget* track_timeline_ = nullptr;
    QMdiSubWindow* block_studio_subwindow_ = nullptr;
    BlockStudioWidget* block_studio_ = nullptr;
    QMdiSubWindow* settings_subwindow_ = nullptr;
    SettingsWidget* settings_widget_ = nullptr;
    QMdiSubWindow* piano_roll_subwindow_ = nullptr;
    PianoRollWidget* piano_roll_ = nullptr;
    QMdiSubWindow* tracker_subwindow_ = nullptr;
    TrackerEditorWidget* tracker_editor_ = nullptr;
    bool auditioning_block_ = false;
    QString audition_block_id_;
    Tick block_position_tick_ = 0;
    QPointer<QMdiSubWindow> last_active_subwindow_;

    // Transport toolbar widgets
    QAction* rewind_action_ = nullptr;
    QAction* backward_action_ = nullptr;
    QAction* backward_4bars_action_ = nullptr;
    QAction* play_pause_action_ = nullptr;
    QAction* forward_action_ = nullptr;
    QAction* forward_4bars_action_ = nullptr;
    QAction* focus_position_action_ = nullptr;
    QAction* focus_loop_start_action_ = nullptr;
    QAction* focus_loop_end_action_ = nullptr;
    QAction* zoom_in_action_ = nullptr;
    QAction* zoom_out_action_ = nullptr;
    QAction* zoom_reset_action_ = nullptr;
    QAction* switch_workspace_action_ = nullptr;
    std::array<QAction*, 6> focus_pane_actions_{};
    QAction* panic_action_ = nullptr;
    QIcon play_icon_;
    QIcon pause_icon_;
    Tick ui_position_tick_ = 0;
    Tick last_synced_tick_ = -1;
    uint16_t last_synced_active_mask_ = 0;
    bool last_ui_playing_ = false;
    bool last_ui_counting_in_ = false;
    QAction* send_clock_action_ = nullptr;
    QAction* auto_send_sysex_action_ = nullptr;
    QAction* tabbed_view_action_ = nullptr;
    QDoubleSpinBox* bpm_spin_ = nullptr;
    QComboBox* key_combo_ = nullptr;
    QComboBox* scale_combo_ = nullptr;
    QLabel* position_prefix_label_ = nullptr;
    QLineEdit* position_edit_ = nullptr;
    QPointer<QWidget> last_workspace_focus_widget_;
    QPointer<QMdiSubWindow> last_workspace_subwindow_;
    QPointer<QWidget> pos_return_focus_widget_;
    QPointer<QMdiSubWindow> pos_return_subwindow_;
    bool pos_select_all_on_release_ = false;
    bool loop_select_all_on_release_ = false;
    QPointer<QSpinBox> active_loop_spin_;

    // Song Overview Minimap toolbar (row 2)
    SongOverviewWidget* song_overview_ = nullptr;
    FocusSpotlightOverlay* spotlight_overlay_ = nullptr;
    bool spotlight_origin_valid_ = false;
    bool spotlight_origin_blocks_ = false;
    int spotlight_origin_pane_ = 0;

    // Permanent 2-zone global status labels (placed in top main QToolBar under Option T1)
    QLabel* active_block_status_label_ = nullptr;
    QLabel* midi_in_label_ = nullptr;
    QPushButton* alsa_ports_btn_ = nullptr;
    QTimer* transient_status_timer_ = nullptr;
    bool transient_status_active_ = false;
    QString cached_block_status_text_;
    QString cached_block_status_tooltip_;

    QTimer* telemetry_timer_ = nullptr;
    QTimer* sysex_timer_ = nullptr;
    QTimer* sysex_cooldown_timer_ = nullptr;
    bool sysex_cooldown_active_ = false;
    bool sysex_tx_drain_pending_ = false;
    int sysex_tx_retry_count_ = 0;
    bool sysex_tx_has_end_batch_ = false;
    bool sysex_tx_has_vst_ = false;
    bool sysex_tx_has_engine_cfg_ = false;
    size_t sysex_tx_completed_packets_ = 0;
    size_t sysex_tx_completed_bytes_ = 0;
    AsyncSongCompiler async_compiler_;
    QTimer* recompile_debounce_timer_ = nullptr;
    bool recompile_trailing_pending_ = false;
    bool recompile_trailing_audition_ = false;
    QString recompile_trailing_audition_id_;
    std::shared_ptr<const Song::SysExPacketList> sysex_tx_queue_;
    size_t sysex_tx_index_ = 0;
    size_t sysex_tx_bytes_ = 0;
    HybridSynthsClient* hs_client_ = nullptr;
    bool hs_auto_dump_on_save_ = true;
    bool hs_auto_restore_on_open_ = true;
    bool hs_restore_active_ = false;
    uint64_t hs_restore_gen_ = 0;
    bool saving_project_in_flight_ = false;
    bool syncing_ui_ = false;
    bool suppress_focus_tracking_ = false;
    bool destroying_ = false;
    MetronomeMode metronome_mode_ = MetronomeMode::Audio;
    int metronome_volume_pct_ = SequencerEngine::kDefaultMetronomeVolumePct;
    int count_in_bars_ = SequencerEngine::kDefaultCountInBars;
};

}  // namespace midiseq::gui
