// DspBudgetGovernor (80% engage / 70% x 16 release hysteresis) + Engine UiFeed::dspHigh & GlobalVoicePool::softVoiceCap.
#include "engine/DspBudgetGovernor.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

TEST_CASE("engine.DspBudgetGovernor: engages at >= 80% load and releases only after 16 consecutive blocks <= 70%",
          "[engine][governor]")
{
    engine::BudgetGovernorConfig cfg;
    cfg.attackAlpha = 1.0f;  // instant step response for deterministic boundary assertions
    cfg.releaseAlpha = 1.0f;
    engine::DspBudgetGovernor gov(cfg);

    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kGlobalVoices); // 48
    CHECK_FALSE(gov.holdNewStretch());

    // Below 80% stays disengaged.
    gov.observeCycles(559999.0); // ~0.799998 < 0.80
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);

    // Reaching >= 80% (560,000 cycles) engages immediately.
    gov.observeCycles(560000.0); // exactly 0.80
    CHECK(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kSoftVoiceCap); // 32
    CHECK(gov.holdNewStretch());

    // Dropping into the hysteresis band (0.70 < load < 0.80) keeps governor engaged.
    for (int k = 0; k < 32; ++k)
    {
        gov.observeLoad(0.75f);
        CHECK(gov.dspHigh());
        CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
    }

    // Dropping <= 0.70 must hold for 16 consecutive blocks before releasing.
    for (int b = 1; b <= 15; ++b)
    {
        gov.observeLoad(0.65f);
        CHECK(gov.dspHigh());
        CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
    }
    // A transient spike > 0.70 resets the 16-block hold counter.
    gov.observeLoad(0.72f);
    CHECK(gov.dspHigh());

    for (int b = 1; b <= 15; ++b)
    {
        gov.observeLoad(0.70f);
        CHECK(gov.dspHigh());
        CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
    }
    // 16th consecutive block <= 0.70 releases the governor cleanly.
    gov.observeLoad(0.70f);
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(gov.holdNewStretch());
}

TEST_CASE("engine.DspBudgetGovernor: Engine propagates dspHigh to UiFeed and GlobalVoicePool::softVoiceCap",
          "[engine][governor]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});

    // Configure instant EMA so exact load steps can be driven via BudgetSample / Engine process().
    auto cfg = e->dspGovernor().config();
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    e->dspGovernor().setConfig(cfg);

    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(base::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();

    const auto runEngineBlock = [&]()
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = base::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };

    // Baseline: not high, softVoiceCap == 48, UiFeed::dspHigh == false.
    runEngineBlock();
    CHECK(e->voicePool().softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(e->uiFeed().dspHigh);

    // Push governor above 80% and run a process() block: Engine updates voicePool + UiFeed.
    e->dspGovernor().observeLoad(0.85f);
    REQUIRE(e->dspGovernor().dspHigh());
    // Keep load in hysteresis band (0.75f) via an active cycle observation then run Engine (which steps idle -> 0.0f)
    // First verify direct Engine publish with load >= 0.80 on block start:
    e->dspGovernor().observeLoad(0.90f);
    runEngineBlock(); // idle block drives governor_.update(0) -> 0.0f (block 1 of <=0.70 hold!), still dspHigh == true!
    CHECK(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kSoftVoiceCap);
    CHECK(e->uiFeed().dspHigh);

    // Run 14 more idle blocks (total 15 <= 0.70 blocks): still engaged.
    for (int b = 2; b <= 15; ++b)
    {
        runEngineBlock();
        CHECK(e->dspGovernor().dspHigh());
        CHECK(e->voicePool().softVoiceCap() == base::kSoftVoiceCap);
        CHECK(e->uiFeed().dspHigh);
    }

    // 16th consecutive idle block releases governor, restoring softVoiceCap == 48 and UiFeed::dspHigh == false.
    runEngineBlock();
    CHECK_FALSE(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(e->uiFeed().dspHigh);
}

TEST_CASE("engine.DspBudgetGovernor: idle update guards negative/NaN measuredCycles and engages on high measured load",
          "[engine][governor]")
{
    engine::BudgetGovernorConfig cfg;
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    engine::DspBudgetGovernor gov(cfg);

    // Idle workloads with negative / zero / NaN measuredCycles clamp cleanly to 0 load.
    gov.update({{}, 0, 0, -25000.0});
    CHECK(gov.load() == 0.0f);
    CHECK_FALSE(gov.dspHigh());

    gov.update({{}, 0, 0, std::numeric_limits<double>::quiet_NaN()});
    CHECK(gov.load() == 0.0f);
    CHECK_FALSE(gov.dspHigh());

    // Idle workloads with high real measuredCycles (>= 80% of 700,000 deadline) engage dspHigh & holdNewStretch.
    gov.update({{}, 0, 0, 600000.0});
    CHECK(gov.dspHigh());
    CHECK(gov.holdNewStretch());
    CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
}

TEST_CASE("engine.DspBudgetGovernor: Engine real block cycle measurement drives dspHigh and StretcherBank holdNew",
          "[engine][governor]")
{
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig ecfg {};
    ecfg.measureBlockCycles = false;
    e->prepare(ecfg);

    auto cfg = e->dspGovernor().config();
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    e->dspGovernor().setConfig(cfg);

    // Disabled measurement always reports 0 cycles.
    CHECK_FALSE(e->measureBlockCycles());
    e->processBlock();
    CHECK(e->lastMeasuredBlockCycles() == 0.0);
    CHECK_FALSE(e->dspGovernor().dspHigh());
    CHECK_FALSE(e->stretchBank().holdNew());

    // Negative / NaN scale sanitizes safely without triggering false dspHigh.
    e->setMeasureBlockCycles(true, -10.0);
    CHECK(e->measureBlockCycles());
    e->processBlock();
    CHECK(std::isfinite(e->lastMeasuredBlockCycles()));
    CHECK(e->lastMeasuredBlockCycles() >= 0.0);

    // Large positive scale amplifies real monotonicNs() delta past deadline -> engages dspHigh + softVoiceCap + holdNew.
    e->setMeasureBlockCycles(true, 1.0e9);
    bool measuredPositive = false;
    for (int i = 0; i < 64 && ! measuredPositive; ++i)
    {
        e->processBlock();
        measuredPositive = e->lastMeasuredBlockCycles() > 0.0;
    }
    REQUIRE(measuredPositive);
    CHECK(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kSoftVoiceCap);
    CHECK(e->stretchBank().holdNew());

    // Disabling measurement resets lastMeasuredBlockCycles to 0 and releases after 16 hold blocks.
    e->setMeasureBlockCycles(false);
    for (int b = 0; b < 16; ++b)
        e->processBlock();
    CHECK(e->lastMeasuredBlockCycles() == 0.0);
    CHECK_FALSE(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(e->stretchBank().holdNew());
}
