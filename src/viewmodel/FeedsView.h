// Pure audio -> UI snapshot structs shared between app and gui (zero gui/app dependencies).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace viewmodel
{
inline constexpr std::string_view kSystemInfoView = "system.info";

struct SystemInfoTelemetry
{
    std::uint16_t activeVoices = 0;
    std::uint16_t maxVoices = static_cast<std::uint16_t>(base::kGlobalVoices);
    std::uint16_t activeChains = 0;
    std::uint16_t maxChains = static_cast<std::uint16_t>(base::kMaxActiveTrackChains);
    float dspLoadPct = 0.0f;
    std::uint64_t internalFreeBytes = 0;
    std::uint64_t internalTotalBytes = 0;
    std::uint64_t usbFreeBytes = 0;
    std::uint64_t usbTotalBytes = 0;
    bool usbMounted = false;
    std::uint64_t ramFreeBytes = 0;
    std::uint64_t ramTotalBytes = 0;
};
static_assert(std::is_trivially_copyable_v<SystemInfoTelemetry>);

struct MeterSnapshot
{
    std::array<std::array<float, 2>, base::kTracks> trackPeak {}; // linear
    std::array<float, 2> masterPeak {}, sendPeak {}, sendBPeak {}, headphonePeak {};
    std::array<std::array<float, 2>, base::kRacks> rackPeak {}; // linear
    std::array<float, base::kRacks> rackGrDb {};
};

struct PlayheadSnapshot
{
    std::array<float, base::kTracks> trackPosition {}; // 0–1, negative = idle
    PlayheadSnapshot() noexcept { trackPosition.fill(-1.0f); }
};
} // namespace viewmodel
