// PR-3 XY perform FX on-demand (feat/xy-perform-fx-on-demand): DriftOS XyFx port,
// Hybrid On-Demand memory contract, 5-state lifecycle, Mixer pre-masterRamp/pre-AFS
// ordering and DspBudgetGovernor shared accounting.
//
// Covers SPEC-TO-TEST-MATRIX-DSP-STABILITY.md PR-3/4 rows INV-DSP-21..INV-DSP-24
// (ADR-DSP-LIFECYCLE section 6): 100% executable compiled-symbol DSP assertions,
// zero source-text matching, zero placeholders.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/BlockOps.h"
#include "dsp/kernels/xy_limiter_kernels.h"
#include "engine/Block.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/DspBudgetGovernor.h"
#include "engine/Engine.h"
#include "engine/fx/XyFx.h"
#include "engine/fx/XyOwn.h"
#include "engine/mix/Mixer.h"
#include "engine/scene/SceneImage.h"
#include "fx/EffectRegistry.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr float kIdle = base::kIdleSleepThreshold;
constexpr float kCeil = dsp::xy_limiter::kCeiling;

float peakOf(const float* x, int n)
{
    float m = 0.0f;
    for (int i = 0; i < n; ++i)
        m = std::max(m, std::fabs(x[i]));
    return m;
}

float maxAdjacentDelta(const float* x, int n)
{
    float m = 0.0f;
    for (int i = 1; i < n; ++i)
        m = std::max(m, std::fabs(x[i] - x[i - 1]));
    return m;
}

void fillSine(float* l, float* r, int bin, float amp)
{
    for (int i = 0; i < kN; ++i)
    {
        const float v = amp * static_cast<float>(std::sin(2.0 * M_PI * bin * i / kN));
        l[i] = v;
        r[i] = v;
    }
}

void fillDc(float* l, float* r, float v)
{
    for (int i = 0; i < kN; ++i)
        l[i] = r[i] = v;
}

struct XyRig
{
    std::unique_ptr<engine::fxbank::XyFx> xy = std::make_unique<engine::fxbank::XyFx>();
    fx::ProcessContext ctx {};
    engine::BlockContext blk {};
    std::unique_ptr<engine::fxbank::XyHistoryRing> heldRing;
    std::unique_ptr<engine::fxbank::XyEchoTank> heldTank;

    XyRig()
    {
        ctx.sampleRate = 44100.0;
        ctx.bpm = 120.0;
        ctx.transportRunning = true;
        ctx.triggerMask = 0u;
        ctx.triggerOffset.fill(-1);
        ctx.midiTrackMask = 0u;
        ctx.sidechainL = nullptr;
        ctx.sidechainR = nullptr;
        blk.sampleRate = 44100.0;
        blk.frames = kN;
        blk.bpm = 120.0;
        blk.playing = true;
        blk.ppqStart = 0.0;
        blk.ppqEnd = 0.25 * kN / 44100.0 * 120.0 / 60.0;
        blk.blockIndex = 0;
    }

    void buildPrepare()
    {
        xy->build(::fx::EffectRegistry::builtin());
        REQUIRE(xy->prepare(44100.0, kN));
        xy->setContext(&ctx);
        xy->setBlock(&blk);
    }

    void select(const char* label)
    {
        const int idx = engine::fxbank::xyIndexOf(label);
        REQUIRE(idx >= 0);
        base::rt::ScopedRealtimeThread rt;
        xy->onField(engine::fxbank::XyField::Effect, static_cast<float>(idx), 0);
    }

    void touch(bool on)
    {
        base::rt::ScopedRealtimeThread rt;
        xy->onField(engine::fxbank::XyField::Touch, on ? 1.0f : 0.0f, 0);
    }

    void process(float* l, float* r)
    {
        blk.blockIndex++;
        blk.ppqStart = blk.ppqEnd;
        blk.ppqEnd = blk.ppqStart + 0.25 * kN / 44100.0 * 120.0 / 60.0;
        base::rt::ScopedRealtimeThread rt;
        xy->process(l, r);
    }

    void processSilent()
    {
        alignas(16) float l[kN] {};
        alignas(16) float r[kN] {};
        process(l, r);
    }
};

struct Passthrough final : engine::mix::BusInsert
{
    void process(float* /*l*/, float* /*r*/) noexcept override {}
};

struct LoudHook final : engine::mix::BusInsert
{
    float level = 0.8f;
    void process(float* l, float* r) noexcept override
    {
        for (int i = 0; i < kN; ++i)
            l[i] = r[i] = level;
    }
};
} // namespace

TEST_CASE("pr3.xy.limiter.transparent.below.ceiling.clamps.peaks", "[pr3][xy][limiter]")
{
    CHECK(dsp::xy_limiter::kCeilingDb == Catch::Approx(-0.3f).margin(1e-6f));
    CHECK(dsp::xy_limiter::kCeiling == Catch::Approx(0.96605086f).margin(1e-7f));
    CHECK(dsp::xy_limiter::targetFor(0.5f) == Catch::Approx(1.0f).margin(1e-7f));
    CHECK(dsp::xy_limiter::targetFor(kCeil) == Catch::Approx(1.0f).margin(1e-6f));
    CHECK(dsp::xy_limiter::targetFor(1.5f) == Catch::Approx(kCeil / 1.5f).margin(1e-7f));

    alignas(16) float l[kN] {};
    alignas(16) float r[kN] {};
    alignas(16) float lRef[kN] {};
    alignas(16) float rRef[kN] {};
    fillSine(l, r, 3, 0.5f);
    std::memcpy(lRef, l, sizeof(l));
    std::memcpy(rRef, r, sizeof(r));
    dsp::xy_limiter::scalar::applyRamp(l, r, kN, 1.0f, 0.0f);
    CHECK(std::memcmp(l, lRef, sizeof(l)) == 0);
    CHECK(std::memcmp(r, rRef, sizeof(r)) == 0);
    CHECK(peakOf(l, kN) <= kCeil);

    alignas(16) float vl[kN] {};
    alignas(16) float vr[kN] {};
    std::memcpy(vl, lRef, sizeof(vl));
    std::memcpy(vr, rRef, sizeof(vr));
    dsp::xy_limiter::vec::applyRamp(vl, vr, kN, 1.0f, 0.0f);
    CHECK(std::memcmp(vl, l, sizeof(vl)) == 0);
    CHECK(std::memcmp(vr, r, sizeof(vr)) == 0);

    fillDc(l, r, 1.5f);
    dsp::xy_limiter::vec::applyRamp(l, r, kN, 1.0f, 0.0f);
    CHECK(peakOf(l, kN) == Catch::Approx(kCeil).margin(1e-6f));
    CHECK(peakOf(r, kN) == Catch::Approx(kCeil).margin(1e-6f));
    for (int i = 0; i < kN; ++i)
    {
        CHECK(l[i] <= kCeil);
        CHECK(l[i] >= -kCeil);
        CHECK(r[i] <= kCeil);
        CHECK(r[i] >= -kCeil);
    }

    fillDc(l, r, -2.0f);
    dsp::xy_limiter::scalar::applyRamp(l, r, kN, 0.5f, 0.0f);
    CHECK(peakOf(l, kN) == Catch::Approx(kCeil).margin(1e-6f));
    CHECK(l[0] == Catch::Approx(-kCeil).margin(1e-6f));
}

TEST_CASE("pr3.xy.limiter.release.smooth.and.vec.scalar.parity", "[pr3][xy][limiter]")
{
    CHECK(dsp::xy_limiter::releaseBlock(1.0f, 0.97f) == Catch::Approx(1.0f).margin(1e-7f));
    const float g0 = 0.5f;
    const float rel = 0.9714f;
    const float g1 = dsp::xy_limiter::releaseBlock(g0, rel);
    CHECK(g1 > g0);
    CHECK(g1 < 1.0f);
    CHECK(g1 == Catch::Approx(1.0f + (g0 - 1.0f) * rel).margin(1e-7f));
    float g = g0;
    for (int i = 0; i < 600; ++i)
        g = dsp::xy_limiter::releaseBlock(g, rel);
    CHECK(g == Catch::Approx(1.0f).margin(1e-4f));

    alignas(16) float a[kN] {};
    alignas(16) float b[kN] {};
    alignas(16) float c[kN] {};
    alignas(16) float d[kN] {};
    fillSine(a, b, 5, 0.4f);
    std::memcpy(c, a, sizeof(a));
    std::memcpy(d, b, sizeof(b));
    const float step = (0.9f - 0.6f) / static_cast<float>(kN);
    dsp::xy_limiter::scalar::applyRamp(a, b, kN, 0.6f, step);
    dsp::xy_limiter::vec::applyRamp(c, d, kN, 0.6f, step);
    CHECK(std::memcmp(a, c, sizeof(a)) == 0);
    CHECK(std::memcmp(b, d, sizeof(b)) == 0);
    CHECK(peakOf(a, kN) <= kCeil + 1e-6f);
    CHECK(peakOf(c, kN) <= kCeil + 1e-6f);
    CHECK(maxAdjacentDelta(a, kN) < 0.25f);
}

TEST_CASE("pr3.xy.hybrid.stateless.zero.ring.zero.writes.master.sleeps", "[pr3][xy][hybrid]")
{
    XyRig rig;
    rig.buildPrepare();
    CHECK(rig.xy->historyRingBytes() == 0u);
    CHECK(rig.xy->echoTankBytes() == 0u);
    CHECK(rig.xy->onDemandBytes() == 0u);
    CHECK(rig.xy->historyWritesTotal() == 0u);
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);

    const char* stateless[] = {"GATE", "NOISE SWEEP", "FILTER", "ECHO OUT"};
    for (const char* label : stateless)
    {
        INFO("stateless " << label);
        const int idx = engine::fxbank::xyIndexOf(label);
        REQUIRE(idx >= 0);
        CHECK_FALSE(engine::fxbank::xyUsesHistoryRing(idx));
        rig.select(label);
        CHECK(rig.xy->historyRingBytes() == 0u);
        CHECK(rig.xy->historyWritesTotal() == 0u);
        if (std::strcmp(label, "ECHO OUT") == 0)
            CHECK(engine::fxbank::xyUsesEchoTank(idx));
        else if (std::strcmp(label, "GATE") == 0)
            CHECK_FALSE(engine::fxbank::xyUsesEchoTank(idx));
    }

    rig.select("GATE");
    const std::uint64_t writesBefore = rig.xy->historyWritesTotal();
    {
        base::rt::ScopedRealtimeThread rt;
        [[maybe_unused]] const std::size_t before = base::rt::violationCount();
        for (int blk = 0; blk < 8; ++blk)
        {
            alignas(16) float l[kN] {};
            alignas(16) float r[kN] {};
            fillSine(l, r, 2, 0.4f);
            rig.blk.blockIndex++;
            rig.xy->onField(engine::fxbank::XyField::Touch, 1.0f, 0);
            rig.xy->process(l, r);
            CHECK(rig.xy->historyRingBytes() == 0u);
            CHECK(rig.xy->echoTankBytes() == 0u);
            CHECK(rig.xy->onDemandBytes() == 0u);
        }
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == before);
#endif
    }
    CHECK(rig.xy->historyWritesTotal() == writesBefore);
    CHECK(rig.xy->running());
    CHECK(rig.xy->engaged());

    rig.touch(false);
    for (int blk = 0; blk < 40; ++blk)
        rig.processSilent();
    CHECK_FALSE(rig.xy->running());
    CHECK(rig.xy->historyRingBytes() == 0u);
    CHECK(rig.xy->historyWritesTotal() == writesBefore);
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);
    CHECK_FALSE(rig.xy->needsHistoryWrite());
    CHECK_FALSE(rig.xy->needsHistoryRing());

    engine::mix::Mixer mixer;
    mixer.prepare(44100.0, kN);
    auto b = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks {};
    hooks.xyFx = nullptr;
    {
        base::rt::ScopedRealtimeThread rt;
        mixer.processMaster(*b, hooks);
    }
    CHECK(mixer.masterLifecycleState() == dsp::DspLifecycleState::Sleeping);
    CHECK_FALSE(mixer.hasActiveAudio());
}

TEST_CASE("pr3.xy.hybrid.history.on.demand.install.retire.pause.on.sleep", "[pr3][xy][hybrid]")
{
    XyRig rig;
    rig.buildPrepare();
    const char* history[] = {"LOOPER", "BEAT REPEAT", "TAPE STOP", "SPIRAL"};
    for (const char* label : history)
    {
        INFO("history " << label);
        const int idx = engine::fxbank::xyIndexOf(label);
        REQUIRE(idx >= 0);
        CHECK(engine::fxbank::xyUsesHistoryRing(idx));
    }
    CHECK_FALSE(engine::fxbank::xyUsesHistoryRing(engine::fxbank::xyIndexOf("FILTER")));
    CHECK_FALSE(engine::fxbank::xyUsesHistoryRing(engine::fxbank::xyIndexOf("GATE")));

    rig.select("LOOPER");
    CHECK(rig.xy->needsHistoryRing());
    CHECK(rig.xy->historyRingBytes() == 0u);

    auto ring = rig.xy->makeHistoryRing();
    REQUIRE(ring != nullptr);
    CHECK(ring->frames == static_cast<std::size_t>(88200));
    CHECK(ring->l.size() == static_cast<std::size_t>(88200));
    CHECK(ring->r.size() == static_cast<std::size_t>(88200));
    CHECK(ring->bytes() == static_cast<std::size_t>(705600));

    engine::fxbank::XyHistoryRing* rawRing = ring.release();
    {
        base::rt::ScopedRealtimeThread rt;
        [[maybe_unused]] const std::size_t before = base::rt::violationCount();
        rig.xy->installHistoryRing(rawRing, rig.blk.blockIndex);
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == before);
#endif
    }
    CHECK(rig.xy->historyRingBytes() == static_cast<std::size_t>(705600));
    CHECK(rig.xy->onDemandBytes() == static_cast<std::size_t>(705600));
    CHECK_FALSE(rig.xy->needsHistoryRing());

    rig.touch(true);
    const std::uint64_t w0 = rig.xy->historyWritesTotal();
    for (int blk = 0; blk < 5; ++blk)
    {
        alignas(16) float l[kN] {};
        alignas(16) float r[kN] {};
        fillSine(l, r, 4, 0.4f);
        rig.process(l, r);
    }
    CHECK(rig.xy->historyWritesTotal() > w0);

    rig.xy->setBusSleeping(true);
    rig.touch(false);
    for (int blk = 0; blk < 4; ++blk)
        rig.processSilent();
    const std::uint64_t wSleep = rig.xy->historyWritesTotal();
    for (int blk = 0; blk < 100; ++blk)
        rig.processSilent();
    CHECK(rig.xy->historyWritesTotal() == wSleep);

    rig.xy->setBusSleeping(false);
    rig.select("FILTER");
    CHECK((rig.xy->retiredPending() == 0u || rig.xy->historyRingBytes() == 0u));
    CHECK(rig.xy->historyRingBytes() == 0u);
    const std::size_t freed0 = rig.xy->collectRetired(rig.blk.blockIndex);
    (void) freed0;
    CHECK(rig.xy->retiredPending() == 1u);
    const std::size_t freed1 = rig.xy->collectRetired(rig.blk.blockIndex + 2);
    CHECK(freed1 == 1u);
    CHECK(rig.xy->retiredPending() == 0u);
    CHECK(rig.xy->historyRingBytes() == 0u);
    CHECK(rig.xy->onDemandBytes() == 0u);
}

TEST_CASE("pr3.xy.echo.tank.on.demand.only.for.echo.modes", "[pr3][xy][hybrid]")
{
    XyRig rig;
    rig.buildPrepare();
    CHECK(engine::fxbank::xyUsesEchoTank(engine::fxbank::xyIndexOf("ECHO OUT")));
    CHECK(engine::fxbank::xyUsesEchoTank(engine::fxbank::xyIndexOf("SPIRAL")));
    CHECK(engine::fxbank::xyUsesEchoTank(engine::fxbank::xyIndexOf("PING-PONG")));
    CHECK_FALSE(engine::fxbank::xyUsesEchoTank(engine::fxbank::xyIndexOf("GATE")));
    CHECK_FALSE(engine::fxbank::xyUsesEchoTank(engine::fxbank::xyIndexOf("FILTER")));

    rig.select("GATE");
    CHECK(rig.xy->echoTankBytes() == 0u);
    CHECK_FALSE(rig.xy->needsEchoTank());

    rig.select("ECHO OUT");
    CHECK(rig.xy->needsEchoTank());
    auto tank = rig.xy->makeEchoTank();
    REQUIRE(tank != nullptr);
    CHECK(tank->bytes() > 0u);
    engine::fxbank::XyEchoTank* rawTank = tank.release();
    {
        base::rt::ScopedRealtimeThread rt;
        [[maybe_unused]] const std::size_t before = base::rt::violationCount();
        rig.xy->installEchoTank(rawTank, rig.blk.blockIndex);
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == before);
#endif
    }
    CHECK(rig.xy->echoTankBytes() > 0u);
    CHECK(rig.xy->onDemandBytes() == rig.xy->echoTankBytes());
    CHECK_FALSE(rig.xy->needsEchoTank());

    rig.select("FILTER");
    CHECK(rig.xy->echoTankBytes() == 0u);
    CHECK(rig.xy->onDemandBytes() == 0u);
    (void) rig.xy->collectRetired(rig.blk.blockIndex);
    CHECK(rig.xy->retiredPending() == 1u);
    CHECK(rig.xy->collectRetired(rig.blk.blockIndex + 2) == 1u);
}

TEST_CASE("pr3.xy.lifecycle.five.state.wake.ramps.tail", "[pr3][xy][lifecycle]")
{
    XyRig rig;
    rig.buildPrepare();
    rig.select("FILTER");
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);

    rig.xy->routeOutput(0u, 0u);
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Off);
    rig.xy->routeOutput(0xFFFFu, 0u);
    rig.xy->onField(engine::fxbank::XyField::Tracks, -1.0f, 0);
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);

    rig.touch(true);
    CHECK(rig.xy->engaged());
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Active);

    alignas(16) float l[kN] {};
    alignas(16) float r[kN] {};
    fillSine(l, r, 3, 0.4f);
    l[0] = 0.5f;
    r[0] = 0.5f;
    rig.process(l, r);
    CHECK(rig.xy->running());
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Active);
    CHECK(l[0] != 0.0f);
    CHECK(r[0] != 0.0f);

    alignas(16) float l63[kN] {};
    alignas(16) float r63[kN] {};
    for (int blk = 0; blk < 4; ++blk)
        rig.processSilent();
    rig.touch(false);
    for (int blk = 0; blk < 30; ++blk)
        rig.processSilent();
    REQUIRE(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);
    rig.touch(true);
    for (int i = 0; i < kN; ++i)
        l63[i] = r63[i] = 0.0f;
    l63[63] = 0.5f;
    r63[63] = 0.5f;
    rig.process(l63, r63);
    CHECK(l63[63] != 0.0f);
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Active);

    rig.select("GATE");
    rig.touch(true);
    std::vector<float> trail;
    trail.reserve(static_cast<std::size_t>(16 * kN));
    for (int blk = 0; blk < 10; ++blk)
    {
        alignas(16) float bl[kN] {};
        alignas(16) float br[kN] {};
        fillSine(bl, br, 2, 0.4f);
        rig.process(bl, br);
        trail.insert(trail.end(), bl, bl + kN);
        if (blk == 0)
            CHECK(rig.xy->wetGain() > 0.0f);
    }
    CHECK(rig.xy->wetGain() == Catch::Approx(1.0f).margin(0.02f));
    CHECK(maxAdjacentDelta(trail.data(), static_cast<int>(trail.size())) < 0.15f);

    rig.xy->onField(engine::fxbank::XyField::Release, 500.0f, 0);
    CHECK(rig.xy->releaseMs() == Catch::Approx(500.0f).margin(1e-3f));
    rig.touch(false);
    const float gainBefore = rig.xy->wetGain();
    CHECK(gainBefore > 0.9f);
    alignas(16) float rl[kN] {};
    alignas(16) float rr[kN] {};
    fillSine(rl, rr, 2, 0.4f);
    rig.process(rl, rr);
    CHECK(rig.xy->wetGain() < gainBefore);
    CHECK(rig.xy->wetGain() > 0.0f);
    CHECK(maxAdjacentDelta(rl, kN) < 0.15f);

    rig.xy->onField(engine::fxbank::XyField::Release, 0.0f, 0);
    for (int blk = 0; blk < 60 && rig.xy->running(); ++blk)
        rig.processSilent();
    CHECK_FALSE(rig.xy->running());
    CHECK(rig.xy->wetGain() <= 0.0f);

    bool sawDraining = false;
    rig.touch(true);
    for (int blk = 0; blk < 4; ++blk)
        rig.processSilent();
    REQUIRE(rig.xy->running());
    rig.touch(false);
    for (int blk = 0; blk < 60 && rig.xy->running(); ++blk)
        rig.processSilent();
    for (int blk = 0; blk < 8; ++blk)
    {
        const auto st = rig.xy->dspLifecycleState();
        if (st == dsp::DspLifecycleState::Draining)
            sawDraining = true;
        rig.processSilent();
        if (st == dsp::DspLifecycleState::Sleeping && blk > 4)
            break;
    }
    CHECK(sawDraining);
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);

    rig.touch(true);
    for (int blk = 0; blk < 3; ++blk)
        rig.processSilent();
    REQUIRE(rig.xy->running());
    rig.xy->stop();
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::MutedBypassed);
    rig.touch(false);
    for (int blk = 0; blk < 60 && rig.xy->dspLifecycleState() == dsp::DspLifecycleState::MutedBypassed; ++blk)
        rig.processSilent();
    CHECK(rig.xy->dspLifecycleState() != dsp::DspLifecycleState::MutedBypassed);
}

TEST_CASE("pr3.xy.mixer.ordering.pre.masterRamp.silences.wet", "[pr3][xy][mixer]")
{
    engine::mix::Mixer mixer;
    mixer.prepare(44100.0, kN);
    auto b = std::make_unique<engine::BlockBuffers>();
    LoudHook loud;
    engine::mix::Hooks hooks {};
    hooks.xyFx = &loud;

    b->mainBus.clear();
    b->master.clear();
    b->aux.clear();
    b->auxActive = false;
    b->activeTracks = 0u;
    {
        base::rt::ScopedRealtimeThread rt;
        mixer.processMaster(*b, hooks);
    }
    CHECK(peakOf(b->master.l, kN) > 0.5f);

    mixer.setGlobal(engine::mix::GlobalParam::MasterVolume, 0.0f, 0);
    for (int blk = 0; blk < 8; ++blk)
    {
        b->mainBus.clear();
        b->master.clear();
        base::rt::ScopedRealtimeThread rt;
        mixer.processMaster(*b, hooks);
    }
    CHECK(peakOf(b->master.l, kN) < kIdle);
    CHECK(peakOf(b->master.r, kN) < kIdle);

    XyRig rig;
    rig.buildPrepare();
    rig.select("GATE");
    rig.touch(true);
    engine::mix::Hooks xyHooks {};
    xyHooks.xyFx = rig.xy.get();
    mixer.setGlobal(engine::mix::GlobalParam::MasterVolume, 100.0f, 0);
    for (int blk = 0; blk < 8; ++blk)
    {
        b->mainBus.clear();
        b->master.clear();
        for (int i = 0; i < kN; ++i)
            b->mainBus.l[i] = b->mainBus.r[i] = 0.4f;
        rig.blk.blockIndex++;
        base::rt::ScopedRealtimeThread rt;
        mixer.processMaster(*b, xyHooks);
    }
    CHECK(peakOf(b->master.l, kN) > 0.05f);
    mixer.setGlobal(engine::mix::GlobalParam::MasterVolume, 0.0f, 0);
    for (int blk = 0; blk < 8; ++blk)
    {
        b->mainBus.clear();
        b->master.clear();
        for (int i = 0; i < kN; ++i)
            b->mainBus.l[i] = b->mainBus.r[i] = 0.4f;
        rig.blk.blockIndex++;
        base::rt::ScopedRealtimeThread rt;
        mixer.processMaster(*b, xyHooks);
    }
    CHECK(peakOf(b->master.l, kN) < kIdle);
    CHECK(mixer.masterLifecycleState() != dsp::DspLifecycleState::Off);
}

TEST_CASE("pr3.xy.afs.click.free.and.fast.idle.coherence", "[pr3][xy][mixer][afs]")
{
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg;
    e->prepare(cfg);
    engine::scene::SceneImage im;
    im.afs = {.active = true, .track = -1};
    e->installScene(im);
    for (int blk = 0; blk < 16; ++blk)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }
    CHECK(e->mixer().masterLifecycleState() == dsp::DspLifecycleState::Sleeping);
    CHECK_FALSE(e->mixer().hasActiveAudio());

    {
        base::rt::ScopedRealtimeThread rt;
        e->xyFx().onField(engine::fxbank::XyField::Effect,
                          static_cast<float>(engine::fxbank::xyIndexOf("FILTER")), 0);
        e->xyFx().onField(engine::fxbank::XyField::Touch, 1.0f, 0);
    }
    std::vector<float> out;
    out.reserve(static_cast<std::size_t>(32 * kN));
    for (int blk = 0; blk < 32; ++blk)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
        const auto& bb = e->buffers();
        out.insert(out.end(), bb.master.l, bb.master.l + kN);
        if (blk == 0)
            CHECK(e->mixer().hasActiveAudio());
    }
    CHECK((e->xyFx().running() || e->xyFx().engaged()));
    CHECK(maxAdjacentDelta(out.data(), static_cast<int>(out.size())) < 0.5f);

    {
        base::rt::ScopedRealtimeThread rt;
        e->xyFx().onField(engine::fxbank::XyField::Touch, 0.0f, 0);
    }
    for (int blk = 0; blk < 40; ++blk)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }
    CHECK(e->mixer().masterLifecycleState() == dsp::DspLifecycleState::Sleeping);
    CHECK_FALSE(e->mixer().hasActiveAudio());
    CHECK_FALSE(e->xyFx().running());
    CHECK_FALSE(e->fx().anyAwake());
}

TEST_CASE("pr3.xy.budget.governor.xy.cycles.and.on.demand.bytes", "[pr3][xy][governor]")
{
    engine::BudgetGovernorConfig cfg;
    cfg.attackAlpha = 1.0f;
    cfg.releaseAlpha = 1.0f;
    engine::DspBudgetGovernor gov(cfg);

    engine::BudgetSample idle {};
    idle.onDemandBytes = 0u;
    gov.update(idle);
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.onDemandBytes() == 0u);
    CHECK_FALSE(gov.onDemandOverBudget());

    engine::BudgetSample xy {};
    xy.xyFxActive = true;
    xy.xyFxPair = false;
    xy.onDemandBytes = static_cast<std::size_t>(705600);
    gov.update(xy);
    CHECK(gov.onDemandBytes() == static_cast<std::size_t>(705600));
    CHECK(gov.lastCycles() == Catch::Approx(120000.0 + 18000.0).margin(2.0));
    CHECK_FALSE(gov.onDemandOverBudget());

    engine::BudgetSample pair = xy;
    pair.xyFxPair = true;
    gov.update(pair);
    CHECK(gov.lastCycles() == Catch::Approx(120000.0 + 18000.0 + 14000.0).margin(2.0));

    gov.setOnDemandBytes(static_cast<std::size_t>(705600));
    CHECK(gov.onDemandBytes() == static_cast<std::size_t>(705600));
    CHECK(gov.onDemandByteCap() == static_cast<std::size_t>(4u * 1024u * 1024u));
    gov.setOnDemandBytes(gov.onDemandByteCap() + 1u);
    CHECK(gov.onDemandOverBudget());

    XyRig rig;
    rig.buildPrepare();
    rig.select("LOOPER");
    auto ring = rig.xy->makeHistoryRing();
    REQUIRE(ring != nullptr);
    engine::fxbank::XyHistoryRing* rawBudgetRing = ring.release();
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->installHistoryRing(rawBudgetRing, 0u);
    }
    engine::BudgetSample withRing {};
    withRing.xyFxActive = true;
    withRing.xyFxPair = rig.xy->pairActive();
    withRing.onDemandBytes = rig.xy->onDemandBytes();
    CHECK(withRing.onDemandBytes == static_cast<std::size_t>(705600));
    gov.update(withRing);
    CHECK(gov.onDemandBytes() == static_cast<std::size_t>(705600));
    CHECK(gov.lastCycles() >= 120000.0 + 18000.0 - 2.0);
}

TEST_CASE("pr3.xy.endtoend.onField.updates.state", "[pr3][xy][endtoend]")
{
    XyRig rig;
    rig.buildPrepare();
    const int idx = engine::fxbank::xyIndexOf("FILTER");
    REQUIRE(idx >= 0);
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onField(engine::fxbank::XyField::Effect, static_cast<float>(idx), 0);
        rig.xy->onField(engine::fxbank::XyField::X, 0.25f, 0);
        rig.xy->onField(engine::fxbank::XyField::Y, 0.75f, 0);
        rig.xy->onField(engine::fxbank::XyField::Hold, 1.0f, 0);
        rig.xy->onField(engine::fxbank::XyField::Mix, 40.0f, 0);
        rig.xy->onField(engine::fxbank::XyField::Output, 3.0f, 0);
        rig.xy->onField(engine::fxbank::XyField::Strip, 1.0f, 0);
        rig.xy->onField(engine::fxbank::XyField::Touch, 1.0f, 0);
    }
    CHECK(rig.xy->effect() == idx);
    CHECK(rig.xy->x() == Catch::Approx(0.25f));
    CHECK(rig.xy->y() == Catch::Approx(0.75f));
    CHECK(rig.xy->hold());
    CHECK(rig.xy->mix() == Catch::Approx(0.40f));
    CHECK(rig.xy->output() == 3);
    CHECK(rig.xy->stripEnabled());

    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onStrip(100, true);
    }
    CHECK(rig.xy->x() == Catch::Approx(100.0f / 127.0f));
    CHECK(rig.xy->y() == Catch::Approx(100.0f / 127.0f));
}

TEST_CASE("pr3.xy.bypass.suppresses.wet.output.cleanly", "[pr3][xy][bypass]")
{
    XyRig rig;
    rig.buildPrepare();
    rig.select("FILTER");
    rig.touch(true);

    alignas(16) float l[kN] {};
    alignas(16) float r[kN] {};
    fillSine(l, r, 3, 0.4f);
    rig.process(l, r);
    REQUIRE(rig.xy->running());
    REQUIRE(rig.xy->engaged());
    CHECK(rig.xy->wetGain() > 0.0f);

    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onField(engine::fxbank::XyField::Bypass, 1.0f, 0);
    }
    CHECK(rig.xy->bypassed());
    CHECK_FALSE(rig.xy->engaged());

    // The wet gain ramps to zero; from then on the block passes the dry signal bit-exactly.
    for (int blk = 0; blk < 16; ++blk)
    {
        alignas(16) float inL[kN] {};
        alignas(16) float inR[kN] {};
        fillSine(inL, inR, 3, 0.4f);
        alignas(16) float outL[kN] {};
        alignas(16) float outR[kN] {};
        std::memcpy(outL, inL, sizeof outL);
        std::memcpy(outR, inR, sizeof outR);
        rig.process(outL, outR);
        if (blk == 15)
        {
            CHECK_FALSE(rig.xy->running());
            CHECK(rig.xy->wetGain() <= 0.0f);
            CHECK(std::memcmp(outL, inL, sizeof outL) == 0);
            CHECK(std::memcmp(outR, inR, sizeof outR) == 0);
        }
    }

    // Leaving bypass with the touch still held brings the wet path back without a stuck gain.
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onField(engine::fxbank::XyField::Bypass, 0.0f, 0);
    }
    CHECK_FALSE(rig.xy->bypassed());
    for (int blk = 0; blk < 12; ++blk)
    {
        alignas(16) float wl[kN] {};
        alignas(16) float wr[kN] {};
        fillSine(wl, wr, 3, 0.4f);
        rig.process(wl, wr);
    }
    CHECK(rig.xy->running());
    CHECK(rig.xy->wetGain() == Catch::Approx(1.0f).margin(0.02f));
}

TEST_CASE("pr3.xy.strip.touch.at.zero.preserves.strip.enabled", "[pr3][xy][strip]")
{
    XyRig rig;
    rig.buildPrepare();
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onField(engine::fxbank::XyField::Strip, 1.0f, 0);
    }
    REQUIRE(rig.xy->stripEnabled());

    // Contact at position 0: StripTouch moves X/Y, it never writes the Strip toggle.
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onStrip(0, true);
    }
    CHECK(rig.xy->stripEnabled());
    CHECK(rig.xy->x() == 0.0f);
    CHECK(rig.xy->y() == 0.0f);

    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onStrip(0, false);
        rig.xy->onField(engine::fxbank::XyField::StripTouch, 0.0f, 0); // release at position 0
    }
    CHECK(rig.xy->stripEnabled());

    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onField(engine::fxbank::XyField::StripTouch, 100.0f, 0); // contact at position 100
        CHECK(rig.xy->stripEnabled());
        CHECK(rig.xy->x() == Catch::Approx(100.0f / 127.0f));
    }

    // Only an explicit Strip off disables it.
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onField(engine::fxbank::XyField::Strip, 0.0f, 0);
    }
    CHECK_FALSE(rig.xy->stripEnabled());
}
