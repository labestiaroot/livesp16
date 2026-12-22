#pragma once

#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "params/Ids.h"

#include <string_view>

namespace gui::shell_detail
{
// Fixed-area targets (PR-D2 D-03): [MIXER], [BUSES], [SONG], [UTILITY].
inline const std::string_view kDeviceMatrix = params::routeName(params::RouteId::DeviceMatrix);
inline constexpr std::string_view kDeviceFx = "device.fx";
inline const std::string_view kProject = params::routeName(params::RouteId::Project);
inline const std::string_view kArranger = params::routeName(params::RouteId::Arranger);
inline const std::string_view kBpmQuantize = params::routeName(params::RouteId::BpmQuantize);
inline constexpr std::string_view kTrackType = "track.type";
inline const std::string_view kUtility = params::routeName(params::RouteId::Utility);
inline const std::string_view kMixer = params::routeName(params::RouteId::Mixer);
inline constexpr std::string_view kTrackSetting = "trackSetting";

inline constexpr int kMaxPopupDepth = 2;       // UID-914 (a Message may stack above, errors only)
inline constexpr double kDspIntervalMs = 1000; // DSP USAGE: one readout per second, the average load over it

inline bool stripHasColumns(const StripSpec& strip) noexcept
{
    for (const auto& col : strip.columns)
        if (! col.empty())
            return true;
    return false;
}

inline bool idleSleepActive(const UiState& state) noexcept
{
    return (state.busSleepMask & 1u) != 0 ||
           (state.activeRacksMask != 0 && (state.sleepingRacksMask & state.activeRacksMask) == state.activeRacksMask);
}

// UI-102, UI-403: the screen an extension jump key opens; SHIFT gives the neighbouring fixed-area screen that has no
// key of its own (SHIFT + ext.mixer = ARRANGER, SHIFT + ext.utility = TRACK SETTING). Empty = not a jump key.
inline std::string_view jumpTarget(hal::Control c, bool shift) noexcept
{
    switch (c)
    {
    case hal::Control::ExtMixer:
        return shift ? kArranger : kMixer;
    case hal::Control::ExtUtility:
        return shift ? kTrackSetting : kUtility;
    case hal::Control::ExtProject:
        return kProject;
    default:
        return {};
    }
}

inline const ScreenRegistry& required(const ScreenRegistry* r)
{
    static const ScreenRegistry empty{};
    return r != nullptr ? *r : empty;
}

inline const BodyRegistry& required(const BodyRegistry* r)
{
    static const BodyRegistry empty{};
    return r != nullptr ? *r : empty;
}
} // namespace gui::shell_detail
