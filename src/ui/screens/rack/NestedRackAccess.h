// Shared access contract for L2 NestedRack64 (Track Machine #0, ADR-024 §3.2 & INV-LTG-09).
// Connects NestedRackScreen (ui/screens/rack/) to live VoicePool48 / NestedRackEngine telemetry,
// .midnam pad names, ZynCatalog cpuTier metadata, and DspBudgetError guards without breaking DAG deps.
// Message thread only; read paths in build() never allocate.
#pragma once

#include "core/model/NestedRack.h"
#include "engine/EngineApi.h"
#include "services/plugin/MidnamParser.h"
#include "services/plugin/ZynCatalog.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string_view>

namespace ui
{
class Widget;
}

namespace ui::rack
{
inline constexpr int kBanks = core::model::kRackBanks;             // 4 (A..D)
inline constexpr int kPadsPerBank = core::model::kRackPadsPerBank; // 16
inline constexpr int kCells = core::model::kRackCells;             // 64
inline constexpr int kMaxPoolVoices = 48;

struct RackCellTelemetry
{
    bool activeVoice = false;
    bool idleSleeping = true; // <= -90 dBFS -> 0% CPU cost
    float peakDb = -120.0f;
    engine::PluginCpuTier cpuTier = engine::PluginCpuTier::S;
    bool allowInRack64 = true;
    std::string_view midnamName{};
    std::string_view catalogName{};
};

struct RackTelemetrySnapshot
{
    int activeVoices = 0;
    int maxVoices = kMaxPoolVoices;
    int idleSleepCount = kCells;
    float cpuPercent = 0.0f;
    std::array<RackCellTelemetry, kCells> cells{};
};

struct RackEnvironment
{
    std::function<RackTelemetrySnapshot(int scene0, int track0)> telemetryProvider{};
    std::function<const services::plugin::MidnamDocument*(int scene0, int track0)> midnamProvider{};
    std::function<const services::plugin::ZynCatalog*()> catalogProvider{};
    std::function<engine::DspBudgetError(int scene0, int track0, int cell0, engine::TrackMachine machine,
                                         bool isPolyphonic, engine::PluginCpuTier tier, bool allowInRack64)>
        assignCellMachine{};
    std::function<void(int scene0, int track0, int cell0, int velocity)> previewCell{};
};

inline RackEnvironment& environment() noexcept
{
    static RackEnvironment env;
    return env;
}

struct NestedRackViewState
{
    int track = 1;
    int bank = 0;         // 0..3 -> Bank A..D (SHIFT + BAR 1..4)
    int selectedCell = 0; // 0..63
    bool panorama16x4 = true;
    int activeVoices = 0;
    int idleSleepCells = kCells;
    engine::DspBudgetError lastError = engine::DspBudgetError::Ok;
    std::string_view ledModeBadge{};
    std::string_view bannerText{};
    std::string_view breadcrumbText{};
};

// Inspection helper for tests/snapshots (null if `body` is not NestedRackScreen's body).
const NestedRackViewState* nestedRackViewState(const Widget* body) noexcept;
} // namespace ui::rack
