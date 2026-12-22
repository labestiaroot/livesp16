// Real-time DSP Budget Governor (ADR-TWL-03): monitors rolling per-block DSP load against the real 1,445,442-cycle
// (1.45 ms @ 44.1 kHz, 996 MHz Cortex-A9) single-core deadline via monotonic wall-time ratio (fallback: cycles/model)
// and engages graceful degradation at 85% load:
//   1. Activates GlobalVoicePool softVoiceCap = base::kSoftVoiceCap (48) instead of 64.
//   2. Forces StretchGovernor tier-1 / holdNew fallback on new MASTER TEMPO notes.
//   3. Publishes UiFeed::dspHigh = true with clean hysteresis (85% engage, 75% release holdout).
#pragma once

#include "base/Limits.h"
#include "engine/voice/stretch/StretchGovernor.h"

namespace engine
{
struct BudgetGovernorConfig
{
    double deadlineCycles = 1445442.0;                 // 64 frames @ 44.1 kHz on 996 MHz Cortex-A9 (64 / 44100 * 996e6)
    float highThreshold = 0.85f;                       // 85% -> engage governor
    float releaseThreshold = 0.75f;                    // 75% -> release hysteresis band
    int releaseHoldBlocks = 16;                        // consecutive blocks <= releaseThreshold to clear dspHigh
    float attackAlpha = 0.50f;                         // EMA smoothing when load rises
    float releaseAlpha = 0.20f;                        // EMA smoothing when load falls
    double extraPoolVoiceCycles = 4500.0;              // per active pool voice beyond base
    double rackBusCycles = 2500.0;                     // per active RackBus
    double xyFxCycles = 18000.0;                       // active XY FX processing estimate
    double xyFxPairExtraCycles = 14000.0;              // second FX in XY pair (FILTER/REVERB, FILTER/DELAY)
    std::size_t onDemandByteCap = 64u * 1024u * 1024u; // 64 MiB shared OnDemand cap on 1,016 MiB DDR3 RAM
};

struct BudgetSample
{
    voice::stretch::GovernorInput stretch{};
    int poolVoices = 0;
    int activeRacks = 0;
    double measuredCycles = 0.0; // optional direct cycle measurement (0 = use model estimate)
    bool xyFxActive = false;
    bool xyFxPair = false;
    std::size_t onDemandBytes = 0;   // shared FxSlotBank OnDemand + XyFx hybrid ring/tank bytes
    double measuredWallRatio = -1.0; // real elapsedNs / periodNs (< 0 = unmeasured; primary SSOT when >= 0)
};

class DspBudgetGovernor
{
public:
    explicit DspBudgetGovernor(const BudgetGovernorConfig& cfg = {}) noexcept : cfg_(cfg) {}

    void reset() noexcept;
    void setConfig(const BudgetGovernorConfig& cfg) noexcept { cfg_ = cfg; }
    const BudgetGovernorConfig& config() const noexcept { return cfg_; }

    // Audio thread (zero allocations): updates rolling load and hysteresis state from current block workload.
    void update(const BudgetSample& sample) noexcept;
    // Direct ratio/cycle helper for deterministic unit tests and measured period telemetry.
    void observeLoad(float ratio01) noexcept;
    void observeCycles(double cycles) noexcept;

    bool dspHigh() const noexcept { return dspHigh_; }
    float load() const noexcept { return smoothedLoad_; }
    double lastCycles() const noexcept { return lastCycles_; }
    int softVoiceCap() const noexcept { return dspHigh_ ? base::kSoftVoiceCap : base::kGlobalVoices; }
    bool holdNewStretch() const noexcept { return dspHigh_; }
    void setOnDemandBytes(std::size_t bytes) noexcept { onDemandBytes_ = bytes; }
    std::size_t onDemandBytes() const noexcept { return onDemandBytes_; }
    std::size_t onDemandByteCap() const noexcept { return cfg_.onDemandByteCap; }
    bool onDemandOverBudget() const noexcept { return onDemandBytes_ > cfg_.onDemandByteCap; }

private:
    BudgetGovernorConfig cfg_{};
    float smoothedLoad_ = 0.0f;
    double lastCycles_ = 0.0;
    std::size_t onDemandBytes_ = 0;
    int releaseCounter_ = 0;
    bool dspHigh_ = false;
};
} // namespace engine
