#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
enum class DeviceScope : std::uint8_t
{
    Master = 0,
    Scene = 1,
    Track = 2,
    SendA = 3,
    SendB = 4
};

struct DeviceSlotSummary
{
    std::string_view effect {};
    std::string_view name {};
    bool bypass = false;
    bool available = true;
    int pageCount = 1;
    std::array<std::string_view, base::kKnobs> page1 {};
    std::array<std::string_view, base::kKnobs> page2 {};
};

struct DeviceChainScopeView
{
    int capacity = base::kTrackChainMax; // 6 for Master/Track, 4 for Scene/Rack
    std::array<DeviceSlotSummary, base::kTrackChainMax> slots {};
};

struct DeviceChainView
{
    std::array<DeviceChainScopeView, 3> scopes {}; // 0 = Master, 1 = Scene (Rack), 2 = Track
    DeviceChainScopeView sendA {};                 // Send A (160..163)
    DeviceChainScopeView sendB {};                 // Send B (164..167)
    std::uint32_t changes = 0;
};
} // namespace gui::screens
