#pragma once

#include "base/Limits.h"
#include "viewmodel/UiStateView.h"

#include <array>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace viewmodel
{
enum class DeviceScope : std::uint8_t
{
    Master = 0,
    Scene = 1,
    Track = 2,
    SendA = 3,
    SendB = 4
};

struct DeviceMatrixSlot
{
    FixedText<24> effect{};
    FixedText<24> name{};
    bool occupied = false;
    bool bypass = false;
    bool available = true;
    bool isPlugin = false;
    bool sidechain = false;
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
    FixedText<24> name{};
    std::uint8_t output = 0; // model::OutputAssign (0..12)
    std::uint8_t colour = 0; // 1..16 palette index (0 = fallback to slot default)
    bool hasContent = false;
    bool isThru = false;
    bool thruBypass = false;
    bool muted = false;
    bool soloed = false;
};

struct DeviceMatrixView
{
    int selectedRack = 0;                        // 0..15 (Rack shown in Tracks & Outputs-Track tabs)
    int activeChains = 0;                        // 0..128 active Track FX chains across project
    int maxChains = base::kMaxActiveTrackChains; // 128
    int totalActiveDevices = 0;                  // active non-bypassed FX devices project-wide
    std::array<std::array<DeviceMatrixSlot, base::kTrackChainMax>, base::kTracks> tracks{}; // 16 x 3
    std::array<std::array<DeviceMatrixSlot, base::kRackChainMax>, base::kRacks> racks{};    // 16 x 3
    std::array<DeviceMatrixSlot, base::kSendChainMax> sendA{};                              // 2
    std::array<DeviceMatrixSlot, base::kSendChainMax> sendB{};                              // 2
    std::array<DeviceMatrixSlot, base::kMasterChainMax> master{};                           // 3
    DeviceMatrixAfs afs{};
    // Tab 4 (O1 Outputs) 1-tap patchbay snapshot:
    bool hasUsbOutputs = false;       // true only when an external USB audio interface with outputs is running
    std::uint8_t assignMode = 0;      // 0 = M+6CH, 1 = 8CH (model::AssignMode)
    std::uint8_t headphoneSource = 0; // 0..12
    std::uint8_t fxMode = 0;          // 0 = Both, 1 = Send, 2 = Master (model::FxMode)
    std::uint8_t sendAOutput = 0;     // model::OutputAssign (0 = Master, 2 = 3-4, 3 = 5-6, 4 = 7-8)
    std::uint8_t sendBOutput = 0;     // model::OutputAssign (0 = Master, 2 = 3-4, 3 = 5-6, 4 = 7-8)
    bool hasRackTrackInfo = false;    // true when trackOutputs carries authoritative pinned-rack track metadata
    std::array<DeviceMatrixOutputRow, base::kTracks> trackOutputs{};
    std::array<DeviceMatrixOutputRow, base::kRacks> rackOutputs{};
    // Currently targeted matrix slot (for fx.select / device.fx handoff):
    DeviceScope targetScope = DeviceScope::Track;
    int targetRack = 0;
    int targetBus = 0;
    int targetUnit = 0;
    std::uint32_t changes = 0;
};
static_assert(std::is_trivially_copyable_v<DeviceMatrixView>);
} // namespace viewmodel
