// HOME / TRACK SETTING Dual 4 x 4 SceneView core (PR-B1B headroom split of the PR-D2 D-04 screen): the TrackGrid
// lifecycle, its tile model and strip binding. The build and tile drawing are in HomeScreenRender.cpp, the control
// routing in HomeScreenInput.cpp, and the shared geometry in HomeScreenInternal.h (which carries the screen's design
// notes). Behaviour and pixels are unchanged by the split.
#include "gui/screens/home/TrackGrid.h"

#include "gui/screens/home/HomeScreenInternal.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "viewmodel/TransportView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
using namespace home_detail;

TrackGrid::TrackGrid(const BodyArgs& a, TrackTileModel::Variant v) noexcept : host_(a.host), variant_(v)
{
    sceneBreathMs_.fill(-1e9);
}

RectF TrackGrid::bounds() const noexcept
{
    return variant_ == TrackTileModel::Variant::Home ? RectF {16.0f, L::contentTop, 1248.0f, L::contentH}
                                                     : RectF {16.0f, L::contentTop, 1144.0f, L::contentH};
}

TrackTileModel TrackGrid::model(int t, const UiContext& ctx) const noexcept
{
    TrackTileModel m;
    m.track = t;
    m.variant = variant_;
    if (host_ == nullptr)
        return m;
    const auto& state = host_->state();
    const auto& s = state.tracks[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
    const auto& feeds = host_->feeds();
    m.summary = &s;
    m.selected = t == state.selectedTrack;
    m.focused = m.selected && ctx.focus.focused < 0;
    const double since = ctx.nowMs - std::max(s.lastHitMs, feeds.lastHitMs(t));
    if (since >= 0.0 && since < tk::motionPadFlashMs)
        m.flash = static_cast<float>(1.0 - since / tk::motionPadFlashMs);
    m.levelDb = feeds.live() ? std::max(feeds.track(t).db[0], feeds.track(t).db[1]) : s.levelDb;
    m.loading = s.loading;
    m.colour = padColour(*host_, t);
    if (variant_ == TrackTileModel::Variant::Setting)
    {
        auto& vel = vel_[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        auto& choke = choke_[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        char vb[24], cbuf[24];
        const auto v = trackLabel(*host_, "env.velocitySensitive", t, vb, sizeof vb);
        const auto c = trackLabel(*host_, "track.choke", t, cbuf, sizeof cbuf);
        std::snprintf(vel, sizeof vel, "VEL %.*s", static_cast<int>(v.size()), v.data());
        std::snprintf(choke, sizeof choke, "CHOKE %.*s", c.empty() ? 2 : static_cast<int>(c.size()),
                      c.empty() ? "--" : c.data());
        m.velBadge = vel;
        m.chokeBadge = choke;
        m.colourBadge = kNumbers[static_cast<std::size_t>((m.colour - 1) & (kTracks - 1))];
    }
    return m;
}

void TrackGrid::bindStripForMode() const
{
    if (host_ == nullptr || variant_ != TrackTileModel::Variant::Home)
        return;
    const int track = host_->state().selectedTrack;
    const int mode = std::clamp(trackMode(*host_, track), 0, 4);
    if (mode == boundMode_ && track == boundTrack_)
        return;
    boundMode_ = mode;
    boundTrack_ = track;
    constexpr const StripSpec* kByMode[] = {nullptr, &kHomeMidiStrip, &kHomeThruStrip, &kHomeAs1Strip, nullptr};
    host_->bindStrip(kByMode[mode]); // SAMPLE, MIDI, THRU, AS-1, PLUGIN
}

bool TrackGrid::dirty(double nowMs) const
{
    if (host_ == nullptr)
        return false;
    const auto& state = host_->state();
    const auto& feeds = host_->feeds();
    for (int t = 1; t <= kTracks; ++t)
    {
        const auto& s = state.tracks[static_cast<std::size_t>(t - 1)];
        if (nowMs - std::max(s.lastHitMs, feeds.lastHitMs(t)) < tk::motionPadFlashMs + 20)
            return true;
        if (feeds.track(t).db[0] > -120.0f || feeds.track(t).db[1] > -120.0f || s.loading >= 0.0f)
            return true;
    }
    if (variant_ == TrackTileModel::Variant::Home)
    {
        if (globalSceneCursor_ != drawnGlobalSceneCursor_ || state.previewRack != drawnPreviewRack_ ||
            state.focusedScene != drawnFocusedScene_ || state.shownBar != drawnShownBar_ ||
            state.shift != drawnShift_ || state.sceneTriggeredMask != 0)
            return true;
        for (int s = 0; s < kScenes; ++s)
        {
            const auto si = static_cast<std::size_t>(s);
            if (nowMs - sceneBreathMs_[si] < tk::motionPadFlashMs + 20)
                return true;
            if (state.racks[si].mute)
                continue;
            const float rackDb = feeds.live() ? std::max(feeds.rack(s + 1).db[0], feeds.rack(s + 1).db[1])
                                              : state.racks[si].levelDb;
            if (rackDb > -120.0f)
                return true;
        }
    }
    return false;
}

void TrackGrid::swapSelection(int picked)
{
    // Track exchange was intentionally retired in favour of the HOME SHIFT edit overlay (copy/paste/dup/del);
    // selecting a tile in TRACK SETTING simply focuses that track for strip editing.
    (void) sourceScene_;
    (void) sourceTrack_;
    host_->selectTrack(picked);
}

std::unique_ptr<Widget> makeTrackTileGrid(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<TrackGrid>(a, s.id == "trackSetting" ? TrackTileModel::Variant::Setting
                                                                 : TrackTileModel::Variant::Home);
}

void registerHome(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TrackTile", &makeTrackTileGrid);
    screens.add(ScreenSpec {.id = "home",
                            .title = "HOME",
                            .parent = {},
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "TrackTile",
                            .strip = kHomeStrip,
                            .meter = {}});
}
} // namespace gui::screens
