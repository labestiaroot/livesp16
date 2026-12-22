// DspBudgetGovernor (85% engage / 75% x 16 release hysteresis on the 1,445,442-cycle deadline) + Engine UiFeed::dspHigh
// & GlobalVoicePool::softVoiceCap.
#include "engine/DspBudgetGovernor.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/EngineMsg.h"
#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include "dsp/SampleBuffer.h"
#include "unit/engine/VoiceHarness.h"

TEST_CASE("engine.DspBudgetGovernor: engages at >= 85% load and releases only after 16 consecutive blocks <= 75%",
          "[engine][governor]")
{
    engine::BudgetGovernorConfig cfg;
    cfg.attackAlpha = 1.0f; // instant step response for deterministic boundary assertions
    cfg.releaseAlpha = 1.0f;
    engine::DspBudgetGovernor gov(cfg);

    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kGlobalVoices); // 64
    CHECK_FALSE(gov.holdNewStretch());

    // Below 85% stays disengaged.
    gov.observeLoad(0.84f);
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);

    // Reaching >= 85% engages immediately, measured either as a ratio or in cycles of the calibrated deadline.
    gov.observeLoad(0.85f); // exactly the engage threshold
    CHECK(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kSoftVoiceCap); // 48
    CHECK(gov.holdNewStretch());

    // Re-engaging through observeCycles uses the 1,445,442-cycle deadline (release first for a clean slate).
    for (int b = 0; b < 16; ++b)
        gov.observeLoad(0.70f);
    CHECK_FALSE(gov.dspHigh());
    gov.observeCycles(0.86 * cfg.deadlineCycles);
    CHECK(gov.dspHigh());
    CHECK(gov.holdNewStretch());

    // Dropping into the hysteresis band (0.75 < load < 0.85) keeps governor engaged.
    for (int k = 0; k < 32; ++k)
    {
        gov.observeLoad(0.80f);
        CHECK(gov.dspHigh());
        CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
    }

    // Dropping <= 0.75 must hold for 16 consecutive blocks before releasing.
    for (int b = 1; b <= 15; ++b)
    {
        gov.observeLoad(0.70f);
        CHECK(gov.dspHigh());
        CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
    }
    // A transient spike > 0.75 resets the 16-block hold counter.
    gov.observeLoad(0.76f);
    CHECK(gov.dspHigh());

    for (int b = 1; b <= 15; ++b)
    {
        gov.observeLoad(0.70f);
        CHECK(gov.dspHigh());
        CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
    }
    // 16th consecutive block <= 0.75 releases the governor cleanly.
    gov.observeLoad(0.70f);
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(gov.holdNewStretch());
}

TEST_CASE("engine.DspBudgetGovernor: Engine propagates dspHigh to UiFeed and GlobalVoicePool::softVoiceCap",
          "[engine][governor]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig{});

    // Configure instant EMA so exact load steps can be driven via BudgetSample / Engine process().
    auto cfg = e->dspGovernor().config();
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    e->dspGovernor().setConfig(cfg);

    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(base::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out{};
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

    // Baseline: not high, softVoiceCap == 64, UiFeed::dspHigh == false.
    runEngineBlock();
    CHECK(e->voicePool().softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(e->uiFeed().dspHigh);

    // Push governor above 85% and run a process() block: Engine updates voicePool + UiFeed.
    e->dspGovernor().observeLoad(0.86f);
    REQUIRE(e->dspGovernor().dspHigh());
    // Keep load in the hysteresis band (0.75 < load < 0.85) via an active observation then run Engine (which steps
    // idle -> 0.0f). First verify direct Engine publish with load >= 0.85 on block start:
    e->dspGovernor().observeLoad(0.90f);
    runEngineBlock(); // idle block drives governor_.update -> 0.0f (block 1 of <= 0.75 hold!), still dspHigh == true!
    CHECK(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kSoftVoiceCap);
    CHECK(e->uiFeed().dspHigh);

    // Run 14 more idle blocks (total 15 <= 0.75 blocks): still engaged.
    for (int b = 2; b <= 15; ++b)
    {
        runEngineBlock();
        CHECK(e->dspGovernor().dspHigh());
        CHECK(e->voicePool().softVoiceCap() == base::kSoftVoiceCap);
        CHECK(e->uiFeed().dspHigh);
    }

    // 16th consecutive idle block releases governor, restoring softVoiceCap == 64 and UiFeed::dspHigh == false.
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

    gov.update({{}, 0, 0, 0.0});
    CHECK(gov.load() == 0.0f);
    CHECK_FALSE(gov.dspHigh());

    gov.update({{}, 0, 0, std::numeric_limits<double>::quiet_NaN()});
    CHECK(gov.load() == 0.0f);
    CHECK_FALSE(gov.dspHigh());

    // Real measured cycles always drive load, even when workloads are idle.
    gov.update({{}, 0, 0, 0.90 * cfg.deadlineCycles});
    CHECK(gov.load() == Catch::Approx(0.90).margin(1e-4));
    CHECK(gov.dspHigh());

    // Active workloads with high real measuredCycles (>= 85% of the 1,445,442-cycle deadline) engage dspHigh & holdNew.
    engine::BudgetSample activeSample{};
    activeSample.stretch.activeInserts = 1;
    activeSample.measuredCycles = 0.90 * cfg.deadlineCycles;
    gov.update(activeSample);
    CHECK(gov.dspHigh());
    CHECK(gov.holdNewStretch());
    CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
}

TEST_CASE("engine.DspBudgetGovernor: Engine real block cycle measurement drives dspHigh and StretcherBank holdNew",
          "[engine][governor]")
{
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig ecfg{};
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

    // Large positive scale amplifies real monotonicNs() delta past deadline -> engages dspHigh + softVoiceCap +
    // holdNew.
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
    CHECK(e->lastMeasuredWallRatio() < 0.0);
    CHECK_FALSE(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(e->stretchBank().holdNew());
}

TEST_CASE("engine.DspBudgetGovernor: live wall-time telemetry vs offline deterministic unmeasured blocks",
          "[engine][governor]")
{
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig ecfg{};
    ecfg.measureBlockCycles = false; // the offline deterministic render default: no host wall-clock telemetry
    e->prepare(ecfg);
    CHECK_FALSE(e->measureBlockCycles());

    auto cfg = e->dspGovernor().config();
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    e->dspGovernor().setConfig(cfg);

    // Offline: every block is unmeasured — cycles 0 and wall ratio -1 keep the render deterministic.
    for (int b = 0; b < 4; ++b)
        e->processBlock();
    CHECK(e->lastMeasuredBlockCycles() == 0.0);
    CHECK(e->lastMeasuredWallRatio() < 0.0);
    CHECK_FALSE(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kGlobalVoices);

    // Live: monotonicNs() publishes both the elapsed-cycle count and the wall ratio of the block.
    e->flightRecorder().reset();
    e->setMeasureBlockCycles(true, 1.0e9);
    CHECK(e->measureBlockCycles());
    bool sawWallRatio = false;
    for (int i = 0; i < 8 && ! sawWallRatio; ++i)
    {
        e->processBlock();
        sawWallRatio = e->lastMeasuredWallRatio() >= 0.0;
    }
    REQUIRE(sawWallRatio);
    CHECK(e->lastMeasuredBlockCycles() > 0.0);
    // The 1e9 scale dwarfs the 1.45 ms deadline: the wall ratio (not the cycle estimate) is the governor's SSOT.
    REQUIRE(e->lastMeasuredWallRatio() > 1.0);
    CHECK(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kSoftVoiceCap);
    CHECK(e->stretchBank().holdNew());
    CHECK(e->dspGovernor().load() == Catch::Approx(static_cast<float>(e->lastMeasuredWallRatio())).margin(1e-3f));
    {
        std::array<engine::RtFlightEvent, 16> evs{};
        const std::size_t n = e->flightRecorder().snapshot(evs);
        bool sawXrun = false;
        for (std::size_t i = 0; i < n; ++i)
            sawXrun = sawXrun || (evs[i].kind == engine::RtFlightEventKind::Xrun);
        CHECK(sawXrun);
    }

    // Live default scale (1.0) also publishes a finite non-negative wall ratio.
    e->setMeasureBlockCycles(true, 1.0);
    e->processBlock();
    CHECK(std::isfinite(e->lastMeasuredWallRatio()));
    CHECK(e->lastMeasuredWallRatio() >= 0.0);

    // Back offline: the unmeasured state returns and the 16-block hold releases the governor cleanly.
    e->setMeasureBlockCycles(false);
    for (int b = 0; b < 16; ++b)
        e->processBlock();
    CHECK(e->lastMeasuredBlockCycles() == 0.0);
    CHECK(e->lastMeasuredWallRatio() < 0.0);
    CHECK_FALSE(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(e->stretchBank().holdNew());
}

TEST_CASE("engine.RtFlightRecorder: wrap-around, snapshot/drain ordering and 0 RT allocations",
          "[engine][flightrecorder]")
{
    engine::RtFlightRecorder rec;

    std::array<engine::RtFlightEvent, 8> small{};
    CHECK(rec.snapshot(std::span<engine::RtFlightEvent>(small)) == 0u);
    CHECK(rec.drain(std::span<engine::RtFlightEvent>(small)) == 0u);
    CHECK(rec.totalRecorded() == 0u);

#if APP_RT_CHECKS
    const std::size_t before = base::rt::violationCount();
#endif
    {
        base::rt::ScopedRealtimeThread rt;
        for (std::uint32_t i = 0; i < 300u; ++i)
        {
            engine::RtFlightEvent ev{};
            ev.blockIndex = static_cast<std::uint64_t>(i);
            ev.cycles = i * 10u;
            ev.activeVoices = static_cast<std::uint16_t>(i % 48u);
            ev.softCap = static_cast<std::uint16_t>(base::kGlobalVoices);
            ev.detail = static_cast<std::uint16_t>(i);
            ev.rack = static_cast<std::int8_t>(i % 16u);
            ev.track = static_cast<std::int8_t>(i % 16u);
            ev.kind =
                (i % 2u == 0u) ? engine::RtFlightEventKind::DspHighEnter : engine::RtFlightEventKind::CrossTrackSteal;
            rec.record(ev);
        }
    }
    CHECK(rec.totalRecorded() == 300u);

    std::array<engine::RtFlightEvent, engine::RtFlightRecorder::kCapacity> full{};
    const std::size_t n = rec.snapshot(std::span<engine::RtFlightEvent>(full));
    CHECK(n == engine::RtFlightRecorder::kCapacity);
    CHECK(full[0].blockIndex == 44u);
    CHECK(full[255].blockIndex == 299u);
    CHECK(full[0].kind == engine::RtFlightEventKind::DspHighEnter);
    CHECK(full[255].kind == engine::RtFlightEventKind::CrossTrackSteal);
    for (std::size_t i = 1; i < n; ++i)
    {
        CHECK(full[i].blockIndex == full[i - 1u].blockIndex + 1u);
    }

    std::array<engine::RtFlightEvent, 10> tail{};
    const std::size_t tn = rec.snapshot(std::span<engine::RtFlightEvent>(tail));
    CHECK(tn == 10u);
    CHECK(tail[0].blockIndex == 290u);
    CHECK(tail[9].blockIndex == 299u);

    std::array<engine::RtFlightEvent, 300> drained{};
    const std::size_t dn = rec.drain(std::span<engine::RtFlightEvent>(drained));
    CHECK(dn == engine::RtFlightRecorder::kCapacity);
    CHECK(drained[0].blockIndex == 44u);
    CHECK(drained[255].blockIndex == 299u);
    CHECK(rec.drain(std::span<engine::RtFlightEvent>(small)) == 0u);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == before);
#endif
}

TEST_CASE("engine.RtFlightRecorder: Engine publishes DspHighEnter/Exit/SoftVoiceCapDrop/CrossTrackSteal",
          "[engine][governor][flightrecorder]")
{
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig ecfg{};
    ecfg.measureBlockCycles = false;
    e->prepare(ecfg);

    auto govCfg = e->dspGovernor().config();
    govCfg.attackAlpha = 1.0f;
    govCfg.releaseAlpha = 1.0f;
    e->dspGovernor().setConfig(govCfg);

    voicetest::TestBuffer dc(std::vector<float>(512, 0.5f));
    for (int r = 0; r < 4; ++r)
    {
        for (int t = 0; t < 16; ++t)
        {
            dsp::retain(dc.get());
            e->setSample(r, t, dc.get());
            engine::mix::StripParams sp;
            sp.volume = 90;
            e->mixer().setStrip(r, t, sp, 0);
            e->mixer().setTrackRackBus(r, t, r);
        }
        engine::mix::RackBusParams rp;
        rp.volume = 95;
        e->mixer().setRackBus(r, r, rp, 0);
    }
    e->mixer().prepare(voicetest::kRate, engine::kBlockFrames);

    e->setMeasureBlockCycles(true, 1.0e9);
    for (int b = 0; b < 4; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }
    CHECK(e->dspGovernor().dspHigh());
    CHECK(e->voicePool().softVoiceCap() == base::kSoftVoiceCap);

    // Phase 1: fill 32 voices on racks 0-1 and render so victims are truly active
    // (TrackVoice::active() only after render, so steal tails require prior blocks).
    int pushed1 = 0;
    for (int r = 0; r < 2; ++r)
    {
        for (int t = 0; t < 16; ++t)
        {
            engine::notes::NoteEvent ev{};
            ev.rack = static_cast<std::uint8_t>(r);
            ev.track = static_cast<std::uint8_t>(t);
            ev.velocity = 100;
            ev.kind = engine::notes::NoteKind::On;
            ev.source = engine::notes::NoteSource::Sequencer;
            ev.frame = static_cast<std::uint8_t>((r * 16 + t) % engine::kBlockFrames);
            if (e->router().push(ev))
                ++pushed1;
        }
    }
    CHECK(pushed1 == 32);
    for (int b = 0; b < 2; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }
    REQUIRE(e->voicePool().activeCount() == 32);

    // Phase 2: cross-track steal storm on distinct racks/tracks (racks 2-3) over softVoiceCap=48:
    // the first 16 notes take the remaining free slots, the last 16 must steal active victims -> CrossTrackSteal.
    int pushed = 0;
    for (int r = 2; r < 4; ++r)
    {
        for (int t = 0; t < 16; ++t)
        {
            engine::notes::NoteEvent ev{};
            ev.rack = static_cast<std::uint8_t>(r);
            ev.track = static_cast<std::uint8_t>(t);
            ev.velocity = 100;
            ev.kind = engine::notes::NoteKind::On;
            ev.source = engine::notes::NoteSource::Sequencer;
            ev.frame = static_cast<std::uint8_t>(((r - 2) * 16 + t) % engine::kBlockFrames);
            if (e->router().push(ev))
                ++pushed;
        }
    }
    CHECK(pushed == 32);
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }

    e->setMeasureBlockCycles(false);
    for (int b = 0; b < 20; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }

    std::array<engine::RtFlightEvent, engine::RtFlightRecorder::kCapacity> snap{};
    const std::size_t count = e->snapshotFlightRecorder(std::span<engine::RtFlightEvent>(snap));
    CHECK(count > 0u);
    bool sawEnter = false;
    bool sawExit = false;
    bool sawCapDrop = false;
    bool sawSteal = false;
    for (std::size_t i = 0; i < count; ++i)
    {
        CHECK(std::isfinite(static_cast<double>(snap[i].cycles)));
        if (snap[i].kind == engine::RtFlightEventKind::DspHighEnter)
            sawEnter = true;
        if (snap[i].kind == engine::RtFlightEventKind::DspHighExit)
            sawExit = true;
        if (snap[i].kind == engine::RtFlightEventKind::SoftVoiceCapDrop)
        {
            sawCapDrop = true;
            CHECK(snap[i].detail == static_cast<std::uint16_t>(base::kGlobalVoices));
            CHECK(snap[i].softCap == static_cast<std::uint16_t>(base::kSoftVoiceCap));
        }
        if (snap[i].kind == engine::RtFlightEventKind::CrossTrackSteal)
            sawSteal = true;
    }
    CHECK(sawEnter);
    CHECK(sawExit);
    CHECK(sawCapDrop);
    CHECK(sawSteal);

    for (int r = 0; r < 4; ++r)
    {
        for (int t = 0; t < 16; ++t)
            e->setSample(r, t, nullptr);
    }
}
TEST_CASE("engine.DspBudgetGovernor: prefers real measuredCycles over pessimistic estimate (HF1)",
          "[engine][governor][hf1]")
{
    engine::BudgetGovernorConfig cfg;
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    engine::DspBudgetGovernor gov(cfg);

    // Pessimistic estimate (100 pool voices) would exceed 85%, but real measured load is 40%.
    engine::BudgetSample sample{};
    sample.stretch.activeInserts = 1;
    sample.poolVoices = 100;
    sample.measuredCycles = 0.4 * cfg.deadlineCycles; // 40% of the calibrated deadline
    gov.update(sample);

    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.load() == Catch::Approx(0.4).margin(1e-4));
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);
}

TEST_CASE("engine.DspBudgetGovernor: workloadsIdle takes observeLoad(0.0f) when activeInserts == 0 (HF1)",
          "[engine][governor][hf1]")
{
    engine::BudgetGovernorConfig cfg;
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    engine::DspBudgetGovernor gov(cfg);

    // Engage first so we can observe a clean reset to 0 load.
    gov.observeLoad(0.90f);
    REQUIRE(gov.dspHigh());

    engine::BudgetSample idleSample{};
    idleSample.stretch.activeInserts = 0;
    idleSample.stretch.reverb = 0;
    idleSample.stretch.masterTempoVoices = 0;
    idleSample.poolVoices = 0;
    idleSample.activeRacks = 0;
    idleSample.xyFxActive = false;
    idleSample.measuredCycles = 0.0;
    gov.update(idleSample);

    CHECK(gov.load() == 0.0f);

    // When measuredCycles > 0.0 it drives load even on the idle path.
    idleSample.measuredCycles = 0.60 * cfg.deadlineCycles;
    gov.update(idleSample);

    CHECK(gov.load() == Catch::Approx(0.60).margin(1e-4));
}

TEST_CASE("engine.DspBudgetGovernor: ControlId::ResetDspGovernor resets state via EngineBridge (HF1)",
          "[engine][governor][hf1]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig{});
    auto cfg = e->dspGovernor().config();
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    e->dspGovernor().setConfig(cfg);

    e->dspGovernor().observeLoad(0.90f);
    REQUIRE(e->dspGovernor().dspHigh());

    engine::bridge::EngineBridge bridge(*e);
    REQUIRE(bridge.control(engine::bridge::ControlId::ResetDspGovernor, 0.0f));
    // Drain the posted control message.
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out{};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in{l.data(), r.data()};
    for (int k = 0; k < 4; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    }
    bridge.collect();

    CHECK_FALSE(e->dspGovernor().dspHigh());
    CHECK(e->dspGovernor().load() == 0.0f);
    CHECK(e->dspGovernor().softVoiceCap() == base::kGlobalVoices);
}
