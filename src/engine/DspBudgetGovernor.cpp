#include "engine/DspBudgetGovernor.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine
{
void DspBudgetGovernor::reset() noexcept
{
    smoothedLoad_ = 0.0f;
    lastCycles_ = 0.0;
    onDemandBytes_ = 0;
    releaseCounter_ = 0;
    dspHigh_ = false;
}

void DspBudgetGovernor::observeLoad(float ratio01) noexcept
{
    if (! std::isfinite(ratio01) || ratio01 < 0.0f)
        ratio01 = 0.0f;
    const float alpha =
        ratio01 > smoothedLoad_ ? std::clamp(cfg_.attackAlpha, 0.0f, 1.0f) : std::clamp(cfg_.releaseAlpha, 0.0f, 1.0f);
    smoothedLoad_ = smoothedLoad_ + alpha * (ratio01 - smoothedLoad_);
    lastCycles_ = static_cast<double>(smoothedLoad_) * cfg_.deadlineCycles;

    if (! dspHigh_)
    {
        if (smoothedLoad_ >= cfg_.highThreshold)
        {
            dspHigh_ = true;
            releaseCounter_ = 0;
        }
    }
    else
    {
        if (smoothedLoad_ <= cfg_.releaseThreshold)
        {
            if (++releaseCounter_ >= cfg_.releaseHoldBlocks)
            {
                dspHigh_ = false;
                releaseCounter_ = 0;
            }
        }
        else
        {
            releaseCounter_ = 0;
        }
    }
}

void DspBudgetGovernor::observeCycles(double cycles) noexcept
{
    const double deadline = cfg_.deadlineCycles > 0.0 ? cfg_.deadlineCycles : 1445442.0;
    const double clamped = std::isfinite(cycles) && cycles > 0.0 ? cycles : 0.0;
    observeLoad(static_cast<float>(clamped / deadline));
}

void DspBudgetGovernor::update(const BudgetSample& sample) noexcept
{
    onDemandBytes_ = sample.onDemandBytes;
    if (std::isfinite(sample.measuredWallRatio) && sample.measuredWallRatio >= 0.0)
    {
        const double maxFloat = static_cast<double>(std::numeric_limits<float>::max());
        const double bounded = sample.measuredWallRatio > maxFloat ? maxFloat : sample.measuredWallRatio;
        observeLoad(static_cast<float>(bounded));
        return;
    }
    if (std::isfinite(sample.measuredCycles) && sample.measuredCycles > 0.0)
    {
        observeCycles(sample.measuredCycles);
        return;
    }
    const bool workloadsIdle = sample.stretch.reverb == 0 && sample.stretch.activeInserts == 0 &&
                               sample.stretch.masterTempoVoices == 0 && sample.poolVoices <= 0 &&
                               sample.activeRacks <= 0 && ! sample.xyFxActive;
    if (workloadsIdle)
    {
        observeLoad(0.0f);
        return;
    }

    const auto stretchDecision = voice::stretch::govern(sample.stretch);
    double estimated = stretchDecision.predictedCycles;
    if (sample.poolVoices > 0)
        estimated += static_cast<double>(sample.poolVoices) * cfg_.extraPoolVoiceCycles;
    if (sample.activeRacks > 0)
        estimated += static_cast<double>(sample.activeRacks) * cfg_.rackBusCycles;
    if (sample.xyFxActive)
        estimated += cfg_.xyFxCycles + (sample.xyFxPair ? cfg_.xyFxPairExtraCycles : 0.0);

    observeCycles(estimated);
}
} // namespace engine
