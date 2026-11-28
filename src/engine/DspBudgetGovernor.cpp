#include "engine/DspBudgetGovernor.h"

#include <algorithm>
#include <cmath>

namespace engine
{
DspBudgetError validateRackCellMachine(TrackMachine machine, bool isPolyphonicPlugin, PluginCpuTier tier,
                                       bool allowInRack64) noexcept
{
    return DspBudgetGovernor::validateRackCell(machine, isPolyphonicPlugin, tier, allowInRack64);
}

DspBudgetError DspBudgetGovernor::validateRackCell(TrackMachine machine, bool isPolyphonicPlugin, PluginCpuTier tier,
                                                   bool allowInRack64) noexcept
{
    switch (machine)
    {
    case TrackMachine::Sampler:
    case TrackMachine::Slicer:
    case TrackMachine::ExternalMidi:
        return DspBudgetError::Ok;
    case TrackMachine::SynthPlugin:
        if (isPolyphonicPlugin || ! allowInRack64 || tier == PluginCpuTier::B || tier == PluginCpuTier::C)
            return DspBudgetError::CellMachineExceedsDspBudget;
        return DspBudgetError::Ok;
    case TrackMachine::NestedRack:
    case TrackMachine::WarpedStem:
    case TrackMachine::LiveLooper:
        return DspBudgetError::CellMachineExceedsDspBudget;
    }
    return DspBudgetError::CellMachineExceedsDspBudget;
}

DspBudgetError DspBudgetGovernor::validatePluginInstantiation(PluginCpuTier tier, bool inRackCell, bool isPolyphonic,
                                                              bool allowInRack64, double currentLoadPercent,
                                                              int activePlugins) const noexcept
{
    if (inRackCell)
    {
        const auto cellErr = validateRackCell(TrackMachine::SynthPlugin, isPolyphonic, tier, allowInRack64);
        if (cellErr != DspBudgetError::Ok)
            return cellErr;
    }
    if (! std::isfinite(currentLoadPercent) || currentLoadPercent >= config_.dspCeilingPercent)
        return DspBudgetError::DspBudgetExceeded;
    if (tier == PluginCpuTier::C || activePlugins >= config_.maxActivePlugins)
        return DspBudgetError::DspBudgetExceeded;
    if (tier == PluginCpuTier::B && currentLoadPercent >= config_.warnPercent)
        return DspBudgetError::DspBudgetExceeded;
    return DspBudgetError::Ok;
}

DspBudgetSnapshot DspBudgetGovernor::evaluate(double currentLoadPercent, int activeVoices, int activeRackCells,
                                              int activePlugins) noexcept
{
    const double load = std::isfinite(currentLoadPercent) && currentLoadPercent >= 0.0 ? currentLoadPercent : 0.0;
    DspBudgetSnapshot s;
    s.loadPercent = load;
    s.activeVoices = std::max(0, activeVoices);
    s.activeRackCells = std::max(0, activeRackCells);
    s.activePlugins = std::max(0, activePlugins);
    s.overBudget = load >= config_.dspCeilingPercent || s.activeVoices > config_.maxGlobalVoices;
    s.throttleQuality = load >= config_.warnPercent;
    s.allowNewVoices = load < config_.dspCeilingPercent;
    if (load >= config_.dspCeilingPercent)
        s.recommendedMaxVoices = std::max(16, config_.maxGlobalVoices / 2);
    else if (load >= config_.warnPercent)
        s.recommendedMaxVoices = std::max(24, (config_.maxGlobalVoices * 3) / 4);
    else
        s.recommendedMaxVoices = config_.maxGlobalVoices;
    last_ = s;
    return s;
}
} // namespace engine
