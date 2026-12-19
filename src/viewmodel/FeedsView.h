// Pure audio -> UI snapshot structs shared between app and gui (zero gui/app dependencies).
#pragma once

#include "base/Limits.h"

#include <array>

namespace viewmodel
{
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
