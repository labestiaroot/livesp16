// Pure header-only helpers for MixerScreen (fader dB mapping, armed-mute view/overlay, mute/solo counters, overlay).
#pragma once

#include "base/Limits.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/render/DrawList.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/mixer/GainDb.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"
#include "viewmodel/FeedsView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <utility>

namespace gui::screens
{
inline constexpr std::array<std::string_view, 3> kMixerBusFooters{{"SND A", "SND B", "MST"}};

inline int volumeIndexAtYInRange(float y, float top, float bottom) noexcept
{
    if (! std::isfinite(y) || ! std::isfinite(top) || ! std::isfinite(bottom) || bottom <= top)
        return 0;
    const float cy = std::clamp(y, top, bottom);
    int best = 0;
    float bestDist = 1e9f;
    for (int i = 0; i <= 127; ++i)
    {
        const float my = gui::meterY(volumeDb(static_cast<float>(i)), top, bottom, ChannelStrip::kMeterTopDb);
        const float d = std::fabs(my - cy);
        if (d < bestDist)
        {
            bestDist = d;
            best = i;
        }
    }
    return std::clamp(best, 0, 127);
}

inline float volToNorm(int vol, float top, float bottom) noexcept
{
    const float span = std::max(1.0f, bottom - top);
    const float my =
        gui::meterY(volumeDb(static_cast<float>(std::clamp(vol, 0, 127))), top, bottom, ChannelStrip::kMeterTopDb);
    return std::clamp((bottom - my) / span, 0.0f, 1.0f);
}

inline int normToVol(float norm01, float top, float bottom) noexcept
{
    const float y = bottom - std::clamp(norm01, 0.0f, 1.0f) * std::max(1.0f, bottom - top);
    return volumeIndexAtYInRange(y, top, bottom);
}

struct ArmMuteState
{
    bool mode = false;
    std::uint16_t racks = 0;
    std::uint16_t tracks = 0;
};

inline ArmMuteState readArmMuteState(ScreenHost* host) noexcept
{
    if (host == nullptr)
        return {};
    if (const auto* mv = host->viewAs<MixerView>("mixer"); mv != nullptr)
        return {mv->armMuteMode, mv->armedRackMuteMask, mv->armedTrackMuteMask};
    const auto& st = host->state();
    return {st.armMuteMode, st.armedRackMuteMask,
            st.armedTrackMuteMask[static_cast<std::size_t>(st.activeScene() & (base::kRacks - 1))]};
}

inline void drawArmedChannelOverlay(DrawList& dl, const UiContext& ctx, RectF sr, float pulse, float rad)
{
    dl.stroke(sr, theme::withOpacity(ctx.palette.warn, pulse), 2.5f, rad);
    const RectF armBadge{sr.x + 4.0f, sr.y + 62.0f, sr.w - 8.0f, 18.0f};
    dl.fill(armBadge, ctx.palette.warn, rad);
    dl.text(armBadge.x + armBadge.w * 0.5f, armBadge.y + 10.0f, Align::Centre, TextStyleId::Caption,
            ctx.palette.onAccent, "ARM");
}

struct MuteSoloCounts
{
    int mutes = 0, solos = 0;
};

inline MuteSoloCounts countActiveMuteSolo(ScreenHost* host) noexcept
{
    MuteSoloCounts c{};
    if (host == nullptr)
        return c;
    const auto& st = host->state();
    const bool hasMuteParam = host->values().spec("track.mute") != nullptr;
    const bool hasSoloParam = host->values().spec("track.solo") != nullptr;
    for (int t = 1; t <= base::kTracks; ++t)
    {
        const auto& ts = st.tracks[static_cast<std::size_t>(t - 1)];
        if (hasMuteParam ? trackFlag(*host, "track.mute", t) : ts.muted)
            ++c.mutes;
        if (hasSoloParam ? trackFlag(*host, "track.solo", t) : ts.soloed)
            ++c.solos;
    }
    for (int r = 0; r < base::kRackBuses; ++r)
    {
        const auto& rb = st.racks[static_cast<std::size_t>(r)];
        if (rb.mute)
            ++c.mutes;
        if (rb.solo)
            ++c.solos;
    }
    return c;
}

inline std::string_view mixerBusKey(int busId1Based) noexcept
{
    return busId1Based == 1   ? std::string_view("project.sendVolume")
           : busId1Based == 2 ? std::string_view("project.sendBVolume")
                              : std::string_view("project.masterVolume");
}

struct SendHintState
{
    std::uint32_t lastKey = 0; // packed (bus, reason, rack) — 0 = none/cleared
    double lastMs = -1e9;
    void reset() noexcept
    {
        lastKey = 0;
        lastMs = -1e9;
    }
};

inline bool maybeShowSendHint(ScreenHost* host, bool rackLayer, int rack0, int track0, int bus0, bool preFader,
                              float sendValue, double nowMs, SendHintState& state)
{
    if (host == nullptr)
        return false;
    if (! std::isfinite(sendValue) || sendValue <= 0.0f)
    {
        state.reset();
        return false;
    }
    const auto* mv = host->viewAs<MixerView>("mixer");
    if (mv == nullptr)
    {
        state.reset();
        return false;
    }
    const int bus = bus0 & 1;
    const int rack = rack0 & (base::kRacks - 1);
    const int track = track0 & (base::kTracks - 1);
    const char busLetter = bus == 0 ? 'A' : 'B';

    int reason = 0;
    char msg[64]{};
    if (mv->rackMuted[static_cast<std::size_t>(rack)])
    {
        reason = 1;
        std::snprintf(msg, sizeof msg, "Send muted: Rack R%02d is muted", rack + 1);
    }
    else if (mv->sendReturnZero[static_cast<std::size_t>(bus)])
    {
        reason = 2;
        std::snprintf(msg, sizeof msg, "Send %c return is 0", busLetter);
    }
    else if (mv->sendChainEmpty[static_cast<std::size_t>(bus)])
    {
        reason = 3;
        std::snprintf(msg, sizeof msg, "No FX loaded on Send %c", busLetter);
    }
    else
    {
        const bool volZero = rackLayer ? mv->rackVolZero[static_cast<std::size_t>(rack)]
                                       : mv->trackVolZero[static_cast<std::size_t>(track)];
        if (! preFader && volZero)
        {
            reason = 4;
            std::snprintf(msg, sizeof msg, "Send %c is Post-fader (Vol is 0)", busLetter);
        }
    }

    if (reason == 0)
    {
        state.reset();
        return false;
    }

    const std::uint32_t key = (static_cast<std::uint32_t>(bus + 1) << 16) | (static_cast<std::uint32_t>(reason) << 8) |
                              static_cast<std::uint32_t>(rack + 1);
    if (state.lastKey == key)
        return false; // throttled: max 1x per screen open / per (bus, reason) change
    state.lastKey = key;
    state.lastMs = nowMs;

    ToastRequest tr{};
    tr.text = msg;
    tr.hasGlyph = true;
    tr.glyph = glyph::Kind::Caution;
    tr.durationMs = 3000.0;
    host->showToast(std::move(tr));
    return true;
}

inline void applyTrackModTicks(ChannelStripModel& m, const viewmodel::FocusedModSnapshot* mod, int rack0,
                               int track0) noexcept
{
    if (mod == nullptr || mod->valid == 0 || static_cast<int>(mod->rack) != rack0 ||
        static_cast<int>(mod->track) != track0)
        return;
    if (mod->trackActive(viewmodel::ModTickSlot::Level))
    {
        m.hasLevelMod = true;
        m.levelMod01 = mod->trackValue(viewmodel::ModTickSlot::Level);
    }
    if (mod->trackActive(viewmodel::ModTickSlot::Pan))
    {
        m.hasPanMod = true;
        m.panMod01 = mod->trackValue(viewmodel::ModTickSlot::Pan);
    }
    if (mod->trackActive(viewmodel::ModTickSlot::SendA))
    {
        m.hasSendAMod = true;
        m.sendAMod01 = mod->trackValue(viewmodel::ModTickSlot::SendA);
    }
    if (mod->trackActive(viewmodel::ModTickSlot::SendB))
    {
        m.hasSendBMod = true;
        m.sendBMod01 = mod->trackValue(viewmodel::ModTickSlot::SendB);
    }
}

inline void applyRackModTicks(ChannelStripModel& m, const viewmodel::FocusedModSnapshot* mod, int rack0) noexcept
{
    if (mod == nullptr || mod->valid == 0 || static_cast<int>(mod->rack) != rack0)
        return;
    if (mod->rackActive(viewmodel::RackModTickSlot::Volume))
    {
        m.hasLevelMod = true;
        m.levelMod01 = mod->rackValue(viewmodel::RackModTickSlot::Volume);
    }
    if (mod->rackActive(viewmodel::RackModTickSlot::Pan))
    {
        m.hasPanMod = true;
        m.panMod01 = mod->rackValue(viewmodel::RackModTickSlot::Pan);
    }
    if (mod->rackActive(viewmodel::RackModTickSlot::SendA))
    {
        m.hasSendAMod = true;
        m.sendAMod01 = mod->rackValue(viewmodel::RackModTickSlot::SendA);
    }
    if (mod->rackActive(viewmodel::RackModTickSlot::SendB))
    {
        m.hasSendBMod = true;
        m.sendBMod01 = mod->rackValue(viewmodel::RackModTickSlot::SendB);
    }
}

inline void snapshotFocusedMod(ScreenHost* host, bool& hasMod, viewmodel::FocusedModSnapshot& out) noexcept
{
    const auto* mod =
        host != nullptr ? host->viewAs<viewmodel::FocusedModSnapshot>(viewmodel::kFocusedModView) : nullptr;
    hasMod = mod != nullptr;
    out = mod != nullptr ? *mod : viewmodel::FocusedModSnapshot{};
}

inline bool focusedModChanged(bool hasPrev, const viewmodel::FocusedModSnapshot& prev,
                              const viewmodel::FocusedModSnapshot* cur) noexcept
{
    if ((cur != nullptr) != hasPrev)
        return true;
    if (cur == nullptr)
        return false;
    if (cur->valid != prev.valid)
        return true;
    if (cur->valid == 0)
        return false;
    if (cur->rack != prev.rack || cur->track != prev.track || cur->rackMask != prev.rackMask ||
        cur->trackMask != prev.trackMask)
        return true;
    static constexpr std::array<viewmodel::RackModTickSlot, 4> kRackSlots = {
        viewmodel::RackModTickSlot::Volume, viewmodel::RackModTickSlot::Pan, viewmodel::RackModTickSlot::SendA,
        viewmodel::RackModTickSlot::SendB};
    for (const auto rs : kRackSlots)
        if (cur->rackActive(rs) && std::fabs(cur->rackValue(rs) - prev.rackValue(rs)) > 1e-4f)
            return true;
    static constexpr std::array<viewmodel::ModTickSlot, 4> kTrackSlots = {
        viewmodel::ModTickSlot::Level, viewmodel::ModTickSlot::Pan, viewmodel::ModTickSlot::SendA,
        viewmodel::ModTickSlot::SendB};
    for (const auto ts : kTrackSlots)
        if (cur->trackActive(ts) && std::fabs(cur->trackValue(ts) - prev.trackValue(ts)) > 1e-4f)
            return true;
    return false;
}
} // namespace gui::screens
