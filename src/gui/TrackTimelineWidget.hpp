#pragma once

#include "midiseq/Song.hpp"
#include "midiseq/Types.hpp"

#include <QPointer>
#include <QString>
#include <QWidget>

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

class QCheckBox;
class QComboBox;
class QFrame;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListView;
class QListWidget;
class QPushButton;
class QScrollArea;
class QSettings;
class QSortFilterProxyModel;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QStandardItemModel;
class QTabWidget;
class QTableWidget;
class QTableWidgetItem;
class QUndoStack;

namespace midiseq::gui {

class BlockDragListWidget;
class ClipTimelineCanvas;
class EventListWidget;
class FocusBorderFrame;
class GlobalAutomationWidget;
class PianoRollWidget;
class SongOverviewWidget;
class TrackerEditorWidget;

// Stage 2+3: Cakewalk Pro Audio 9 inspired 16-Track free-placement Clip Timeline
// integrated with a synchronized Melody / Clip Piano Roll Editor and MIDI Keyboard
// Live Record / Step Input controls.
class TrackTimelineWidget : public QWidget {
    Q_OBJECT

public:
    using TimelineEditedCallback = std::function<void()>;
    using BlockEditedCallback = std::function<void(const QString&)>;

    explicit TrackTimelineWidget(Song& song,
                                 QUndoStack* undo_stack,
                                 TimelineEditedCallback on_edited = {},
                                 BlockEditedCallback on_block_edited = {},
                                 QWidget* parent = nullptr);
    ~TrackTimelineWidget() override;

    void refreshAll();
    void refreshBlocksDrawer();
    void updateLiveTelemetry(uint16_t active_channel_mask, Tick playhead_tick);

    enum class FocusPane : uint8_t {
        TrackTable = 0,
        ClipTimeline = 1,
        MelodyPianoRoll = 2,
        MelodyTracker = 3,
        MelodyEvents = 4,
        ClipLibrary = 5,
        SongOverview = 6,
        GlobalAutomation = 7
    };

    struct VisualRow {
        uint8_t channel = 0;
        uint8_t lane = 0;
        bool is_sub_lane = false;
    };

    int trackRowCount() const;
    int trackColumnCount() const;
    QString trackColumnHeader(int col) const;
    int clipCount() const noexcept { return static_cast<int>(song_.clips.size()); }
    uint64_t selectedClipId() const noexcept { return selected_clip_id_; }
    int selectedTrack() const noexcept { return selected_track_; }
    int selectedLane() const noexcept { return selected_lane_; }
    QString selectedBlockId() const;

    void selectClip(uint64_t clip_id);
    void selectTrack(int track_idx, int lane = 0);
    bool isMelodyMaximized() const noexcept { return melody_maximized_; }

    // Channel Sub-Lane API
    uint8_t addSubLaneForChannel(int channel);
    bool removeSubLaneForChannel(int channel, int lane);
    bool isChannelExpanded(int channel) const noexcept;
    void setChannelExpanded(int channel, bool expanded);
    void toggleChannelExpanded(int channel);

    // 6-Station Keyboard Focus Cycle API (TrackTable -> ClipTimeline -> PianoRoll -> Tracker -> Events -> ClipLibrary)
    void focusPane(FocusPane pane);
    bool navigateFocusSpatial(int dx, int dy);
    FocusPane currentFocusPane() const noexcept { return active_focus_pane_; }
    QWidget* activeFocusTargetWidget() const noexcept;
    QString activeFocusPaneLabel() const;
    QTableWidget* trackTable() const noexcept { return track_table_; }
    QWidget* timelineCanvasWidget() const noexcept;
    QListWidget* drawerListWidget() const noexcept;
    QLineEdit* drawerSearchEdit() const noexcept { return drawer_search_; }
    QComboBox* drawerTagFilterCombo() const noexcept { return drawer_tag_filter_; }
    QSpinBox* loopStartSpin() const noexcept { return loop_start_spin_; }
    QSpinBox* loopEndSpin() const noexcept { return loop_end_spin_; }
    SongOverviewWidget* songOverview() const noexcept { return song_overview_; }
    GlobalAutomationWidget* globalAutoWidget() const noexcept { return global_auto_widget_; }
    bool isGlobalAutoVisible() const noexcept;
    void setGlobalAutoVisible(bool visible);
    QHBoxLayout* transportSlotLayout() const noexcept { return transport_slot_layout_; }
    QWidget* topBarWidget() const noexcept { return top_bar_widget_; }
    void revertLoopRangeControls();

    // Clip Timeline 3-mode full-keyboard editing API (Scheme A)
    enum class TimelineKbdMode : uint8_t {
        Navigate = 0,
        NumericInput = 1,
        ClipMove = 2
    };
    Tick timelineCursorTick() const noexcept { return tl_cursor_tick_; }
    int timelineCursorVisualRow() const noexcept { return tl_cursor_vrow_; }
    TimelineKbdMode timelineKbdMode() const noexcept { return tl_kbd_mode_; }
    QString timelineNumericBuffer() const noexcept { return tl_num_buf_; }
    bool hasTimelineRangeSelection() const noexcept { return tl_has_range_sel_; }
    const std::vector<uint64_t>& lockedMoveClipIds() const noexcept { return tl_move_clip_ids_; }
    void clearTimelineRangeSelection();
    void setTimelineRangeSelection(Tick anchor_tick, int anchor_vrow, Tick cursor_tick, int cursor_vrow);
    void setTimelineCursor(Tick tick, int visual_row);
    void moveSelectionCursorToSongTick(Tick song_tick);
    bool hasActiveClip() const noexcept;
    bool handleTimelineKeyInput(int qt_key, Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    // Clip Library (Block + Melody Pool) reorder & selection API
    bool moveSelectedDrawerBlock(int delta);
    QMenu* createClipContextMenu(uint64_t clip_id, QWidget* parent = nullptr);
    void stepDrawerSelection(int delta);
    int drawerCount() const;
    QString currentDrawerBlockId() const;

    // Clip Library font zoom (Scheme B: buttons + Ctrl+Wheel + QSettings persistence)
    static constexpr int kMinDrawerFontPx = 10;
    static constexpr int kMaxDrawerFontPx = 22;
    static constexpr int kDefaultDrawerFontPx = 13;
    int drawerFontSizePx() const noexcept { return drawer_font_px_; }
    void setDrawerFontSizePx(int px, bool persist = false);
    void saveDrawerFontSize(QSettings& settings) const;
    void loadDrawerFontSize(QSettings& settings);

    // Tracks table font zoom (synced 1-to-1 with Clip Timeline grid row height)
    static constexpr int kMinTrackFontPx = 10;
    static constexpr int kMaxTrackFontPx = 22;
    static constexpr int kDefaultTrackFontPx = 12;
    int trackTableFontSizePx() const noexcept { return track_table_font_px_; }
    int trackRowHeight() const noexcept { return track_row_height_; }
    void setTrackTableFontSizePx(int px, bool persist = false);
    void resetTrackTableFontSize(bool persist = false);
    void saveTrackTableFontSize(QSettings& settings) const;
    void loadTrackTableFontSize(QSettings& settings);

    // Clip Timeline horizontal zoom (7 levels + Ctrl+Wheel + QSettings persistence)
    static constexpr double kDefaultZoomPpt = 0.025;
    int zoomLevelCount() const noexcept;
    void setZoomPixelsPerTick(double ppt, bool persist = false);
    void stepZoom(int delta, bool persist = false);
    void resetZoom(bool persist = false);
    void saveZoomSetting(QSettings& settings) const;
    void loadZoomSetting(QSettings& settings);

    QWidget* drawerPanelWidget() const noexcept { return drawer_panel_; }
    QTableWidget* trackTableWidget() const noexcept { return track_table_; }
    QScrollArea* timelineScrollArea() const noexcept { return timeline_scroll_; }

    void setSnapEnabled(bool enabled);
    bool isSnapEnabled() const noexcept;
    void setSnapGridTicks(Tick ticks);
    Tick snapGridTicks() const noexcept;
    Tick snapTick(Tick raw_tick) const noexcept;
    Tick snapPositionTick(Tick raw_tick) const noexcept;
    Tick playheadTick() const noexcept { return playhead_tick_; }
    double pixelsPerTick() const noexcept;
    Tick timelineTotalTicks() const noexcept;
    Tick viewportStartTick() const noexcept;
    Tick viewportEndTick() const noexcept;
    void setViewportStartTick(Tick start_tick);
    void setViewportTickRange(Tick start_tick, Tick end_tick);
    void notifyViewportChanged();
    void syncLayoutAfterResize();

    void setHighlightedBlockId(const QString& block_id);
    QString highlightedBlockId() const noexcept { return highlighted_block_id_; }

    // Programmatic editing API (shared by UI actions, context menu, and tests).
    uint64_t addClipProgrammatic(int track,
                                 const QString& block_id,
                                 Tick start_tick,
                                 Tick length_ticks = 0,
                                 int lane = 0);
    uint64_t createNewBlockClipOnSelectedTrack(Tick start_tick = -1);
    bool moveResizeClipProgrammatic(uint64_t clip_id,
                                    int new_track,
                                    Tick new_start_tick,
                                    Tick new_length_ticks,
                                    int new_lane = -1);
    QString cloneSelectedClipUnique();
    int cloneTargetClipsUnique();
    uint64_t splitSelectedClipAt(Tick split_tick);
    bool deleteSelectedClip();

    void setDrawerVisible(bool visible);
    bool isDrawerVisible() const noexcept;

    // Stage 3: Integrated synchronized Melody / Clip Editor & MIDI Keyboard recorder.
    PianoRollWidget* melodyPianoRoll() const noexcept { return melody_piano_roll_; }
    TrackerEditorWidget* melodyTrackerEditor() const noexcept { return melody_tracker_; }
    EventListWidget* melodyEventList() const noexcept { return melody_events_; }
    QTabWidget* melodyTabs() const noexcept { return melody_tabs_; }
    uint64_t createNewMelodyClipProgrammatic(int bars = 1, Tick start_tick = -1);
    uint64_t createNewMelodyClipAtCursor(int channel, int lane, Tick start_tick, bool overwrite_covered);
    void setLiveRecordArmed(bool armed);
    bool isLiveRecordArmed() const noexcept;
    QComboBox* metronomeCombo() const noexcept { return metronome_combo_; }
    int metronomeMode() const noexcept;
    void setMetronomeMode(int mode);
    void setStepInputActive(bool active);
    bool isStepInputActive() const noexcept;
    void setRecordReplaceMode(bool replace);
    void setAutoQuantizeRecorded(bool enabled);
    void setStepCursorTick(Tick tick);
    Tick stepCursorTick() const noexcept { return step_cursor_tick_; }
    void processRecordedMidiIn(const TimedMidiMessage& tm, bool is_playing);
    void finalizeActiveLiveRecording();
    void resetLiveRecordingState();
    void refreshMelodyEditor();
    void setMelodyPanelVisible(bool visible);

    // Merged Marker / Vertical Divider Line & Search Combo API
    QComboBox* markerCombo() const noexcept { return marker_combo_; }
    static constexpr int kMinMarkerFontPx = 8;
    static constexpr int kMaxMarkerFontPx = 18;
    static constexpr int kDefaultMarkerFontPx = 10;
    int markerFontSizePx() const noexcept { return marker_font_px_; }
    void setMarkerFontSizePx(int px, bool persist = true);
    void resetMarkerFontSize(bool persist = true);
    int rulerHeightPx() const noexcept;
    QCheckBox* markerExtendCheck() const noexcept { return marker_extend_check_; }
    bool showMarkerExtend() const noexcept { return show_marker_extend_; }
    void setShowMarkerExtend(bool extend, bool persist = true);
    void saveMarkerUiSettings(QSettings& settings) const;
    void loadMarkerUiSettings(QSettings& settings);
    bool isTimelineCursorOnRuler() const noexcept { return tl_cursor_on_ruler_; }
    void setTimelineCursorOnRuler(bool on, Tick tick = -1);
    bool isInlineMarkerEditorVisible() const noexcept;
    void openInlineMarkerEditor(Tick tick);
    void closeInlineMarkerEditor(bool commit, bool restore_canvas_focus = true);
    void focusMarkerSearchCombo();
    void jumpToMarkerTick(Tick tick, bool restore_focus = true);
    void refreshMarkerCombo();
    void syncMarkerComboToCursor();
    uint64_t upsertMarkerProgrammatic(Tick tick,
                                      const QString& name,
                                      uint32_t color_rgb = 0,
                                      bool show_vertical_line = true);
    bool removeMarkerAtTickProgrammatic(Tick tick);
    bool toggleVerticalLineProgrammatic(Tick tick);
    void selectClipsInTimeRange(Tick start_tick, Tick end_tick_excl);

signals:
    void trackMuteToggled(int channel, bool muted);
    void trackMixImmediateRequested(uint8_t channel, uint8_t cc_num, uint8_t value);
    void trackSoloToggled(int channel, bool soloed);
    void selectedTrackChanged(int channel);
    void clipSelected(uint64_t clip_id, int track, const QString& block_id);
    void songStructureChanged();
    void seekRequested(Tick tick);
    void viewportChanged(Tick start_tick, Tick end_tick, Tick total_ticks);
    void loopRangeChanged(bool enabled, Tick start_tick, Tick end_tick);
    void previewNoteRequested(uint8_t channel, uint8_t pitch, uint8_t velocity);
    void openBlockStudioRequested(const QString& block_id);
    void openPianoRollRequested(uint64_t clip_id, const QString& block_id);
    void openTrackerRequested(uint64_t clip_id, const QString& block_id);
    void liveRecordArmedChanged(bool armed);
    void metronomeModeChanged(int mode);

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override;
    void resizeEvent(QResizeEvent* event) override;

private slots:
    void onTrackItemChanged(QTableWidgetItem* item);
    void onTrackCurrentCellChanged(int cur_row, int cur_col, int prev_row, int prev_col);
    void onTrackCellClicked(int row, int col);
    void onTrackCellDoubleClicked(int row, int col);

private:
    friend class ClipTimelineCanvas;

    void buildUi();
    void rebuildVisualRows();
    int visualRowFor(int channel, int lane) const noexcept;
    void updateFocusVisuals();
    void updateStatusCellVisual(int vrow);
    void cycleStatusAtVisualRow(int vrow);
    void toggleMuteAtVisualRow(int vrow);
    void toggleSoloAtVisualRow(int vrow);
    void activateCellAt(int vrow, int col);
    void syncMelodyPlayhead();
    void updateActiveClipForSelectedTrack();
    void syncActiveClipToCell(int channel, int lane, Tick tick);
    void onMelodyMaximizeToggled(bool maximized);
    void populateTrackTable();
    void refreshDrawerTagFilterCombo();
    void populateDrawerList();
    void saveDrawerFontSize() const;
    void loadDrawerFontSize();
    void applyTrackTableFontSize();
    void updateCanvasGeometry();
    void applyLoopRangeControls();
    void syncLoopRangeFromSong();
    void commitClipsEdit(std::vector<TrackClip> before,
                         std::vector<TrackClip> after,
                         const QString& description);
    void commitTracksClipsEdit(std::array<TrackConfig, kNumChannels> before_tracks,
                               std::vector<TrackClip> before_clips,
                               std::array<TrackConfig, kNumChannels> after_tracks,
                               std::vector<TrackClip> after_clips,
                               const QString& description);
    void commitFullEdit(std::vector<TrackClip> before_clips,
                        std::unordered_map<std::string, MidiBlock> before_blocks,
                        std::vector<TrackClip> after_clips,
                        std::unordered_map<std::string, MidiBlock> after_blocks,
                        const QString& description,
                        std::vector<std::string> before_order = {},
                        std::vector<std::string> after_order = {});
    void onUndoRedoApplied();
    Tick timelineKbdStepTicks() const noexcept;
    uint64_t findClipAtCell(int channel, int lane, Tick tick) const noexcept;
    QString cloneClipsUniqueInternal(const std::vector<uint64_t>& target_clip_ids,
                                     int* out_updated_count = nullptr);
    bool timelineRangeBounds(Tick& lo_tick, Tick& hi_tick_excl, int& lo_vrow, int& hi_vrow) const noexcept;
    std::vector<uint64_t> findClipsInTimelineRange() const;
    bool isClipInLockedMove(uint64_t id) const noexcept;
    void ensureTimelineCursorVisible();
    void commitTimelineClipMove();
    void cancelTimelineClipMove();
    bool placeBlockIdAtCell(const QString& block_id, int channel, int lane, Tick start_tick, bool overwrite_covered);
    bool isPaintModeActive() const noexcept;
    Tick defaultClipLengthForBlock(const QString& block_id) const noexcept;
    void showClipContextMenu(uint64_t clip_id, const QPoint& global_pos);
    void showRulerContextMenu(Tick bar_tick, const QPoint& global_pos);
    void ensureInlineMarkerEditor();
    void commitMarkersEdit(std::vector<TimelineMarker> before,
                           std::vector<TimelineMarker> after,
                           const QString& description);
    void restoreFocusAfterMarkerSearch();

    Song& song_;
    QUndoStack* undo_stack_ = nullptr;
    TimelineEditedCallback on_edited_;
    BlockEditedCallback on_block_edited_;

    bool updating_ = false;
    int selected_track_ = 0;
    int selected_lane_ = 0;
    uint64_t selected_clip_id_ = 0;
    std::array<bool, kNumChannels> channel_expanded_{};
    std::vector<VisualRow> visual_rows_;
    FocusPane active_focus_pane_ = FocusPane::TrackTable;
    FocusPane last_middle_pane_ = FocusPane::ClipTimeline;
    FocusPane last_melody_pane_ = FocusPane::MelodyPianoRoll;
    bool switching_focus_ = false;
    bool destroying_ = false;
    bool melody_maximized_ = false;
    QList<int> saved_v_splitter_sizes_;
    double saved_v_splitter_ratio_ = 0.53;
    QString highlighted_block_id_;
    Tick playhead_tick_ = 0;
    uint16_t last_active_mask_ = 0;
    int track_table_font_px_ = kDefaultTrackFontPx;
    int track_row_height_ = 28;
    double custom_pixels_per_tick_ = kDefaultZoomPpt;

    // Clip Timeline keyboard state (Navigate / NumericInput / ClipMove / Scheme K1 Ruler)
    TimelineKbdMode tl_kbd_mode_ = TimelineKbdMode::Navigate;
    bool tl_cursor_on_ruler_ = false;
    Tick tl_cursor_tick_ = 0;
    int tl_cursor_vrow_ = 0;
    bool tl_has_range_sel_ = false;
    Tick tl_sel_anchor_tick_ = 0;
    int tl_sel_anchor_vrow_ = 0;
    QString tl_num_buf_;
    std::vector<uint64_t> tl_move_clip_ids_;
    bool tl_move_dirty_ = false;
    std::vector<TrackClip> tl_move_before_clips_;

    // Recording state
    struct RecOpenNote {
        bool active = false;
        Tick start_local_tick = 0;
        Tick raw_global_tick = 0;
        uint8_t velocity = 100;
    };
    bool rec_dirty_ = false;
    uint8_t rec_channel_ = 0;
    QString rec_block_id_;
    MidiBlock rec_before_block_;
    Tick last_rec_local_tick_ = 0;
    std::array<RecOpenNote, kNumNotes> rec_open_notes_{};
    Tick step_cursor_tick_ = 0;

    // Toolbar widgets
    FocusBorderFrame* overview_focus_frame_ = nullptr;
    SongOverviewWidget* song_overview_ = nullptr;
    FocusBorderFrame* global_auto_focus_frame_ = nullptr;
    GlobalAutomationWidget* global_auto_widget_ = nullptr;
    QWidget* top_bar_widget_ = nullptr;
    QHBoxLayout* transport_slot_layout_ = nullptr;
    void showMarkerSearchPopup();
    void hideMarkerSearchPopup();
    void selectMarkerPopupRow(int row);
    void toggleMarkerPopupFromArrow();
    void commitMarkerPopupSelection(int row);
    bool handleMarkerSearchKeyEvent(QKeyEvent* ke, bool is_shortcut_override);
    void saveMarkerUiSettings() const;
    void loadMarkerUiSettings();
    void applyMarkerFontSize();
    void setMarkerSearchFilter(const QString& text);
    QWidget* inlineMarkerRow2Widget(int idx) const noexcept;
    void updateInlineMarkerEditorVisuals();
    QComboBox* marker_combo_ = nullptr;
    QStandardItemModel* marker_model_ = nullptr;
    QSortFilterProxyModel* marker_proxy_ = nullptr;
    QListView* marker_popup_view_ = nullptr;
    int marker_popup_active_row_ = 0;
    QCheckBox* marker_extend_check_ = nullptr;
    bool show_marker_extend_ = true;
    int marker_font_px_ = kDefaultMarkerFontPx;
    bool marker_search_active_ = false;
    bool marker_last_key_was_delete_ = false;
    bool marker_has_completion_ = false;
    QString marker_typed_query_;
    QPointer<QWidget> marker_return_focus_widget_;
    QFrame* marker_inline_frame_ = nullptr;
    QLineEdit* marker_inline_edit_ = nullptr;
    QCheckBox* marker_inline_line_check_ = nullptr;
    Tick marker_inline_tick_ = 0;
    uint32_t marker_inline_color_ = 0xFFB74D;
    int marker_inline_row2_idx_ = 0;
    std::array<QPushButton*, 6> marker_inline_swatches_{};
    QCheckBox* snap_check_ = nullptr;
    QComboBox* snap_combo_ = nullptr;
    QComboBox* zoom_combo_ = nullptr;
    QCheckBox* loop_check_ = nullptr;
    QSpinBox* loop_start_spin_ = nullptr;
    QSpinBox* loop_end_spin_ = nullptr;
    QPushButton* auto_toggle_btn_ = nullptr;
    QPushButton* melody_toggle_btn_ = nullptr;
    QPushButton* drawer_toggle_btn_ = nullptr;

    // Splitters
    QSplitter* v_splitter_ = nullptr;
    QSplitter* splitter_ = nullptr;
    FocusBorderFrame* track_focus_frame_ = nullptr;
    QTableWidget* track_table_ = nullptr;
    QIcon speaker_icon_;
    QIcon speaker_dim_icon_;
    FocusBorderFrame* timeline_focus_frame_ = nullptr;
    QScrollArea* timeline_scroll_ = nullptr;
    ClipTimelineCanvas* canvas_ = nullptr;

    // Right collapsible Block Drawer
    QWidget* drawer_panel_ = nullptr;
    QLineEdit* drawer_search_ = nullptr;
    QComboBox* drawer_filter_ = nullptr;
    QComboBox* drawer_tag_filter_ = nullptr;
    QPushButton* paint_btn_ = nullptr;
    FocusBorderFrame* drawer_focus_frame_ = nullptr;
    BlockDragListWidget* drawer_list_ = nullptr;
    int drawer_font_px_ = kDefaultDrawerFontPx;

    // Bottom integrated Melody / Clip Editor & MIDI Keyboard recorder
    QWidget* melody_panel_ = nullptr;
    QLabel* melody_label_ = nullptr;
    QPushButton* rec_btn_ = nullptr;
    QComboBox* metronome_combo_ = nullptr;
    QComboBox* rec_mode_combo_ = nullptr;
    QCheckBox* auto_q_check_ = nullptr;
    QPushButton* step_in_btn_ = nullptr;
    FocusBorderFrame* melody_focus_frame_ = nullptr;
    QStackedWidget* melody_editor_stack_ = nullptr;
    QLabel* melody_empty_page_ = nullptr;
    QTabWidget* melody_tabs_ = nullptr;
    PianoRollWidget* melody_piano_roll_ = nullptr;
    TrackerEditorWidget* melody_tracker_ = nullptr;
    EventListWidget* melody_events_ = nullptr;
};

}  // namespace midiseq::gui
