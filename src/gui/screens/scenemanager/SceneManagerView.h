// What the SCENE MANAGER shows of the project that is not a parameter value (v1 read the model directly): per scene
// its name and content, per pattern its length, content and trigger steps (the SEQ. overview, the TRACK tab's
// content marks), and the switch the engine has queued. The domain keeps it current; the "sceneManager" view. Null or
// a short `scenes`: empty default scenes (16-step patterns, no content). Scene colour and scene BPM are the scene.colour
// / scene.bpm parameters (scene scope).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

namespace gui::screens
{
struct ScenePattern
{
    int length = 16;      // steps
    bool hasContent = false;
    std::array<std::uint64_t, base::kTracks> triggers {}; // bit s: step s of the track has a trigger (steps 0–63)
};
struct SceneSlot
{
    std::string_view name;
    bool hasContent = false;
    std::array<ScenePattern, base::kPatterns> patterns {};
};
struct SceneManagerView
{
    std::span<const SceneSlot> scenes {};
    int pendingScene = -1, pendingPattern = -1; // the switch the engine has queued (0-based), -1 none
    bool queueHandled = false;                  // a commit while playing is queued by the engine (else applied now)
    std::uint32_t revision = 0;                 // bumped on every model change (the SEQ. overview cache)
    // SCENE NAME (text, which a UiCommand cannot carry): renames scene `scene0`, one undo step.
    std::function<void(int scene0, std::string_view name)> setName;
};
} // namespace gui::screens
