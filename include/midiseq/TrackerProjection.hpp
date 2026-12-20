#pragma once

#include "midiseq/MidiBlock.hpp"
#include "midiseq/Types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace midiseq {

enum class TrackerCellKind : uint8_t {
    Empty = 0,
    NoteOn,
    NoteOff
};

struct TrackerCell {
    TrackerCellKind kind = TrackerCellKind::Empty;
    uint64_t note_id = 0;
    uint8_t channel = 0;
    uint8_t pitch = 0;
    uint8_t velocity = 0;
    uint8_t off_velocity = 0;
    uint16_t delay_ticks = 0;   // Micro-timing offset within the row [0, ticks_per_row - 1]
    Tick duration_ticks = 0;    // Exact duration (0 means Tracker implicit length until OFF/next note)
};

struct TrackerRow {
    int row_index = 0;
    std::vector<TrackerCell> columns;
};

struct TrackerGrid {
    int lpb = 4;
    Tick ticks_per_row = kPPQ / 4;
    int num_rows = 16;
    int num_columns = 1;
    std::vector<TrackerRow> rows;
};

// Lossless bidirectional projector between Tick-canonical MidiBlock and Tracker grid.
class TrackerProjection {
public:
    static TrackerGrid fromBlock(const MidiBlock& block, int min_columns = 1);
    static MidiBlock toBlock(const TrackerGrid& grid, const MidiBlock& template_meta);

    // Direct Tracker-style cell mutations applied straight to the underlying MidiBlock.
    static uint64_t putNoteAtCell(MidiBlock& block,
                                  int row,
                                  int col,
                                  uint8_t pitch,
                                  uint8_t velocity,
                                  uint16_t delay_ticks = 0,
                                  Tick duration_ticks = 0);

    static bool putNoteOffAtCell(MidiBlock& block,
                                 int row,
                                 int col,
                                 uint16_t delay_ticks = 0);

    static bool clearCell(MidiBlock& block, int row, int col);

    static void interpolateVelocity(MidiBlock& block,
                                    int start_row,
                                    int end_row,
                                    int col,
                                    uint8_t start_vel,
                                    uint8_t end_vel);

    static std::string formatNoteName(uint8_t pitch);
    static std::string formatGridAscii(const TrackerGrid& grid);
};

}  // namespace midiseq
