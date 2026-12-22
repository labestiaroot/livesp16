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
using viewmodel::DeviceMatrixAfs;
using viewmodel::DeviceMatrixOutputRow;
using viewmodel::DeviceMatrixSlot;
using viewmodel::DeviceMatrixView;
using viewmodel::DeviceScope;

struct DeviceSlotSummary
{
    std::string_view effect{};
    std::string_view name{};
    bool bypass = false;
    bool available = true;
    int pageCount = 1;
    std::array<std::string_view, base::kKnobs> page1{};
    std::array<std::string_view, base::kKnobs> page2{};
    std::string_view icon{};
    bool sidechain = false;
};

struct DeviceChainScopeView
{
    static_assert(base::kTrackChainMax >= base::kRackChainMax && base::kTrackChainMax >= base::kSendChainMax &&
                      base::kTrackChainMax >= base::kMasterChainMax,
                  "DeviceChainScopeView::slots must cover all chain capacities");
    int capacity = base::kTrackChainMax; // 3 for Master/Track/Rack, 2 for Send A/B
    std::array<DeviceSlotSummary, base::kTrackChainMax> slots{};
};

struct DeviceChainView
{
    std::array<DeviceChainScopeView, 3> scopes{}; // 0 = Master, 1 = Scene (Rack), 2 = Track
    DeviceChainScopeView sendA{};                 // Send A (96..97)
    DeviceChainScopeView sendB{};                 // Send B (98..99)
    std::uint32_t changes = 0;
};
} // namespace gui::screens
