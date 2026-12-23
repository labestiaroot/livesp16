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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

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
} // namespace gui::screens
