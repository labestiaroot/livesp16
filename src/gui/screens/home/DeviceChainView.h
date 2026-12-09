#pragma once

#include "base/Limits.h"
#include "gui/core/UiState.h"

#include <array>
#include <cstdint>
#include <string_view>
#include <type_traits>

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

// Zero-allocation POD view ("device.matrix") for the PR-D2 D-06 BUSES 4-tab matrix (Tracks, Racks 1-16, Global Buses, Outputs).
struct DeviceMatrixSlot
{
    FixedText<24> effect {};
    FixedText<24> name {};
    bool occupied = false;
    bool bypass = false;
    bool available = true;
    bool isPlugin = false;
};

struct DeviceMatrixAfs
{
    bool active = false;
    std::uint8_t targetKind = 0; // 0 = Master, 1 = Rack, 2 = Track (model::AfsTargetKind)
    int rack = 0;                // 0..15
    int track = -1;              // -1 = Master/Rack, 0..15 = Track
    bool postFx = true;
};

struct DeviceMatrixOutputRow
{
    FixedText<24> name {};
    std::uint8_t output = 0; // model::OutputAssign (0..12)
    bool hasContent = false;
    bool isThru = false;
    bool thruBypass = false;
};

struct DeviceMatrixView
{
    int selectedRack = 0;                        // 0..15 (Rack shown in Tracks & Outputs-Track tabs)
    int activeChains = 0;                        // 0..64 active Track FX chains across project
    int maxChains = base::kMaxActiveTrackChains; // 64
    int totalActiveDevices = 0;                  // active non-bypassed FX devices project-wide
    std::array<std::array<DeviceMatrixSlot, base::kTrackChainMax>, base::kTracks> tracks {}; // 16 x 6
    std::array<std::array<DeviceMatrixSlot, base::kRackChainMax>, base::kRacks> racks {};    // 16 x 4
    std::array<DeviceMatrixSlot, base::kSendChainMax> sendA {};                              // 4
    std::array<DeviceMatrixSlot, base::kSendChainMax> sendB {};                              // 4
    std::array<DeviceMatrixSlot, base::kMasterChainMax> master {};                           // 6
    DeviceMatrixAfs afs {};
    // Tab 4 (O1 Outputs) 1-tap patchbay snapshot:
    std::uint8_t assignMode = 0;      // 0 = M+6CH, 1 = 8CH (model::AssignMode)
    std::uint8_t headphoneSource = 0; // 0..12
    std::uint8_t fxMode = 0;          // 0 = Both, 1 = Send, 2 = Master (model::FxMode)
    std::array<DeviceMatrixOutputRow, base::kTracks> trackOutputs {};
    std::array<DeviceMatrixOutputRow, base::kRacks> rackOutputs {};
    // Currently targeted matrix slot (for fx.select / device.fx handoff):
    DeviceScope targetScope = DeviceScope::Track;
    int targetRack = 0;
    int targetBus = 0;
    int targetUnit = 0;
    std::uint32_t changes = 0;
};
static_assert(std::is_trivially_copyable_v<DeviceMatrixView>);
} // namespace gui::screens
