#include "engine/DspBudgetGovernor.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <limits>

using namespace engine;

TEST_CASE("b3a.governor: measuredWallRatio has priority over measuredCycles and estimated", "[b3a][engine][governor]")
{
    BudgetGovernorConfig cfg;
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    DspBudgetGovernor gov(cfg);
    BudgetSample s;
    s.poolVoices = 0;
    s.activeRacks = 0;
    s.xyFxActive = false;
    s.xyFxPair = false;

    // Wall ratio is primary SSOT when >= 0.0
    s.measuredWallRatio = 0.90;
    s.measuredCycles = 10.0; // would be tiny if used
    gov.update(s);
    CHECK(gov.dspHigh());
    CHECK(gov.load() == Catch::Approx(0.90f).margin(1e-4f));
    CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
    CHECK(gov.holdNewStretch());

    // 0.0 is a valid measured ratio (idle block) and must still take priority.
    gov.reset();
    s.measuredWallRatio = 0.0;
    s.measuredCycles = 9999999.0;
    gov.update(s);
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.load() == Catch::Approx(0.0f).margin(1e-6f));
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);
}

TEST_CASE("b3a.governor: invalid wall ratio falls back to measuredCycles then model estimate",
          "[b3a][engine][governor]")
{
    BudgetGovernorConfig cfg;
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    DspBudgetGovernor gov(cfg);
    BudgetSample s;
    s.measuredWallRatio = -1.0;            // unmeasured
    s.measuredCycles = cfg.deadlineCycles; // exactly deadline -> ratio 1.0
    gov.update(s);
    CHECK(gov.dspHigh());
    CHECK(gov.load() == Catch::Approx(1.0f).margin(1e-3f));

    // NaN wall ratio falls back to measuredCycles when present.
    gov.reset();
    s.measuredWallRatio = std::numeric_limits<double>::quiet_NaN();
    s.measuredCycles = 0.90 * cfg.deadlineCycles;
    gov.update(s);
    CHECK(gov.dspHigh());
    CHECK(gov.load() == Catch::Approx(0.90f).margin(1e-3f));

    // +Inf and -Inf wall ratios are not finite and must fall back to measuredCycles, then model estimate.
    gov.reset();
    s.measuredWallRatio = std::numeric_limits<double>::infinity();
    s.measuredCycles = 0.50 * cfg.deadlineCycles;
    gov.update(s);
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.load() == Catch::Approx(0.50f).margin(1e-3f));

    gov.reset();
    s.measuredWallRatio = -std::numeric_limits<double>::infinity();
    s.measuredCycles = 0.0;
    s.poolVoices = 32;
    s.activeRacks = 4;
    gov.update(s);
    CHECK(gov.load() > 0.0f);
    CHECK(std::isfinite(gov.load()));
    CHECK_FALSE(gov.dspHigh());

    // NaN with zero measuredCycles and idle workloads produces 0.0 cleanly.
    gov.reset();
    s.measuredWallRatio = std::numeric_limits<double>::quiet_NaN();
    s.measuredCycles = 0.0;
    s.poolVoices = 0;
    s.activeRacks = 0;
    gov.update(s);
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.load() == Catch::Approx(0.0f).margin(1e-6f));

    // Huge finite double exceeding float::max() is clamped cleanly without Inf/NaN.
    gov.reset();
    s.measuredWallRatio = std::numeric_limits<double>::max();
    s.measuredCycles = 0.0;
    gov.update(s);
    CHECK(std::isfinite(gov.load()));
    CHECK(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
}

TEST_CASE("b3a.governor: 85/75 hysteresis and softVoiceCap 48/64", "[b3a][engine][governor]")
{
    BudgetGovernorConfig cfg;
    cfg.releaseHoldBlocks = 2;
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    DspBudgetGovernor gov(cfg);
    CHECK(base::kGlobalVoices == 64);
    CHECK(base::kSoftVoiceCap == 48);
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(gov.dspHigh());

    // Below engage threshold: stays clear.
    gov.observeLoad(0.84f);
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);

    // Engage at exact 85% threshold.
    gov.observeLoad(0.85f);
    CHECK(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
    CHECK(gov.holdNewStretch());

    // Between 75% and 85%: still high (hysteresis hold).
    gov.observeLoad(0.80f);
    CHECK(gov.dspHigh());
    gov.observeLoad(0.76f);
    CHECK(gov.dspHigh());

    // Exact 75% counts as hold block 1; spike above 75% resets counter; 2 consecutive <= 75% release.
    gov.observeLoad(0.75f);
    CHECK(gov.dspHigh()); // hold 1
    gov.observeLoad(0.76f);
    CHECK(gov.dspHigh()); // reset
    gov.observeLoad(0.75f);
    CHECK(gov.dspHigh()); // hold 1 again
    gov.observeLoad(0.70f);
    CHECK_FALSE(gov.dspHigh()); // hold 2 -> released
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(gov.holdNewStretch());
}

TEST_CASE("b3a.governor: onDemandByteCap 64 MiB boundary", "[b3a][engine][governor]")
{
    DspBudgetGovernor gov;
    const std::size_t cap = 64u * 1024u * 1024u;
    CHECK(gov.onDemandByteCap() == cap);

    gov.setOnDemandBytes(cap);
    CHECK(gov.onDemandBytes() == cap);
    CHECK_FALSE(gov.onDemandOverBudget());

    gov.setOnDemandBytes(cap + 1);
    CHECK(gov.onDemandOverBudget());

    gov.setOnDemandBytes(0);
    CHECK_FALSE(gov.onDemandOverBudget());
}

TEST_CASE("b3a.governor: observeCycles fallback when deadlineCycles <= 0", "[b3a][engine][governor]")
{
    BudgetGovernorConfig cfg;
    cfg.deadlineCycles = 0.0;
    cfg.attackAlpha = 1.0f;
    DspBudgetGovernor gov(cfg);

    // With non-positive deadline, observeCycles falls back to the calibrated 1445442-cycle deadline.
    gov.observeCycles(1445442.0);
    CHECK(gov.load() == Catch::Approx(1.0f).margin(1e-3f));
    CHECK(gov.dspHigh());

    // Zero and negative cycles with negative deadline should not produce NaN and should be treated as safe/zero.
    cfg.deadlineCycles = -1.0;
    DspBudgetGovernor gov2(cfg);
    gov2.observeCycles(0.0);
    CHECK(std::isfinite(gov2.load()));
    CHECK(gov2.load() == Catch::Approx(0.0f).margin(1e-6f));
    CHECK_FALSE(gov2.dspHigh());

    gov2.observeCycles(1445442.0);
    CHECK(gov2.load() == Catch::Approx(1.0f).margin(1e-3f));
    CHECK(gov2.dspHigh());
}
