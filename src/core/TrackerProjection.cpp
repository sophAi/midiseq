#include "midiseq/TrackerProjection.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace midiseq {

TrackerGrid TrackerProjection::fromBlock(const MidiBlock& block, int min_columns) {
    TrackerGrid grid;
    grid.lpb = block.lpb();
    grid.ticks_per_row = std::max<Tick>(1, block.ticksPerRow());
    grid.num_rows = std::max(1, block.rowCount());
    grid.num_columns = std::max(1, min_columns);

    grid.rows.resize(static_cast<size_t>(grid.num_rows));
    for (int r = 0; r < grid.num_rows; ++r) {
        grid.rows[static_cast<size_t>(r)].row_index = r;
        grid.rows[static_cast<size_t>(r)].columns.resize(static_cast<size_t>(grid.num_columns));
    }

    // Sort a copy of notes so polyphonic column assignment is deterministic.
    std::vector<NoteEvent> sorted = block.notes();
    std::stable_sort(sorted.begin(), sorted.end(), [](const NoteEvent& a, const NoteEvent& b) {
        if (a.start_tick != b.start_tick) {
            return a.start_tick < b.start_tick;
        }
        if (a.pitch != b.pitch) {
            return a.pitch < b.pitch;
        }
        return a.id < b.id;
    });

    std::vector<Tick> col_busy_until(static_cast<size_t>(grid.num_columns), -1);

    auto ensureColumns = [&](int new_count) {
        if (new_count <= grid.num_columns) {
            return;
        }
        grid.num_columns = new_count;
        for (auto& row : grid.rows) {
            row.columns.resize(static_cast<size_t>(new_count));
        }
        col_busy_until.resize(static_cast<size_t>(new_count), -1);
    };

    for (const auto& note : sorted) {
        if (note.start_tick < 0) {
            continue;
        }
        const Tick start_row_tick = note.start_tick / grid.ticks_per_row;
        if (start_row_tick >= grid.num_rows) {
            continue;
        }
        const int start_row = static_cast<int>(start_row_tick);
        const uint16_t delay = static_cast<uint16_t>(note.start_tick % grid.ticks_per_row);
        const Tick end_tick = note.start_tick + std::max<Tick>(1, note.duration_tick);

        int chosen_col = -1;
        for (int c = 0; c < grid.num_columns; ++c) {
            const auto& cell = grid.rows[static_cast<size_t>(start_row)].columns[static_cast<size_t>(c)];
            if (col_busy_until[static_cast<size_t>(c)] <= note.start_tick &&
                (cell.kind == TrackerCellKind::Empty || cell.kind == TrackerCellKind::NoteOff)) {
                chosen_col = c;
                break;
            }
        }
        if (chosen_col < 0) {
            chosen_col = grid.num_columns;
            ensureColumns(grid.num_columns + 1);
        }

        auto& on_cell = grid.rows[static_cast<size_t>(start_row)].columns[static_cast<size_t>(chosen_col)];
        on_cell.kind = TrackerCellKind::NoteOn;
        on_cell.note_id = note.id;
        on_cell.channel = note.channel;
        on_cell.pitch = note.pitch;
        on_cell.velocity = note.velocity;
        on_cell.off_velocity = note.off_velocity;
        on_cell.delay_ticks = delay;
        on_cell.duration_ticks = std::max<Tick>(1, note.duration_tick);

        col_busy_until[static_cast<size_t>(chosen_col)] = end_tick;

        // Place NoteOff visual/edit marker if it falls on a later row inside the grid.
        const Tick end_row_tick = end_tick / grid.ticks_per_row;
        const int end_row = static_cast<int>(end_row_tick);
        if (end_row > start_row && end_row < grid.num_rows) {
            auto& off_cell = grid.rows[static_cast<size_t>(end_row)].columns[static_cast<size_t>(chosen_col)];
            if (off_cell.kind == TrackerCellKind::Empty) {
                off_cell.kind = TrackerCellKind::NoteOff;
                off_cell.note_id = note.id;
                off_cell.channel = note.channel;
                off_cell.off_velocity = note.off_velocity;
                off_cell.delay_ticks = static_cast<uint16_t>(end_tick % grid.ticks_per_row);
            }
        }
    }

    return grid;
}

MidiBlock TrackerProjection::toBlock(const TrackerGrid& grid, const MidiBlock& template_meta) {
    MidiBlock out = template_meta;
    out.clearNotes();
    out.setLpb(grid.lpb);
    const Tick tpr = std::max<Tick>(1, grid.ticks_per_row);
    const Tick total_ticks = static_cast<Tick>(grid.num_rows) * tpr;
    if (out.length_ticks <= 0) {
        out.length_ticks = total_ticks;
    }

    const int safe_rows = std::min(grid.num_rows, static_cast<int>(grid.rows.size()));
    const int safe_cols = std::max(0, grid.num_columns);
    for (int c = 0; c < safe_cols; ++c) {
        for (int r = 0; r < safe_rows; ++r) {
            const auto& row_cols = grid.rows[static_cast<size_t>(r)].columns;
            if (c >= static_cast<int>(row_cols.size())) {
                continue;
            }
            const auto& cell = row_cols[static_cast<size_t>(c)];
            if (cell.kind != TrackerCellKind::NoteOn) {
                continue;
            }

            const Tick start_tick = static_cast<Tick>(r) * tpr + static_cast<Tick>(cell.delay_ticks);
            Tick duration = cell.duration_ticks;
            uint8_t off_vel = cell.off_velocity;

            if (duration <= 0) {
                // Infer implicit Tracker duration from the next NoteOff or NoteOn in this column.
                Tick end_tick = total_ticks;
                for (int r2 = r + 1; r2 < safe_rows; ++r2) {
                    const auto& next_cols = grid.rows[static_cast<size_t>(r2)].columns;
                    if (c >= static_cast<int>(next_cols.size())) {
                        continue;
                    }
                    const auto& next_cell = next_cols[static_cast<size_t>(c)];
                    if (next_cell.kind == TrackerCellKind::NoteOff) {
                        end_tick = static_cast<Tick>(r2) * tpr + static_cast<Tick>(next_cell.delay_ticks);
                        off_vel = next_cell.off_velocity;
                        break;
                    }
                    if (next_cell.kind == TrackerCellKind::NoteOn) {
                        end_tick = static_cast<Tick>(r2) * tpr + static_cast<Tick>(next_cell.delay_ticks);
                        break;
                    }
                }
                duration = std::max<Tick>(1, end_tick - start_tick);
            }

            NoteEvent ev;
            ev.id = cell.note_id;
            ev.start_tick = start_tick;
            ev.duration_tick = duration;
            ev.channel = cell.channel;
            ev.pitch = cell.pitch;
            ev.velocity = std::max<uint8_t>(1, cell.velocity);
            ev.off_velocity = off_vel;
            out.insertNoteWithId(ev);
        }
    }

    out.sortNotes();
    return out;
}

uint64_t TrackerProjection::putNoteAtCell(MidiBlock& block,
                                          int row,
                                          int col,
                                          uint8_t pitch,
                                          uint8_t velocity,
                                          uint16_t delay_ticks,
                                          Tick duration_ticks) {
    if (row < 0 || col < 0) {
        return 0;
    }
    const Tick tpr = std::max<Tick>(1, block.ticksPerRow());
    const int num_rows = std::max(1, block.rowCount());
    if (row >= num_rows) {
        return 0;
    }
    const uint16_t clamped_delay = static_cast<uint16_t>(std::min<Tick>(delay_ticks, tpr - 1));
    const Tick start_tick = static_cast<Tick>(row) * tpr + clamped_delay;
    const Tick default_dur = std::max<Tick>(1, tpr);
    const Tick dur = (duration_ticks > 0) ? duration_ticks : default_dur;

    TrackerGrid grid = fromBlock(block, col + 1);
    if (col < grid.num_columns && row < grid.num_rows) {
        const auto& existing = grid.rows[static_cast<size_t>(row)].columns[static_cast<size_t>(col)];
        if (existing.kind == TrackerCellKind::NoteOn && existing.note_id != 0) {
            block.removeNote(existing.note_id);
        }
    }

    return block.addNote(start_tick, dur, pitch, velocity, 0, block.default_channel);
}

bool TrackerProjection::putNoteOffAtCell(MidiBlock& block, int row, int col, uint16_t delay_ticks) {
    if (row < 0 || col < 0) {
        return false;
    }
    const Tick tpr = std::max<Tick>(1, block.ticksPerRow());
    const int num_rows = std::max(1, block.rowCount());
    if (row >= num_rows) {
        return false;
    }

    TrackerGrid grid = fromBlock(block, col + 1);
    if (col >= grid.num_columns) {
        return false;
    }

    const uint16_t clamped_delay = static_cast<uint16_t>(std::min<Tick>(delay_ticks, tpr - 1));
    const Tick off_tick = static_cast<Tick>(row) * tpr + clamped_delay;

    // Locate the most recent NoteOn in this column strictly before off_tick.
    for (int r = row; r >= 0; --r) {
        const auto& cell = grid.rows[static_cast<size_t>(r)].columns[static_cast<size_t>(col)];
        if (cell.kind == TrackerCellKind::NoteOn && cell.note_id != 0) {
            NoteEvent* n = block.findNote(cell.note_id);
            if (n && off_tick > n->start_tick) {
                n->duration_tick = off_tick - n->start_tick;
                return true;
            }
            return false;
        }
    }
    return false;
}

bool TrackerProjection::clearCell(MidiBlock& block, int row, int col) {
    if (row < 0 || col < 0) {
        return false;
    }
    TrackerGrid grid = fromBlock(block, col + 1);
    if (row >= grid.num_rows || col >= grid.num_columns) {
        return false;
    }
    const auto& cell = grid.rows[static_cast<size_t>(row)].columns[static_cast<size_t>(col)];
    if (cell.kind == TrackerCellKind::NoteOn && cell.note_id != 0) {
        return block.removeNote(cell.note_id);
    }
    return false;
}

void TrackerProjection::interpolateVelocity(MidiBlock& block,
                                            int start_row,
                                            int end_row,
                                            int col,
                                            uint8_t start_vel,
                                            uint8_t end_vel) {
    if (col < 0) {
        return;
    }
    if (start_row > end_row) {
        std::swap(start_row, end_row);
        std::swap(start_vel, end_vel);
    }
    TrackerGrid grid = fromBlock(block, col + 1);
    if (col >= grid.num_columns) {
        return;
    }
    start_row = std::clamp(start_row, 0, grid.num_rows - 1);
    end_row = std::clamp(end_row, 0, grid.num_rows - 1);
    const int span = end_row - start_row;

    for (int r = start_row; r <= end_row; ++r) {
        const auto& cell = grid.rows[static_cast<size_t>(r)].columns[static_cast<size_t>(col)];
        if (cell.kind != TrackerCellKind::NoteOn || cell.note_id == 0) {
            continue;
        }
        NoteEvent* n = block.findNote(cell.note_id);
        if (!n) {
            continue;
        }
        const double t = (span > 0) ? (static_cast<double>(r - start_row) / static_cast<double>(span)) : 0.0;
        const int v = static_cast<int>(std::llround(start_vel + t * (static_cast<double>(end_vel) - start_vel)));
        n->velocity = static_cast<uint8_t>(std::clamp(v, 1, 127));
    }
}

std::string TrackerProjection::formatNoteName(uint8_t pitch) {
    static constexpr std::array<const char*, 12> kNames = {
        "C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"
    };
    const int p = pitch & 0x7F;
    const int octave = (p / 12) - 1;
    const int deg = p % 12;
    return std::string(kNames[static_cast<size_t>(deg)]) + std::to_string(octave);
}

std::string TrackerProjection::formatGridAscii(const TrackerGrid& grid) {
    std::ostringstream oss;
    oss << "ROW |";
    for (int c = 0; c < grid.num_columns; ++c) {
        oss << " COL" << std::setw(2) << std::setfill('0') << c << " (NOTE VEL DLY) |";
    }
    oss << std::setfill(' ') << "\n";

    const int safe_cols = std::max(0, grid.num_columns);
    const int sep_len = 5 + safe_cols * 22;
    oss << std::string(static_cast<size_t>(sep_len), '-') << "\n";
    for (const auto& row : grid.rows) {
        oss << std::setw(3) << std::setfill('0') << row.row_index << std::setfill(' ') << " |";
        const int row_cols = std::min(safe_cols, static_cast<int>(row.columns.size()));
        for (int c = 0; c < row_cols; ++c) {
            const auto& cell = row.columns[static_cast<size_t>(c)];
            if (cell.kind == TrackerCellKind::Empty) {
                oss << " ---  ..  ..        |";
            } else if (cell.kind == TrackerCellKind::NoteOff) {
                oss << " OFF  --  d"
                    << std::hex << std::uppercase << std::setw(2) << std::setfill('0')
                    << cell.delay_ticks << std::dec << std::setfill(' ') << "       |";
            } else {
                const std::string nn = formatNoteName(cell.pitch);
                oss << " " << std::left << std::setw(4) << nn << std::right
                    << " " << std::hex << std::uppercase << std::setw(2) << std::setfill('0')
                    << static_cast<int>(cell.velocity)
                    << " d" << std::setw(2) << cell.delay_ticks
                    << std::dec << std::setfill(' ') << "       |";
            }
        }
        oss << "\n";
    }

    return oss.str();
}

}  // namespace midiseq
