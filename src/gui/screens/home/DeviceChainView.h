#pragma once

#include "base/Limits.h"
#include "gui/core/UiState.h"
#include "viewmodel/DeviceMatrixView.h"

#include <array>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace gui::screens
{
using viewmodel::DeviceScope;
using viewmodel::DeviceMatrixSlot;
using viewmodel::DeviceMatrixAfs;
using viewmodel::DeviceMatrixOutputRow;
using viewmodel::DeviceMatrixView;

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
