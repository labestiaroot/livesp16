// HOME / TRACK SETTING Dual 4 x 4 SceneView input (PR-B1B headroom split of the PR-D2 D-04 screen): TrackGrid's
// control routing (selector, Bar1..Bar4, touches on the RACKS / TRACKS tiles and the SHIFT edit overlay). The core is
// in HomeScreen.cpp, the rendering in HomeScreenRender.cpp, the shared geometry in HomeScreenInternal.h.
#include "gui/screens/home/TrackGrid.h"

#include "gui/screens/home/HomeScreenInternal.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"

#include <algorithm>

namespace gui::screens
{
using namespace home_detail;

bool TrackGrid::handle(const hal::ControlEvent& e, UiContext&)
{
    if (host_ == nullptr)
        return false;
    auto& state = host_->state();
    const bool home = variant_ == TrackTileModel::Variant::Home;
    if (home && state.focusedScene >= 0)
    {
        globalSceneCursor_ = -1;
        state.previewRack = -1;
    }

    // PR-D2 D-11: physical Bar1..Bar4 contextual bar selection (clamped to active pattern bars).
    if (home && e.kind == Kind::Press && e.control >= hal::Control::Bar1 && e.control <= hal::Control::Bar4)
    {
        const int barIdx = static_cast<int>(e.control) - static_cast<int>(hal::Control::Bar1);
        const int maxBars = patternBarsFor(host_, state);
        if (barIdx < maxBars)
            state.shownBar = barIdx;
        return true;
    }

    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
    {
        if (home && state.focusedScene < 0)
        {
            // Global preview: UI-only cursor, zero audio commands; UiSync shows its tracks immediately
            // while queued launch is preserved (no queue while playing).
            const int eff =
                globalSceneCursor_ >= 0
                    ? globalSceneCursor_
                    : ((state.previewRack >= 0) ? state.previewRack : std::clamp(state.scene - 1, 0, kScenes - 1));
            const int next = ((eff + e.value) % kScenes + kScenes) % kScenes;
            globalSceneCursor_ = next;
            state.previewRack = next;
            return true;
        }
        if (home && state.shift)
        {
            const int cur = std::clamp(state.focusedScene, 0, kScenes - 1);
            const int next = ((cur + e.value) % kScenes + kScenes) % kScenes;
            globalSceneCursor_ = -1;
            // FrameArea applies scene.focus as the sole focusedScene / previewRack writer.
            if (! host_->command({"scene.focus", next}))
                state.previewRack = -1;
            return true;
        }
        host_->selectTrack(((state.selectedTrack - 1 + e.value) % kTracks + kTracks) % kTracks + 1);
        if (home)
            bindStripForMode();
        return true;
    }

    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        if (home)
        {
            if (state.focusedScene < 0)
            {
                const int target =
                    globalSceneCursor_ >= 0
                        ? globalSceneCursor_
                        : ((state.previewRack >= 0) ? state.previewRack : std::clamp(state.scene - 1, 0, kScenes - 1));
                globalSceneCursor_ = -1;
                if (! host_->command({"scene.focus", target}))
                    state.previewRack = -1;
                bindStripForMode();
            }
            else
            {
                host_->open(state.shift && trackMode(*host_, state.selectedTrack) == 0 ? "track.browse" : "track.menu");
            }
        }
        else
        {
            swapSelection(state.selectedTrack);
        }
        return true;
    }

    if (touch::isTouch(e) && e.value == touch::kDown)
    {
        const float tx = touch::x(e), ty = touch::y(e);
        if (! home)
        {
            for (int t = 1; t <= kTracks; ++t)
                if (contains(L::trackTile(t), tx, ty))
                {
                    swapSelection(t);
                    return true;
                }
            return false;
        }

        // Transient SHIFT Edit Overlay intercepts touches while SHIFT is held.
        if (state.shift && contains(kShiftOverlay, tx, ty))
        {
            for (int i = 0; i < kEditButtons; ++i)
            {
                if (! contains(shiftEditBtnRect(i), tx, ty))
                    continue;
                const bool isTrackCtx = state.focusedScene >= 0;
                const int activeScene = std::clamp(state.scene - 1, 0, kScenes - 1);
                const int effCursor =
                    globalSceneCursor_ >= 0 ? globalSceneCursor_ : ((state.previewRack >= 0) ? state.previewRack : -1);
                const int globalTarget = effCursor >= 0 ? std::clamp(effCursor, 0, kScenes - 1) : activeScene;
                const int targetScene = isTrackCtx ? std::clamp(state.focusedScene, 0, kScenes - 1) : globalTarget;
                const int targetTrack = std::clamp(state.selectedTrack - 1, 0, kTracks - 1);
                switch (i)
                {
                case 0:
                    if (isTrackCtx)
                    {
                        if (host_->command({"track.copy", targetScene, targetTrack, 1}))
                            host_->showToast("Track copied");
                    }
                    else if (host_->command({"scene.copy", targetScene, 0, 0}))
                    {
                        host_->showToast("Rack copied");
                    }
                    break;
                case 1:
                    if (isTrackCtx)
                        host_->command({"track.paste", targetScene, targetTrack, 1});
                    else
                        host_->command({"scene.paste", targetScene, 0, 0});
                    break;
                case 2:
                    host_->open(isTrackCtx ? "track.copyToTrack" : "scene.copyToScene");
                    break;
                case 3:
                    host_->open(isTrackCtx ? "confirm.deleteTrack" : "confirm.deleteScene");
                    break;
                case 4:
                    host_->command({"edit.undo"});
                    break;
                case 5:
                    host_->command({"edit.redo"});
                    break;
                default:
                    break;
                }
                return true;
            }
            return true;
        }

        // Tapping RACKS header returns focus to F0: FOCUS_RACKS (PRD §4.2) via the sole-owner command.
        if (contains(kRacksHeader, tx, ty))
        {
            if (state.focusedScene >= 0)
            {
                const int last = std::clamp(state.focusedScene, 0, kScenes - 1);
                globalSceneCursor_ = last;
                if (! host_->command({"scene.focus", -1, last}))
                    state.previewRack = last;
            }
            return true;
        }

        // Left 4×4 RACKS tiles
        for (int r = 1; r <= kScenes; ++r)
        {
            if (! contains(rackTileRect(r), tx, ty))
                continue;
            if (state.padMuteView != UiState::PadMuteView::None)
            {
                host_->command(
                    {state.padMuteView == UiState::PadMuteView::Solo ? "rack.toggleSolo" : "rack.toggleMute", r - 1});
                return true;
            }
            globalSceneCursor_ = -1;
            if (! host_->command({"scene.focus", r - 1}))
                state.previewRack = -1;
            bindStripForMode();
            return true;
        }

        // Right 4×4 TRACKS tiles
        for (int t = 1; t <= kTracks; ++t)
        {
            if (! contains(trackTileD2Rect(t), tx, ty))
                continue;
            if (state.padMuteView != UiState::PadMuteView::None)
            {
                host_->command(
                    {state.padMuteView == UiState::PadMuteView::Solo ? "track.toggleSolo" : "track.toggleMute", t - 1});
                return true;
            }
            const bool alreadyTracks = state.focusedScene >= 0;
            if (! alreadyTracks)
            {
                const int targetRack = globalSceneCursor_ >= 0
                                           ? std::clamp(globalSceneCursor_, 0, kScenes - 1)
                                           : ((state.previewRack >= 0) ? std::clamp(state.previewRack, 0, kScenes - 1)
                                                                       : std::clamp(state.scene - 1, 0, kScenes - 1));
                globalSceneCursor_ = -1;
                if (! host_->command({"scene.focus", targetRack}))
                    state.previewRack = -1;
                host_->selectTrack(t);
                bindStripForMode();
                return true;
            }
            if (state.selectedTrack == t)
            {
                host_->open("track.menu");
                return true;
            }
            host_->selectTrack(t);
            bindStripForMode();
            return true;
        }
    }
    return false;
}
} // namespace gui::screens
