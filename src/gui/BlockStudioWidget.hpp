#pragma once

#include "midiseq/Song.hpp"
#include "midiseq/Types.hpp"

#include <QString>
#include <QWidget>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QPushButton;
class QSettings;
class QSpinBox;
class QSplitter;
class QTabWidget;
class QToolButton;
class QUndoStack;

namespace midiseq::gui {

class BlockCcMatrixDialog;
class EventListWidget;
class PianoRollWidget;
class ProcessorEditorDialog;
class StudioFocusFrame;
class TrackerEditorWidget;

// Dedicated Window 1: Block Studio
// Left: Block Pool (create, duplicate, rename, delete, purge, filter, usage counts)
// Center: Source Piano Roll / Tracker tabs + single-block loop audition
// Right: Metadata + Insertion-FX Processor Rack (modeless ProcessorEditorDialog) + Render/Bake
class BlockStudioWidget : public QWidget {
    Q_OBJECT

public:
    using BlockEditedCallback = std::function<void(const QString&)>;

    explicit BlockStudioWidget(Song& song,
                               QUndoStack* undo_stack,
                               BlockEditedCallback on_block_edited,
                               QWidget* parent = nullptr);
    ~BlockStudioWidget() override;

    enum class FocusPane : uint8_t {
        BlockPool = 0,
        PianoRoll = 1,
        Tracker = 2,
        Events = 3,
        FxRack = 4
    };
    void focusPane(FocusPane pane);
    bool navigateFocusSpatial(int dx, int dy);
    FocusPane currentFocusPane() const noexcept { return active_focus_pane_; }
    QWidget* activeFocusTargetWidget() const noexcept;
    QString activeFocusPaneLabel() const;
    void focusEditor();

    void refreshAll();
    void refreshFromBlock(const QString& block_id);
    void selectBlock(const QString& block_id);
    QString selectedBlockId() const noexcept { return selected_block_id_; }
    void setPlayheadTick(Tick block_local_tick);
    void moveEditorCursorToTick(Tick song_tick);
    void setAuditionActive(bool active);
    bool isAuditionActive() const noexcept;
    bool isAuditionLoopEnabled() const noexcept;
    void setAuditionLoopEnabled(bool enabled);

    // Live MIDI recording & Step Input onto the selected Block (parity with Tracks Melody)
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

    QWidget* transportBarWidget() const noexcept { return transport_bar_widget_; }
    QHBoxLayout* transportSlotLayout() const noexcept { return transport_slot_layout_; }
    QCheckBox* loopCheckBox() const noexcept { return loop_check_; }
    QSplitter* splitter() const noexcept { return splitter_; }

    // Programmatic API (shared by UI actions and automated tests).
    QString createNewBlockProgrammatic(const QString& prefix = QStringLiteral("B"));
    QString duplicateSelectedBlock();
    bool renameSelectedBlockProgrammatic(const QString& new_id);
    bool deleteSelectedBlockProgrammatic();
    bool moveSelectedPoolBlock(int delta);
    int purgeUnusedBlocks();
    QMenu* createPoolContextMenu(QWidget* parent = nullptr);

    bool addProcessorToSelected(const QString& type_name);
    bool removeProcessorFromSelected(size_t index);
    bool moveProcessorInSelected(size_t from_index, size_t to_index);
    bool duplicateProcessorInSelected(size_t index);
    bool setProcessorEnabledInSelected(size_t index, bool enabled);
    void openProcessorEditor(size_t index);

    QString renderSelectedToNewBlock();
    bool bakeSelectedInPlace();

    // Extensible JSON FX Chain Presets (.mfx.json)
    static QString defaultFxPresetDirectory();
    static QString fxPresetDirectory();
    static void setFxPresetDirectory(const QString& dir, bool persist = true);
    bool saveFxPresetToFile(const QString& path,
                            const QString& name = {},
                            const QString& category = {},
                            const QString& description = {},
                            const QStringList& tags = {}) const;
    bool loadFxPresetFromFile(const QString& path,
                              bool append = false,
                              QStringList* skipped_types = nullptr);
    int installStarterFxPresets(const QString& target_dir = {});
    QToolButton* fxPresetsButton() const noexcept { return fx_presets_btn_; }

    ProcessorEditorDialog* processorEditor() const noexcept { return fx_editor_; }
    BlockCcMatrixDialog* ccMatrixDialog() const noexcept { return cc_matrix_dialog_; }
    QPushButton* fxCcMatrixButton() const noexcept { return fx_cc_matrix_btn_; }
    void openCcMatrixDialog();
    QListWidget* poolListWidget() const noexcept { return pool_list_; }
    QLineEdit* poolSearchEdit() const noexcept { return search_edit_; }
    QComboBox* poolTagFilterCombo() const noexcept { return tag_filter_combo_; }
    QSpinBox* channelSpin() const noexcept { return ch_spin_; }
    QComboBox* gmProgramCombo() const noexcept { return gm_program_combo_; }
    QLineEdit* descriptionEdit() const noexcept { return desc_edit_; }
    QLineEdit* tagsEdit() const noexcept { return tags_edit_; }
    bool sendAuditionProgramChange(int program);
    QListWidget* fxListWidget() const noexcept { return fx_list_; }
    QWidget* fxPaneWidget() const noexcept { return fx_group_; }
    QWidget* poolPaneWidget() const noexcept { return left_pane_; }
    static constexpr int kMinPoolFontPx = 10;
    static constexpr int kMaxPoolFontPx = 22;
    static constexpr int kDefaultPoolFontPx = 13;
    int poolFontSizePx() const noexcept { return pool_font_px_; }
    void setPoolFontSizePx(int px, bool persist = false);
    void resetPoolFontSize(bool persist = false);
    void savePoolFontSize(QSettings& settings) const;
    void loadPoolFontSize(QSettings& settings);
    static constexpr int kMinFxFontPx = 10;
    static constexpr int kMaxFxFontPx = 22;
    static constexpr int kDefaultFxFontPx = 11;
    int fxFontSizePx() const noexcept { return fx_font_px_; }
    void setFxFontSizePx(int px, bool persist = false);
    void resetFxFontSize(bool persist = false);
    void saveFxFontSize(QSettings& settings) const;
    void loadFxFontSize(QSettings& settings);
    QTabWidget* editorTabs() const noexcept { return editor_tabs_; }
    PianoRollWidget* pianoRoll() const noexcept { return piano_roll_; }
    TrackerEditorWidget* trackerEditor() const noexcept { return tracker_editor_; }
    EventListWidget* eventList() const noexcept { return event_list_; }

signals:
    void selectedBlockChanged(const QString& block_id);
    void blockPoolChanged();
    void blockRenamed(const QString& old_id, const QString& new_id);
    void blockDeleted(const QString& block_id);
    void auditionBlockRequested(const QString& block_id, bool active);
    void auditionLoopChanged(bool looping);
    void programChangeRequested(uint8_t channel, uint8_t program);
    void previewNoteRequested(uint8_t channel, uint8_t pitch, uint8_t velocity);
    void statusMessageRequested(const QString& message, int timeout_ms = 3000);
    void liveRecordArmedChanged(bool armed);
    void metronomeModeChanged(int mode);

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override;

private:
    void buildUi();
    void applyPoolFontSize();
    void applyFxFontSize();
    void updateFocusVisuals();
    void refreshTagFilterCombo();
    void populatePoolList();
    void populateMetadataAndFx();
    void renameSelectedBlockInteractive();
    void deleteSelectedBlockInteractive();
    void showPoolContextMenu(const QPoint& pos);
    void updateFxButtonsState();
    void updateFxCcButtonBadge();
    void notifyBlockMutated(const QString& block_id);
    void onMetadataEdited();
    void onFxItemChanged(QListWidgetItem* item);
    void rebuildFxPresetsMenu();
    void showSaveFxPresetDialog();
    void importFxPresetInteractive();
    void exportFxPresetInteractive();
    int currentFxRow() const noexcept;

    Song& song_;
    QUndoStack* undo_stack_ = nullptr;
    BlockEditedCallback on_block_edited_;

    QString selected_block_id_;
    bool reloading_ = false;
    FocusPane active_focus_pane_ = FocusPane::PianoRoll;
    FocusPane last_editor_pane_ = FocusPane::PianoRoll;
    bool switching_focus_ = false;
    bool destroying_ = false;

    QSplitter* splitter_ = nullptr;
    QWidget* left_pane_ = nullptr;
    QWidget* right_pane_ = nullptr;
    QList<int> saved_splitter_sizes_;

    // Left: Block Pool
    int pool_font_px_ = kDefaultPoolFontPx;
    QLineEdit* search_edit_ = nullptr;
    QComboBox* filter_combo_ = nullptr;
    QComboBox* tag_filter_combo_ = nullptr;
    StudioFocusFrame* pool_focus_frame_ = nullptr;
    QListWidget* pool_list_ = nullptr;
    QPushButton* pool_up_btn_ = nullptr;
    QPushButton* pool_down_btn_ = nullptr;
    QPushButton* purge_btn_ = nullptr;

    // Center: Transport + Loop + Ch/GM + Piano Roll / Tracker / Events
    bool audition_active_ = false;
    QWidget* transport_bar_widget_ = nullptr;
    QCheckBox* loop_check_ = nullptr;
    QHBoxLayout* transport_slot_layout_ = nullptr;
    QComboBox* gm_program_combo_ = nullptr;
    std::array<int, kNumChannels> last_audition_gm_program_{};
    QPushButton* rec_btn_ = nullptr;
    QComboBox* metronome_combo_ = nullptr;
    QComboBox* rec_mode_combo_ = nullptr;
    QCheckBox* auto_q_check_ = nullptr;
    QPushButton* step_in_btn_ = nullptr;
    QPushButton* rest_btn_ = nullptr;
    QPushButton* rew_step_btn_ = nullptr;

    struct OpenRecNote {
        bool active = false;
        Tick start_local_tick = 0;
        Tick raw_global_tick = 0;
        uint8_t velocity = 100;
    };
    Tick step_cursor_tick_ = 0;
    bool rec_dirty_ = false;
    uint8_t rec_channel_ = 15;
    QString rec_block_id_;
    MidiBlock rec_before_block_;
    std::array<OpenRecNote, kNumNotes> rec_open_notes_{};
    Tick last_rec_local_tick_ = 0;

    StudioFocusFrame* editor_focus_frame_ = nullptr;
    QTabWidget* editor_tabs_ = nullptr;
    PianoRollWidget* piano_roll_ = nullptr;
    TrackerEditorWidget* tracker_editor_ = nullptr;
    EventListWidget* event_list_ = nullptr;

    // Right: Metadata + Insert FX Rack + Render
    QLabel* id_label_ = nullptr;
    QLineEdit* name_edit_ = nullptr;
    QLineEdit* tags_edit_ = nullptr;
    QLineEdit* desc_edit_ = nullptr;
    QSpinBox* ch_spin_ = nullptr;
    QSpinBox* bars_spin_ = nullptr;
    QComboBox* lpb_combo_ = nullptr;
    QLabel* counts_label_ = nullptr;

    QWidget* fx_group_ = nullptr;
    int fx_font_px_ = kDefaultFxFontPx;
    QPushButton* fx_cc_matrix_btn_ = nullptr;
    QToolButton* add_fx_btn_ = nullptr;
    QToolButton* fx_presets_btn_ = nullptr;
    QMenu* fx_presets_menu_ = nullptr;
    StudioFocusFrame* fx_focus_frame_ = nullptr;
    QListWidget* fx_list_ = nullptr;
    QPushButton* fx_edit_btn_ = nullptr;
    QPushButton* fx_up_btn_ = nullptr;
    QPushButton* fx_down_btn_ = nullptr;
    QPushButton* fx_dup_btn_ = nullptr;
    QPushButton* fx_rem_btn_ = nullptr;

    QPushButton* render_new_btn_ = nullptr;
    QPushButton* bake_btn_ = nullptr;

    ProcessorEditorDialog* fx_editor_ = nullptr;
    BlockCcMatrixDialog* cc_matrix_dialog_ = nullptr;
};

}  // namespace midiseq::gui
