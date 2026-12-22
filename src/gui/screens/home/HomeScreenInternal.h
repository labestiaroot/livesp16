#pragma once

// Shared internals of the HOME / TRACK SETTING Dual 4 x 4 SceneView (PR-B1B headroom split, the PR-F4 pattern of
// DeviceMatrixScreen / SceneManagerScreen): HomeScreen.cpp holds the TrackGrid core, HomeScreenRender.cpp the build
// and tile drawing, HomeScreenInput the control routing. One widget, unchanged pixels and behaviour.
//
// HOME / SceneView (PR-D2 D-04, D-11, D-18, D-19; ADR-TWL-06):
// BodyTemplate::Full (1248 × 528 lpx, y = 128..656, strict 4 lpx grid):
//   - Left 4×4 RACKS (~44%, 544 lpx): header "RACKS (N ACTIVE)", 16 Rack tiles in pad order with live mini-VUs.
//   - 16 lpx gap.
//   - Right 4×4 TRACKS (~56%, 688 lpx): header "TRACKS · Rxx <RackName>" + passive BAR x/y, 16 Track tiles in pad
//   order.
//   - Zero blue PAD FOCUS bar, zero "HOLD PAD" text, zero central EDIT rail, zero bottom 1×16 strip.
//   - Focus fade-out + 2 lpx rigid accent frame:
//       * RACKS focus (focusedScene < 0): RACKS 100% + 2 lpx accent frame, TRACKS faded 0.35 + 1 lpx neutral border.
//       * TRACKS focus (focusedScene >= 0): TRACKS 100% + 2 lpx accent frame, RACKS faded 0.60 (live VUs legible) + 1
//       lpx.
//   - SHIFT overlay bar: COPY / PASTE / DUP / DEL / UNDO / REDO shown only while SHIFT is held.
//   - Physical Bar1..Bar4 updates shownBar clamped to active pattern bars (D-11).

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/TrackTile.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
namespace home_detail
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kTracks = base::kTracks;
constexpr int kScenes = base::kScenes;
constexpr int kEditButtons = 6;

// PR-D2 D-04 exact 4 lpx Asymmetric Dual 4×4 geometry inside BodyTemplate::Full (16, 128, 1248, 528).
constexpr RectF kRacksPanel{16.0f, L::contentTop, 544.0f, L::contentH};
constexpr RectF kRacksHeader{16.0f, L::contentTop, 544.0f, 36.0f};
constexpr RectF kTracksPanel{576.0f, L::contentTop, 688.0f, L::contentH};
constexpr RectF kTracksHeader{576.0f, L::contentTop, 688.0f, 36.0f};

constexpr RectF rackTileRect(int r1) noexcept
{
    const int row = 3 - (r1 - 1) / 4;
    const int col = (r1 - 1) % 4;
    return {28.0f + 132.0f * static_cast<float>(col), 172.0f + 120.0f * static_cast<float>(row), 124.0f, 112.0f};
}

constexpr RectF trackTileD2Rect(int t1) noexcept
{
    const int row = 3 - (t1 - 1) / 4;
    const int col = (t1 - 1) % 4;
    return {588.0f + 168.0f * static_cast<float>(col), 172.0f + 120.0f * static_cast<float>(row), 160.0f, 112.0f};
}

// Transient SHIFT-only edit overlay bar at the bottom of the body (y = 600..656, 4 lpx aligned, h = 48 >= 44 tap).
constexpr RectF kShiftOverlay{16.0f, 600.0f, 1248.0f, 56.0f};
constexpr RectF kShiftBadge{24.0f, 608.0f, 112.0f, 40.0f};
constexpr RectF shiftEditBtnRect(int i) noexcept
{
    return {148.0f + 184.0f * static_cast<float>(i), 604.0f, 176.0f, 48.0f};
}

constexpr bool checkRect(const RectF& r) noexcept
{
    return L::onGrid(r) && L::insideTemplate(BodyTemplate::Full, r);
}

constexpr bool checkSceneD2Layout() noexcept
{
    if (! checkRect(kRacksPanel) || ! checkRect(kRacksHeader) || ! checkRect(kTracksPanel) ||
        ! checkRect(kTracksHeader) || ! checkRect(kShiftOverlay) || ! checkRect(kShiftBadge))
        return false;
    for (int r = 1; r <= kScenes; ++r)
        if (! checkRect(rackTileRect(r)))
            return false;
    for (int t = 1; t <= kTracks; ++t)
        if (! checkRect(trackTileD2Rect(t)))
            return false;
    for (int i = 0; i < kEditButtons; ++i)
        if (! checkRect(shiftEditBtnRect(i)))
            return false;
    return true;
}
static_assert(checkSceneD2Layout(), "PR-D2 D-04 SceneView rects must lie on 4 lpx grid inside BodyTemplate::Full");

constexpr StripSpec kHomeStrip{
    "TRACK {track}",
    {"track.volume", "track.pan", "playback.pitch", "playback.stretch", "playback.loop", "track.triggerMode"}};
constexpr StripSpec kHomeThruStrip{"TRACK {track}", {"track.volume", "track.pan", "", "", "", "track.triggerMode"}};
constexpr StripSpec kHomeMidiStrip{
    "TRACK {track}", {"midi.note", "midi.velocity", "midi.length", "midi.note2", "midi.note3", "midi.note4"}};
constexpr StripSpec kHomeAs1Strip{"TRACK {track}", {"midi.note", "midi.velocity", "midi.length", "", "", ""}};

constexpr std::string_view kNumbers[] = {"#01", "#02", "#03", "#04", "#05", "#06", "#07", "#08",
                                         "#09", "#10", "#11", "#12", "#13", "#14", "#15", "#16"};
static_assert(std::size(kNumbers) == kTracks);

constexpr std::array<std::string_view, kEditButtons> kShiftEditLabels{"COPY", "PASTE", "DUP", "DEL", "UNDO", "REDO"};

// Bars of the active pattern (D-11: physical Bar1..Bar4 clamped to it).
int patternBarsFor(ScreenHost* host, const UiState& state) noexcept;
int countActiveRacks(const UiState& state, const EngineFeeds* feeds) noexcept;

// The SceneView tiles (HomeScreenRender.cpp).
void drawRackTileD2(DrawList& dl, const UiContext& ctx, int r1, const UiState& state, const EngineFeeds* feeds,
                    int globalSceneCursor, double breathStartMs, float blockOpacity, bool racksFocused);
void drawTrackTileD2(DrawList& dl, const UiContext& ctx, int t1, const TrackTileModel& m, float blockOpacity,
                     bool tracksFocused);
void drawShiftEditOverlay(DrawList& dl, const UiContext& ctx, const UiState& state, int globalSceneCursor);
} // namespace home_detail
} // namespace gui::screens
