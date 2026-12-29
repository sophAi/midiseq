#pragma once

#include "midiseq/Song.hpp"

#include <string>
#include <vector>

namespace midiseq {

// Reusable, extensible MIDI Insert FX Chain Preset (.mfx.json, schema v1).
struct FxPresetData {
    static constexpr const char* kSchemaId = "midiseq.fx_preset";
    static constexpr int kSchemaVersion = 1;

    std::string name;
    std::string category;
    std::string author;
    std::string description;
    std::vector<std::string> tags;
    std::string created_at;
    int recommended_bars = 4;
    int recommended_lpb = 4;
    int recommended_channel = 1;  // 1..16
    ProcessorChain processors;
};

// Zero-dependency JSON serializer/loader for midiseq projects (.msq.json)
// and reusable FX Chain Presets (.mfx.json).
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

    // Extensible FX Chain Preset (.mfx.json) serialization
    static std::string toFxPresetJsonString(const FxPresetData& preset);
    static bool fromFxPresetJsonString(const std::string& json_text,
                                       FxPresetData& out_preset,
                                       std::string* error_out = nullptr,
                                       std::vector<std::string>* skipped_types_out = nullptr);
    static bool saveFxPresetToFile(const std::string& path,
                                   const FxPresetData& preset,
                                   std::string* error_out = nullptr);
    static bool loadFxPresetFromFile(const std::string& path,
                                     FxPresetData& out_preset,
                                     std::string* error_out = nullptr,
                                     std::vector<std::string>* skipped_types_out = nullptr);

    // Built-in Starter Presets across Jazz, City Pop, Funk, and Electronica (8 chains)
    static std::vector<FxPresetData> buildStarterFxPresets();
};

}  // namespace midiseq
