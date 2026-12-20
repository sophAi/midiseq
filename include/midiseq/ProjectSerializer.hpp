#pragma once

#include "midiseq/Song.hpp"

#include <string>

namespace midiseq {

// Zero-dependency JSON serializer/loader for midiseq projects (.msq.json).
// Preserves full Song state: tracks, MidiBlocks, notes, CC events,
// non-destructive ProcessorChain parameters, and SongStep Matrix.
class ProjectSerializer {
public:
    static constexpr int kFormatVersion = 1;

    static std::string toJsonString(const Song& song);
    static bool fromJsonString(const std::string& json_text,
                               Song& out_song,
                               std::string* error_out = nullptr);

    static bool saveToFile(const std::string& path,
                           const Song& song,
                           std::string* error_out = nullptr);
    static bool loadFromFile(const std::string& path,
                             Song& out_song,
                             std::string* error_out = nullptr);
};

}  // namespace midiseq
