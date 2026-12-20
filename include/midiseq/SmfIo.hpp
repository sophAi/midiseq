#pragma once

#include "midiseq/Song.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace midiseq {

struct SmfImportOptions {
    // 0 = single SongStep holding the entire song.
    // >0 = slice imported channels into N-bar blocks across a Tracker Song Matrix.
    int bars_per_step = 4;
};

// Standard MIDI File (SMF) Type 1 exporter and Format 0/1 importer.
// Export renders all Song Matrix steps and non-destructive ProcessorChains.
class SmfIo {
public:
    static std::vector<uint8_t> exportSongToBytes(const Song& song);
    static bool exportSongToFile(const std::string& path,
                                 const Song& song,
                                 std::string* error_out = nullptr);

    static bool importBytesToSong(const std::vector<uint8_t>& bytes,
                                  Song& out_song,
                                  const SmfImportOptions& opts = {},
                                  std::string* error_out = nullptr);
    static bool importFileToSong(const std::string& path,
                                 Song& out_song,
                                 const SmfImportOptions& opts = {},
                                 std::string* error_out = nullptr);
};

}  // namespace midiseq
