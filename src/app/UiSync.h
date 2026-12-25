// The GUI's view state from the document and the engine (plan §12.2; v1 ModelParamAccess fillTrackSummaries and the
// shell's pollFeeds): once per frame, before Shell::frame, the track summaries of the current scene (type badge, name,
// stretch badge, loop glyph, mute / solo, a THRU track's missing SOURCE), the context bar's BPM / SCENE / PATTERN /
// position, the playing flag, the master fader, and the engine's meter / playhead snapshots for the shell's
// EngineFeeds.
//
// The summaries' names point into the project's strings: valid until the next fill (the same UI-thread iteration).
// Message thread only, no allocation.
#pragma once

#include "base/Limits.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "viewmodel/FeedsView.h"

#include <array>
#include <cstdint>

namespace model
{
struct Project;
}

namespace gui
{
struct UiState;
class EngineFeeds;
namespace popups
{
struct InputSourcesView;
}
} // namespace gui

namespace app
{
struct UiSyncCache
{
    std::uint64_t projectRevision = 0;
    int scene = -1;
    const gui::popups::InputSourcesView* inputs = nullptr;
    std::uint64_t inputsRevision = 0; // InputSourcesView::revision: content key, not the pointer
    std::array<bool, base::kScenes> sceneHasContent{};
    bool valid = false;
};

// The UI state of the project (the engine's feed may be null: no engine, e.g. a GUI test or no audio device). `inputs`:
// the audio inputs the running devices deliver (view "audio.inputs"); a THRU track whose SOURCE they lack is marked
// missing (the HOME tile's ⚠, UID-504). Null: unknown, nothing is marked.
void fillUiState(gui::UiState& st, const model::Project& p, const engine::UiFeed* feed,
                 const gui::popups::InputSourcesView* inputs = nullptr, UiSyncCache* cache = nullptr,
                 std::uint64_t projectRevision = 0, bool dirty = false,
                 const engine::PatternFxMapFeed* mapFeed = nullptr) noexcept;
void fillUiState(gui::UiState& st, const model::Project& p, const engine::UiFeed* feed,
                 const gui::popups::InputSourcesView* inputs, UiSyncCache* cache, std::uint64_t projectRevision,
                 const edit::CommandBus& bus, const engine::PatternFxMapFeed* mapFeed = nullptr) noexcept;
void fillUiState(gui::UiState& st, const model::Project& p, const engine::UiFeed* feed,
                 const gui::popups::InputSourcesView* inputs, UiSyncCache* cache, std::uint64_t projectRevision,
                 const edit::CommandBus* bus, const engine::PatternFxMapFeed* mapFeed = nullptr) noexcept;
// Engine -> viewmodel snapshot copy for live modulation ticks (PR-B7B).
viewmodel::FocusedModSnapshot toFocusedModSnapshot(const engine::mod::FocusedModFeed& src) noexcept;
// The engine's feed into the shell's EngineFeeds (meters, play positions) and optional focused modulation snapshot.
void supplyFeeds(gui::EngineFeeds& feeds, const engine::UiFeed& feed,
                 viewmodel::FocusedModSnapshot* focusedMod = nullptr) noexcept;

// Single shared step-follow helper: the heard step position (4 steps per quarter) for the current pattern pass.
double heardPatternStep(double heardPpq, double patternStartPpq, double ppq) noexcept;
} // namespace app
