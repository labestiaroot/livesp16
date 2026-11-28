// Deterministic DSP budget governor & NestedRack64 machine guard (ADR-024 Pitfall #7, INV-LTG-09).
//
// Responsibilities:
//   1. Pre-swap validation (message thread / Document): deterministically rejects Track Machine #0, #3 (WarpedStem),
//      #4 (LiveLooper), or polyphonic / Tier B-C #5 plugins inside a NestedRack64 sub-cell with
//      DspBudgetError::CellMachineExceedsDspBudget ("ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET").
//   2. Plugin load gating against the 80% RT DSP ceiling (DspBudgetError::DspBudgetExceeded).
//   3. Real-time per-block evaluation (audio thread, zero allocs/locks) returning voice-steal / throttle hints.
#pragma once

#include "engine/EngineApi.h"

#include <cstdint>

namespace engine
{
struct DspBudgetConfig
{
    double dspCeilingPercent = 80.0;
    double warnPercent = 70.0;
    int maxGlobalVoices = 48;
    int maxActivePlugins = 8;
};

struct DspBudgetSnapshot
{
    double loadPercent = 0.0;
    int activeVoices = 0;
    int activeRackCells = 0;
    int activePlugins = 0;
    bool overBudget = false;
    bool throttleQuality = false;
    bool allowNewVoices = true;
    int recommendedMaxVoices = 48;
};

class DspBudgetGovernor
{
public:
    explicit DspBudgetGovernor(const DspBudgetConfig& config = {}) noexcept : config_(config) {}

    void prepare(const DspBudgetConfig& config = {}) noexcept
    {
        config_ = config;
        last_ = {};
        last_.recommendedMaxVoices = config_.maxGlobalVoices;
    }

    // Message-thread / pre-swap guards (zero allocation, noexcept).
    static DspBudgetError validateRackCell(TrackMachine machine, bool isPolyphonicPlugin = false,
                                           PluginCpuTier tier = PluginCpuTier::S, bool allowInRack64 = true) noexcept;

    DspBudgetError validatePluginInstantiation(PluginCpuTier tier, bool inRackCell, bool isPolyphonic,
                                               bool allowInRack64, double currentLoadPercent,
                                               int activePlugins) const noexcept;

    // Audio-thread per-block deterministic governor step (zero allocation, noexcept).
    DspBudgetSnapshot evaluate(double currentLoadPercent, int activeVoices, int activeRackCells,
                               int activePlugins) noexcept;

    const DspBudgetSnapshot& last() const noexcept { return last_; }
    const DspBudgetConfig& config() const noexcept { return config_; }

private:
    DspBudgetConfig config_{};
    DspBudgetSnapshot last_{};
};
} // namespace engine
