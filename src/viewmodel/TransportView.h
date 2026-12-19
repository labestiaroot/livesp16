// Pure transport BPM and Global Rack cursor projection structs shared between app and gui (zero gui/app dependencies).
#pragma once

#include "base/Limits.h"

#include <cstdint>
#include <string_view>

namespace viewmodel
{
// Single-source-of-truth display BPM projection (reconciles project tempo, engine feed BPM, and external sync BPM).
struct TransportBpmView
{
    double effectiveBpm = 120.0;
    std::string_view syncBadge {};
    bool syncLost = false;
};

// Single-source-of-truth Global Rack cursor projection (reconciles focusedScene, Global previewRack, and playingScene).
struct RackCursorView
{
    int focusedScene = -1; // -1 = Global Rack View, 0..15 = focused rack
    int previewRack = -1;  // -1 = none, 0..15 = Global Selector preview cursor
    int playingScene = 0;  // 0..15 = currently playing scene

    bool isFocused() const noexcept { return focusedScene >= 0 && focusedScene < base::kScenes; }

    int effectiveRack() const noexcept
    {
        if (focusedScene >= 0 && focusedScene < base::kScenes)
            return focusedScene;
        if (previewRack >= 0 && previewRack < base::kScenes)
            return previewRack;
        return playingScene & (base::kScenes - 1);
    }
};

// Projects the canonical display BPM, sync badge, and sync-lost state from project tempo + engine feed fields.
TransportBpmView projectTransportBpm(double projectTempo, float feedBpm, int syncSource, float syncBpm,
                                     bool syncLost) noexcept;
} // namespace viewmodel
