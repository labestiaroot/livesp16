#pragma once

#include "core/model/Extras.h"

#include <array>
#include <string>

namespace core::model
{
struct PluginTrack // A hosted CLAP / LV2 / Tier-S plugin instance on a track or in an FX slot
{
    std::string path{};        // relative to <data>/Plugins/ (e.g. "Anvil.clap"), or resolved bundle path
    std::string pluginId{};    // CLAP plugin descriptor id (e.g. "com.hdslave.anvil")
    std::string name{};        // cached display name (e.g. "Anvil")
    std::string presetKey{};   // last selected preset key / name
    std::string stateBase64{}; // base64 CLAP/LV2 state, or tagged parameter values
    bool bypass = false;
    std::string backend = "clap"; // "clap" | "lv2" | "tier_s"
    std::string uri;              // LV2 plugin URI or Tier-S identifier
    std::string cpuTier = "S";    // "S" | "A" | "B"
    bool allowInRack64 = true;
    int sidechainSourceTrack = -1;
    std::array<std::string, 3> midiFxIds{};
    Extras extras{};
    friend bool operator==(const PluginTrack&, const PluginTrack&) = default;
};
} // namespace core::model
