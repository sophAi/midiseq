#pragma once

#include "midiseq/Song.hpp"

#include <QWidget>
#include <cstdint>

class QPoint;
class QSplitter;
class QTableWidget;
class QTableWidgetItem;

namespace midiseq::gui {

// Cakewalk Pro Audio 9 style Track View aligned with a horizontal Tracker Song Pattern Matrix.
class TrackMatrixWidget : public QWidget {
    Q_OBJECT

public:
    explicit TrackMatrixWidget(Song& song, QWidget* parent = nullptr);

    void refreshAll();
    void updateLiveTelemetry(uint16_t active_channel_mask, int playing_step_idx);

    int selectedStep() const noexcept { return selected_step_; }
    int selectedChannel() const noexcept { return selected_channel_; }
    QString selectedBlockId() const;

    int trackRowCount() const;
    int matrixColumnCount() const;

    // Programmatic editing actions (shared by toolbar, context menu, and tests).
    void selectCell(int step_idx, int channel);
    void addStep();
    void removeSelectedStep();
    QString createNewBlockForSelectedCell();
    QString cloneSelectedCellUnique();
    bool bakeSelectedCell();
    void clearSelectedCell();

signals:
    void trackMuteToggled(int channel, bool muted);
    void trackSoloToggled(int channel, bool soloed);
    void trackArmToggled(int channel, bool armed);
    void cellSelected(int step_idx, int channel, const QString& block_id);
    void songStructureChanged();
    void openPianoRollRequested(int step_idx, int channel, const QString& block_id);
    void openTrackerRequested(int step_idx, int channel, const QString& block_id);

private slots:
    void onTrackItemChanged(QTableWidgetItem* item);
    void onMatrixCurrentCellChanged(int row, int col, int prev_row, int prev_col);
    void onMatrixCellDoubleClicked(int row, int col);
    void onMatrixContextMenu(const QPoint& pos);

private:
    void populateTrackTable();
    void populateMatrixTable();
    void applyMatrixCellStyle(int row, int col, bool is_playing_step);
    void showAssignDialogForCell(int row, int col);
    void editStepMetadata(int col);
    std::string generateUniqueBlockId(const std::string& prefix) const;

    Song& song_;
    bool updating_ = false;
    int selected_step_ = 0;
    int selected_channel_ = 0;
    int last_playing_step_ = -1;
    uint16_t last_active_mask_ = 0;

    QSplitter* splitter_ = nullptr;
    QTableWidget* track_table_ = nullptr;
    QTableWidget* matrix_table_ = nullptr;
};

}  // namespace midiseq::gui
