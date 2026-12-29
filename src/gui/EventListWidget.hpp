#pragma once

#include "midiseq/Song.hpp"
#include "midiseq/Types.hpp"

#include <QString>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QMenu;
class QPushButton;
class QSettings;
class QTableWidget;
class QTableWidgetItem;
class QUndoStack;

namespace midiseq::gui {

// Shared Cakewalk PA9-style MIDI Event List editor operating directly on the
// canonical MidiBlock shared with PianoRollWidget and TrackerEditorWidget.
// Scheme 2 insertion: Ins / Keypad 0 / "+ Ins" opens a quick single-key popup
// (N = Note, C = CC, P = Pitch Bend, B = Bank + Program Change [0..127]).
class EventListWidget : public QWidget {
    Q_OBJECT

public:
    using BlockEditedCallback = std::function<void(const QString&)>;

    enum FilterKind : int {
        FilterAll = 0,
        FilterNotes = 1,
        FilterCC = 2,
        FilterPitchBend = 3,
        FilterBankProgram = 4,
    };

    enum InsertKind : int {
        InsertNote = 0,
        InsertCC = 1,
        InsertPitchBend = 2,
        InsertBankProgram = 3,
    };

    explicit EventListWidget(Song& song,
                             QUndoStack* undo_stack,
                             BlockEditedCallback on_block_edited,
                             QWidget* parent = nullptr);

    static constexpr int kMinFontPx = 10;
    static constexpr int kMaxFontPx = 22;
    static constexpr int kDefaultFontPx = 13;

    int fontSizePx() const noexcept { return font_px_; }
    void setFontSizePx(int px, bool persist = false);
    void resetFontSize(bool persist = false) { setFontSizePx(kDefaultFontPx, persist); }
    void saveFontSize(QSettings& settings) const;
    void loadFontSize(QSettings& settings);

    void setBlock(const QString& block_id);
    QString blockId() const noexcept { return block_id_; }
    QString titleText() const;
    void refreshFromBlock();
    void setPlayheadTick(Tick block_local_tick);
    int playheadRow() const noexcept { return playhead_row_; }
    void setCursorFromTick(Tick block_local_tick);
    void focusTable();
    QTableWidget* tableWidget() const noexcept { return table_; }
    int rowCount() const;

    void setFilterKind(FilterKind kind);
    FilterKind filterKind() const noexcept;
    void setShowAlgorithmic(bool show);
    bool showAlgorithmic() const noexcept;
    bool setFxParamValueProgrammatic(int row, double target_param_value);
    std::optional<MatrixBindingEntry> primaryFxBindingForRow(int row) const;
    int ccValueForRow(int row) const noexcept;

    bool insertEventOfKind(InsertKind kind, bool start_inline_edit = false);
    void showInsertPopup();
    QMenu* createInsertMenu(QWidget* parent, bool start_inline_edit = true);
    bool deleteSelectedEvent();
    bool deleteSelectedEvents();
    bool thinControllers();
    bool isLockedTransformMode() const noexcept { return lock_mode_; }
    int lockedEventCount() const noexcept;
    std::vector<int> selectedRows() const;
    void selectRowRange(int start_row, int end_row);
    bool handleKeyInput(int qt_key, Qt::KeyboardModifiers mods = Qt::NoModifier);

    static bool parseTimeText(const QString& text, Tick& out_tick, int beats_per_bar = 4);
    static bool parsePitchText(const QString& text, uint8_t& out_pitch);
    static bool parseBankText(const QString& text, int16_t& out_msb, int16_t& out_lsb);

signals:
    void previewNoteRequested(uint8_t channel, uint8_t pitch, uint8_t velocity);
    void fontSizeChanged(int px);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void onItemChanged(QTableWidgetItem* item);

private:
    enum class RowKind : uint8_t {
        BankProgram = 0,
        CC = 1,
        PitchBend = 2,
        Note = 3,
        AlgNote = 4,
    };

    struct EventRow {
        Tick tick = 0;
        RowKind kind = RowKind::Note;
        int data1 = 0;
        uint64_t note_id = 0;
        size_t vec_index = 0;
    };

    MidiBlock* currentBlock() noexcept;
    const MidiBlock* currentBlock() const noexcept;
    void buildUi();
    void applyFontSize();
    bool isRowLocked(const EventRow& er) const noexcept;
    bool enterLockedTransformMode();
    void commitLockedTransform();
    void cancelLockedTransform();
    void updatePlayheadHighlight(int prev_row, int new_row);
    void commitEdit(MidiBlock before, const MidiBlock& after, const QString& description);
    Tick defaultInsertTick() const noexcept;

    Song& song_;
    QUndoStack* undo_stack_ = nullptr;
    BlockEditedCallback on_block_edited_;

    QString block_id_;
    std::vector<EventRow> rows_;
    int playhead_row_ = -1;
    Tick last_playhead_tick_ = -1;
    bool updating_ = false;
    bool lock_mode_ = false;
    bool lock_dirty_ = false;
    MidiBlock lock_before_;
    std::vector<uint64_t> locked_note_ids_;
    std::vector<size_t> locked_cc_indices_;
    std::vector<size_t> locked_pb_indices_;
    std::vector<size_t> locked_bpc_indices_;

    int font_px_ = kDefaultFontPx;
    QLabel* title_label_ = nullptr;
    QComboBox* filter_combo_ = nullptr;
    QCheckBox* show_alg_check_ = nullptr;
    QPushButton* insert_btn_ = nullptr;
    QPushButton* delete_btn_ = nullptr;
    QPushButton* thin_btn_ = nullptr;
    QPushButton* font_dec_btn_ = nullptr;
    QPushButton* font_inc_btn_ = nullptr;
    QTableWidget* table_ = nullptr;
};

}  // namespace midiseq::gui
