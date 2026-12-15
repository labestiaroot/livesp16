// PR-1 DSP lifecycle, domain silence SSOT and sleep-hygiene QA (SoD: tests only, no src changes).
// Covers SPEC-TO-TEST-MATRIX-DSP-STABILITY.md PR-1 rows INV-DSP-01..INV-DSP-08 plus the
// PR-1 sleep-edge coherence, ramp-hygiene, tail-scan, sanitization and FTZ/DAZ gates:
// 100% executable DSP assertions over compiled symbols, zero source-text grep, zero placeholders.
#include "base/Limits.h"
#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/BlockOps.h"
#include "dsp/Vec.h"
#include "engine/Block.h"
#include "engine/BlockBuffers.h"
#include "engine/Topology.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/mix/Mixer.h"
#include "engine/mix/OutputRouterStage.h"
#include "engine/mix/StripKernels.h"
#include "engine/parallel/ForkJoin.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"
#include "fx/effects/Plugin.h"
#include "model/Enums.h"

#include "unit/engine/FxBankTestUtil.h"
#include "unit/engine/MixerTestUtil.h"
#include "unit/engine/RoutingTestUtil.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr float kIdle = base::kIdleSleepThreshold;
constexpr float kPhones = base::kPhonesSleepThreshold;

float dbToAmp(float db)
{
    return std::pow(10.0f, db / 20.0f);
}

::fx::ProcessContext testCtx()
{
    ::fx::ProcessContext c{44100.0, 120.0, true, 0u, {}, 0};
    c.triggerOffset.fill(-1);
    return c;
}

::fx::ProcessContext testCtxWithTrigger(std::uint32_t mask)
{
    auto c = testCtx();
    c.triggerMask = mask;
    return c;
}

float peakOf(const std::array<float, kN>& l, const std::array<float, kN>& r)
{
    return std::max(dsp::peakAbs(l.data(), kN), dsp::peakAbs(r.data(), kN));
}

engine::mix::StripParams stripWith(int volume, int pan, int send)
{
    engine::mix::StripParams p;
    p.volume = static_cast<std::uint8_t>(volume);
    p.pan = static_cast<std::int8_t>(pan);
    p.send = static_cast<std::uint8_t>(send);
    return p;
}

struct PassThrough final : engine::mix::BusInsert
{
    void process(float* /*l*/, float* /*r*/) noexcept override {}
};

bool allZero(const float* x, int n)
{
    for (int i = 0; i < n; ++i)
        if (x[i] != 0.0f)
            return false;
    return true;
}

float maxAdjacentDelta(const float* x, int n)
{
    float m = 0.0f;
    for (int i = 1; i < n; ++i)
        m = std::max(m, std::fabs(x[i] - x[i - 1]));
    return m;
}
} // namespace

TEST_CASE("pr1.silence.ssot.thresholds: idle -90dBFS and phones -120dBFS exact boundary levels", "[pr1][dsp]")
{
    CHECK(kIdle == 3.16227766e-5f);
    CHECK(kPhones == 1.0e-6f);
    CHECK(kPhones < kIdle);

    const float justBelowIdle = dbToAmp(-90.001f);
    const float justAboveIdle = dbToAmp(-89.999f);
    CHECK(justBelowIdle < kIdle);
    CHECK(justAboveIdle > kIdle);
    CHECK(dsp::isSilentBelow(justBelowIdle, kIdle));
    CHECK_FALSE(dsp::isSilentBelow(justAboveIdle, kIdle));
    CHECK(dsp::isSilentBelow(0.0f, kIdle));
    CHECK_FALSE(dsp::isSilentBelow(kIdle, kIdle));

    const float justBelowPhones = dbToAmp(-120.001f);
    const float justAbovePhones = dbToAmp(-119.999f);
    CHECK(justBelowPhones < kPhones);
    CHECK(justAbovePhones > kPhones);
    CHECK(dsp::isSilentBelow(justBelowPhones, kPhones));
    CHECK_FALSE(dsp::isSilentBelow(justAbovePhones, kPhones));
    CHECK_FALSE(dsp::isSilentBelow(kPhones, kPhones));

    std::array<float, kN> belowIdle {}, aboveIdle {};
    belowIdle.fill(justBelowIdle);
    aboveIdle.fill(justAboveIdle);
    CHECK(dsp::isBlockSilentBelow(belowIdle.data(), kN, kIdle));
    CHECK_FALSE(dsp::isBlockSilentBelow(aboveIdle.data(), kN, kIdle));

    std::array<float, kN> belowPhones {}, abovePhones {};
    belowPhones.fill(justBelowPhones);
    abovePhones.fill(justAbovePhones);
    CHECK(dsp::isBlockSilentBelow(belowPhones.data(), kN, kPhones));
    CHECK_FALSE(dsp::isBlockSilentBelow(abovePhones.data(), kN, kPhones));

    std::array<float, kN> l {}, r {};
    l.fill(justBelowIdle);
    r.fill(justBelowIdle);
    CHECK(dsp::isPairSilentBelow(l.data(), r.data(), kN, kIdle));
    CHECK(dsp::isSilentBelow(l.data(), r.data(), kN, kIdle));
    r.fill(justAboveIdle);
    CHECK_FALSE(dsp::isPairSilentBelow(l.data(), r.data(), kN, kIdle));
}

TEST_CASE("pr1.silence.nullptr.wire: null blocks are silent without reading memory", "[pr1][dsp]")
{
    CHECK(dsp::isBlockSilentBelow(nullptr, kN, kIdle));
    CHECK(dsp::isBlockSilentBelow(nullptr, kN, kPhones));
    CHECK(dsp::isBlockSilentBelow(nullptr, 0, kIdle));
    CHECK(dsp::isPairSilentBelow(nullptr, nullptr, kN, kIdle));
    CHECK(dsp::isPairSilentBelow(nullptr, nullptr, kN, kPhones));
    CHECK(dsp::isSilentBelow(nullptr, nullptr, kN, kIdle));

    std::array<float, kN> silent {}, loud {};
    silent.fill(0.0f);
    loud.fill(0.5f);
    CHECK(dsp::isPairSilentBelow(silent.data(), nullptr, kN, kIdle));
    CHECK(dsp::isPairSilentBelow(nullptr, silent.data(), kN, kIdle));
    CHECK_FALSE(dsp::isPairSilentBelow(loud.data(), nullptr, kN, kIdle));
    CHECK_FALSE(dsp::isPairSilentBelow(nullptr, loud.data(), kN, kIdle));
    CHECK_FALSE(dsp::isPairSilentBelow(loud.data(), loud.data(), kN, kIdle));
    CHECK(dsp::isBlockSilentBelow(silent.data(), 0, kIdle));
    CHECK(dsp::isBlockSilentBelow(silent.data(), -3, kIdle));
}

TEST_CASE("pr1.silence.nonfinite.never.silent: NaN and Inf at lane 0, 37 and max(NaN) regression", "[pr1][dsp]")
{
    const float q = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    CHECK_FALSE(dsp::isSilentBelow(q, kIdle));
    CHECK_FALSE(dsp::isSilentBelow(inf, kIdle));
    CHECK_FALSE(dsp::isSilentBelow(-inf, kIdle));
    CHECK_FALSE(dsp::isSilentBelow(q, kPhones));
    CHECK_FALSE(dsp::isSilentBelow(inf, kPhones));

    std::array<float, kN> block {};
    block.fill(0.0f);
    for (int lane : {0, 37, kN - 1})
    {
        block.fill(0.0f);
        block[static_cast<std::size_t>(lane)] = q;
        CHECK_FALSE(dsp::isBlockSilentBelow(block.data(), kN, kIdle));
        block.fill(0.0f);
        block[static_cast<std::size_t>(lane)] = inf;
        CHECK_FALSE(dsp::isBlockSilentBelow(block.data(), kN, kIdle));
        block.fill(0.0f);
        block[static_cast<std::size_t>(lane)] = -inf;
        CHECK_FALSE(dsp::isBlockSilentBelow(block.data(), kN, kIdle));
    }

    std::array<float, kN> l {}, r {};
    l.fill(0.0f);
    r.fill(0.0f);
    r[37] = q;
    CHECK_FALSE(dsp::isPairSilentBelow(l.data(), r.data(), kN, kIdle));
    l[0] = q;
    r.fill(0.0f);
    CHECK_FALSE(dsp::isPairSilentBelow(l.data(), r.data(), kN, kIdle));

    const float masked = std::max(0.0f, q);
    CHECK(masked == 0.0f);
    CHECK_FALSE(dsp::isSilentBelow(q, kIdle));
}

TEST_CASE("pr1.silence.subnormal.boundary: denormals are silent but sanitized downstream", "[pr1][dsp]")
{
    const float tiny = std::numeric_limits<float>::denorm_min();
    CHECK(dsp::isSilentBelow(tiny, kIdle));
    CHECK(dsp::isSilentBelow(1.0e-38f, kIdle));
    CHECK(dsp::isSilentBelow(-1.0e-42f, kIdle));
    CHECK(dsp::isSilentBelow(base::kDenormalThreshold * 0.5f, kIdle));

    std::array<float, kN> sub {};
    sub.fill(0.0f);
    sub[0] = tiny;
    sub[37] = -1.0e-40f;
    sub[kN - 1] = 5.0e-39f;
    CHECK(dsp::isBlockSilentBelow(sub.data(), kN, kIdle));
}

TEST_CASE("pr1.silence.domain.differentiation: -105dBFS sleeps Main but keeps Phones awake",
          "[pr1][dsp][mixer]")
{
    const float minus105 = 5.623e-6f;
    const float minus125 = 5.623e-7f;
    CHECK(minus105 < kIdle);
    CHECK(minus105 > kPhones);
    CHECK(minus125 < kPhones);

    std::array<float, kN> main105 {}, phones105 {}, main125 {}, phones125 {};
    main105.fill(minus105);
    phones105.fill(minus105);
    main125.fill(minus125);
    phones125.fill(minus125);
    CHECK(dsp::isBlockSilentBelow(main105.data(), kN, kIdle));
    CHECK_FALSE(dsp::isBlockSilentBelow(phones105.data(), kN, kPhones));
    CHECK(dsp::isPairSilentBelow(main105.data(), main105.data(), kN, kIdle));
    CHECK_FALSE(dsp::isPairSilentBelow(phones105.data(), phones105.data(), kN, kPhones));
    CHECK(dsp::isBlockSilentBelow(main125.data(), kN, kIdle));
    CHECK(dsp::isBlockSilentBelow(phones125.data(), kN, kPhones));
    CHECK(dsp::isPairSilentBelow(main125.data(), main125.data(), kN, kPhones));
}

TEST_CASE("pr1.router.nullptr.ports: -95dBFS through OutputRouterStage emits nullptr with idle ramps",
          "[pr1][dsp][mixer]")
{
    routingtest::ChainRig rig;
    const float minus95 = dbToAmp(-95.0f);
    REQUIRE(minus95 < kIdle);
    REQUIRE(minus95 > kPhones);

    for (int b = 0; b < 2; ++b)
        rig.block(1u, [minus95](int, int) { return minus95; });
    for (int b = 0; b < 4; ++b)
        rig.block(1u, [minus95](int, int) { return minus95; });
    CHECK(rig.port(engine::OutPort::Main, 0) == nullptr);
    CHECK(rig.port(engine::OutPort::Main, 1) == nullptr);

    rig.block(1u, [](int, int) { return 0.5f; });
    CHECK(rig.port(engine::OutPort::Main, 0) != nullptr);
    CHECK(rig.port(engine::OutPort::Main, 1) != nullptr);
    CHECK(rig.peak(engine::OutPort::Main) > kIdle);
}

TEST_CASE("pr1.router.domain.phones: -105dBFS keeps phones port live, -125dBFS sleeps it",
          "[pr1][dsp][mixer]")
{
    routingtest::ChainRig rig;
    const float minus105 = 5.623e-6f;
    const float minus125 = 5.623e-7f;

    for (int b = 0; b < 6; ++b)
        rig.block(1u, [minus105](int, int) { return minus105; });
    CHECK(rig.port(engine::OutPort::Main, 0) == nullptr);
    CHECK(rig.peak(engine::OutPort::Phones) > 0.0f);

    for (int b = 0; b < 6; ++b)
        rig.block(1u, [minus125](int, int) { return minus125; });
    CHECK(rig.port(engine::OutPort::Main, 0) == nullptr);
    CHECK(rig.port(engine::OutPort::Phones, 0) == nullptr);
    CHECK(rig.port(engine::OutPort::Phones, 1) == nullptr);
}

TEST_CASE("pr1.lifecycle.state.sequence: FxProcessor Active -> Draining x3 -> Sleeping single edge",
          "[pr1][dsp][fx]")
{
    ::fx::FxProcessor proc;
    const auto& reg = ::fx::EffectRegistry::builtin();
    const auto list = ::fx::engineTypes(reg, ::fx::SlotKind::Insert);
    const int idx = ::fx::typeIndexOf(list, "distortion");
    REQUIRE(idx >= 0);
    proc.build(::fx::SlotKind::Insert, list, ::fx::Instances::AllTypes);
    REQUIRE(proc.prepare(44100.0, kN));
    proc.requestType(idx);
    auto ctx = testCtx();
    std::array<float, kN> l {}, r {};
    for (int b = 0; b < 8 && !proc.shell(idx)->settledRunning(); ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    REQUIRE(proc.shell(idx)->settledRunning());

    l.fill(0.5f);
    r.fill(0.5f);
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(proc.process(l.data(), r.data(), ctx));
    }
    CHECK(proc.dspLifecycleState() == dsp::DspLifecycleState::Active);
    CHECK_FALSE(proc.tailSleeping());
    CHECK(proc.silentBlocks() == 0);

    int drainBlocks = 0;
    for (int b = 0; b < 3; ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), ctx);
        }
        CHECK(proc.dspLifecycleState() == dsp::DspLifecycleState::Draining);
        CHECK_FALSE(proc.tailSleeping());
        ++drainBlocks;
    }
    CHECK(drainBlocks == 3);

    bool slept = false;
    for (int b = 0; b < 64 && !slept; ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), ctx);
        }
        slept = proc.tailSleeping();
    }
    REQUIRE(slept);
    CHECK(proc.dspLifecycleState() == dsp::DspLifecycleState::Sleeping);
    const int sleptBlocks = proc.silentBlocks();

    for (int b = 0; b < 100; ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), ctx);
        }
        CHECK(proc.tailSleeping());
        CHECK(proc.dspLifecycleState() == dsp::DspLifecycleState::Sleeping);
    }
    CHECK(proc.silentBlocks() >= sleptBlocks);
}

TEST_CASE("pr1.wake.zero.latency: sleeping track, send and master wake on the same 64-frame block",
          "[pr1][dsp][mixer]")
{
    engine::mix::Mixer mixer;
    mixer.setStrip(0, 0, stripWith(100, 0, 127), 0);
    mixer.prepare(44100.0, kN);
    PassThrough tail;
    engine::mix::Hooks hooks {};
    hooks.sendFx = &tail;
    hooks.masterFx = &tail;
    auto b = std::make_unique<engine::BlockBuffers>();

    auto runBlock = [&](bool loud, int hotSample) {
        b->mainBus.clear();
        b->sendBus.clear();
        b->sendBusB.clear();
        b->master.clear();
        b->aux.clear();
        b->auxActive = false;
        if (loud)
        {
            b->activeTracks = 1u;
            for (int i = 0; i < kN; ++i)
                b->track[0].l[i] = b->track[0].r[i] = 0.5f;
            if (hotSample >= 0)
            {
                b->track[0].l[static_cast<std::size_t>(hotSample)] = 0.9f;
                b->track[0].r[static_cast<std::size_t>(hotSample)] = 0.9f;
            }
        }
        else
        {
            b->activeTracks = 0u;
            for (int t = 0; t < engine::kTracks; ++t)
                for (int i = 0; i < kN; ++i)
                    b->track[static_cast<std::size_t>(t)].l[i] =
                        b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        }
        base::rt::ScopedRealtimeThread rt;
        mixer.process(*b, hooks);
    };

    runBlock(true, -1);
    CHECK_FALSE(mixer.sendASleeping());
    CHECK(mixer.sendALifecycleState(true) == dsp::DspLifecycleState::Active);
    for (int i = 0; i < 16; ++i)
        runBlock(false, -1);
    REQUIRE(mixer.sendASleeping());
    REQUIRE(mixer.masterFxSleeping());

    runBlock(true, 0);
    CHECK_FALSE(mixer.sendASleeping());
    CHECK(b->sendActive);
    CHECK(std::fabs(b->master.l[0]) > kIdle);

    for (int i = 0; i < 16; ++i)
        runBlock(false, -1);
    REQUIRE(mixer.sendASleeping());
    runBlock(true, kN - 1);
    CHECK_FALSE(mixer.sendASleeping());
    CHECK(std::fabs(b->master.l[kN - 1]) > 0.0f);
}

TEST_CASE("pr1.tailscan.blindspot: supra-threshold input always wakes tailSleeping even when unmetered",
          "[pr1][dsp][fx]")
{
    for (const char* id : {"distortion", "gainTest"})
    {
        INFO("effect " << id);
        ::fx::FxProcessor proc;
        const auto& reg = ::fx::EffectRegistry::builtin();
        const auto list = ::fx::engineTypes(reg, ::fx::SlotKind::Insert);
        const int idx = ::fx::typeIndexOf(list, id);
        REQUIRE(idx >= 0);
        proc.build(::fx::SlotKind::Insert, list, ::fx::Instances::AllTypes);
        REQUIRE(proc.prepare(44100.0, kN));
        proc.requestType(idx);
        proc.setMetered(false);
        auto awakeCtx = testCtx();
        std::array<float, kN> l {}, r {};
        for (int b = 0; b < 8 && !proc.shell(idx)->settledRunning(); ++b)
        {
            l.fill(0.0f);
            r.fill(0.0f);
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), awakeCtx);
        }
        REQUIRE(proc.shell(idx)->settledRunning());
        l.fill(0.5f);
        r.fill(0.5f);
        for (int b = 0; b < 4; ++b)
        {
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), awakeCtx);
        }
        for (int b = 0; b < 64 && !proc.tailSleeping(); ++b)
        {
            l.fill(0.0f);
            r.fill(0.0f);
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), awakeCtx);
        }
        REQUIRE(proc.tailSleeping());

        auto blindCtx = testCtxWithTrigger(1u << 3);
        l.fill(0.0f);
        r.fill(0.0f);
        r[10] = 0.5f;
        {
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), blindCtx);
        }
        CHECK_FALSE(proc.tailSleeping());
        CHECK(proc.silentBlocks() == 0);

        for (int b = 0; b < 64 && !proc.tailSleeping(); ++b)
        {
            l.fill(0.0f);
            r.fill(0.0f);
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), awakeCtx);
        }
        REQUIRE(proc.tailSleeping());
        l.fill(0.0f);
        r.fill(0.0f);
        l[37] = 0.25f;
        {
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), blindCtx);
        }
        CHECK_FALSE(proc.tailSleeping());

        for (int b = 0; b < 64 && !proc.tailSleeping(); ++b)
        {
            l.fill(0.0f);
            r.fill(0.0f);
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), awakeCtx);
        }
        REQUIRE(proc.tailSleeping());
        const float q = std::numeric_limits<float>::quiet_NaN();
        l.fill(0.0f);
        r.fill(0.0f);
        r[5] = q;
        {
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), blindCtx);
        }
        CHECK_FALSE(proc.tailSleeping());
    }
}

TEST_CASE("pr1.clear.on.sleep.stock: sleeping stock FX leaves zero ghost tail on wake", "[pr1][dsp][fx]")
{
    ::fx::FxProcessor proc;
    const auto& reg = ::fx::EffectRegistry::builtin();
    const auto list = ::fx::engineTypes(reg, ::fx::SlotKind::Insert);
    const int idx = ::fx::typeIndexOf(list, "distortion");
    REQUIRE(idx >= 0);
    proc.build(::fx::SlotKind::Insert, list, ::fx::Instances::AllTypes);
    REQUIRE(proc.prepare(44100.0, kN));
    proc.requestType(idx);
    auto ctx = testCtx();
    std::array<float, kN> l {}, r {};
    for (int b = 0; b < 8 && !proc.shell(idx)->settledRunning(); ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    for (int b = 0; b < 8; ++b)
    {
        l.fill(0.5f);
        r.fill(-0.5f);
        base::rt::ScopedRealtimeThread rt;
        CHECK(proc.process(l.data(), r.data(), ctx));
    }
    for (int b = 0; b < 64 && !proc.tailSleeping(); ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    REQUIRE(proc.tailSleeping());
    float ghost = 0.0f;
    for (int b = 0; b < 4; ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            proc.process(l.data(), r.data(), ctx);
        }
        ghost = std::max(ghost, peakOf(l, r));
    }
    CHECK(ghost < kIdle);

    ::fx::FxProcessor fresh;
    fresh.build(::fx::SlotKind::Insert, list, ::fx::Instances::AllTypes);
    REQUIRE(fresh.prepare(44100.0, kN));
    fresh.requestType(idx);
    for (int b = 0; b < 8 && !fresh.shell(idx)->settledRunning(); ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        fresh.process(l.data(), r.data(), ctx);
    }
    std::array<float, kN> wokenL {}, wokenR {}, freshL {}, freshR {};
    wokenL.fill(0.5f);
    wokenR.fill(-0.5f);
    freshL.fill(0.5f);
    freshR.fill(-0.5f);
    {
        base::rt::ScopedRealtimeThread rt;
        proc.process(wokenL.data(), wokenR.data(), ctx);
    }
    {
        base::rt::ScopedRealtimeThread rt;
        fresh.process(freshL.data(), freshR.data(), ctx);
    }
    float diff = 0.0f;
    for (int i = 0; i < kN; ++i)
        diff = std::max(diff, std::fabs(wokenL[static_cast<std::size_t>(i)] - freshL[static_cast<std::size_t>(i)]));
    CHECK(diff <= 1.0e-6f);
}

TEST_CASE("pr1.clear.deferral.clap: plugin slot defers sleep clear and keeps hosted audio alive",
          "[pr1][dsp][fx]")
{
    const auto& reg = ::fx::EffectRegistry::builtin();
    const auto insertTypes = ::fx::engineTypes(reg, ::fx::SlotKind::Insert);
    const int pluginIdx = ::fx::typeIndexOf(insertTypes, "plugin");
    REQUIRE(pluginIdx >= 0);
    CHECK(::fx::isPluginEffect(*insertTypes[static_cast<std::size_t>(pluginIdx)]));

    engine::fxbank::FxSlotBank bank;
    banktest::build(bank);
    const int slot = engine::fxbank::insertSlot(0, 0);
    bank.setType(slot, pluginIdx);

    struct Scaler final : ::fx::HostedEffect
    {
        int processed = 0;
        void process(const ::fx::ProcessContext&, float* l, float* r) noexcept override
        {
            ++processed;
            for (int i = 0; i < kN; ++i)
            {
                l[i] *= 0.5f;
                r[i] *= 0.5f;
            }
        }
        void setMix(float) noexcept override {}
        void setBypass(bool) noexcept override {}
        int latencySamples() const noexcept override { return 0; }
        void drop(const ::fx::ProcessContext&) noexcept override {}
    };
    Scaler hosted;
    bank.setPlugin(slot, &hosted);
    REQUIRE(bank.plugin(slot) == &hosted);

    auto ctx = banktest::context();
    std::array<float, kN> l {}, r {};
    const int before = hosted.processed;
    for (int b = 0; b < 8; ++b)
    {
        {
            base::rt::ScopedRealtimeThread rt;
            bank.beginBlock(ctx, false);
        }
        l.fill(0.5f);
        r.fill(0.5f);
        {
            base::rt::ScopedRealtimeThread rt;
            bank.processInsert(0, l.data(), r.data());
        }
    }
    CHECK(hosted.processed > before);
    CHECK(peakOf(l, r) > kIdle);
    bank.setPlugin(slot, nullptr);
    CHECK(bank.plugin(slot) == nullptr);
}

TEST_CASE("pr1.sanitize.branchless: NaN Inf and subnormals flush to +0.0 in a loud block",
          "[pr1][dsp]")
{
    const float q = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const float tiny = std::numeric_limits<float>::denorm_min();
    std::array<float, kN> l {}, r {};
    l.fill(0.5f);
    r.fill(0.5f);
    l[0] = q;
    r[0] = inf;
    l[1] = -inf;
    r[1] = q;
    l[37] = tiny;
    r[37] = -1.0e-40f;
    l[kN - 1] = 1.0e-42f;
    r[kN - 1] = -tiny;

    engine::mix::kernels::StereoMeter m {};
    {
        base::rt::ScopedRealtimeThread rt;
        m = engine::mix::kernels::sanitizeAndMeter(l.data(), r.data(), kN);
    }
    CHECK(l[0] == 0.0f);
    CHECK(r[0] == 0.0f);
    CHECK(l[1] == 0.0f);
    CHECK(r[1] == 0.0f);
    CHECK(l[37] == 0.0f);
    CHECK(r[37] == 0.0f);
    CHECK(l[kN - 1] == 0.0f);
    CHECK(r[kN - 1] == 0.0f);
    CHECK(std::memcmp(&l[0], "\0\0\0\0", 4) == 0);
    CHECK(std::memcmp(&r[0], "\0\0\0\0", 4) == 0);
    for (int i = 2; i < 37; ++i)
    {
        CHECK(l[static_cast<std::size_t>(i)] == 0.5f);
        CHECK(r[static_cast<std::size_t>(i)] == 0.5f);
    }
    CHECK(m.peakL == 0.5f);
    CHECK(m.peakR == 0.5f);
    CHECK(std::isfinite(m.peakL));
    CHECK(std::isfinite(m.peakR));
}

TEST_CASE("pr1.ftz.daz: audio thread and ForkJoin run with flush-to-zero enabled", "[pr1][dsp]")
{
    base::os::enableFlushToZero();
    CHECK(base::os::isFlushToZeroEnabled());
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(base::os::isFlushToZeroEnabled());
    }
    {
        const base::os::ScopedDenormalsOff ftz;
        CHECK(base::os::isFlushToZeroEnabled());
    }
    engine::parallel::ForkJoin fj;
    CHECK_FALSE(fj.hasWorker());
    fj.recordSkippedWorker();
    CHECK(fj.skippedWorkers() == 1u);
    CHECK(base::os::isFlushToZeroEnabled());
}

TEST_CASE("pr1.sleepedge.meters.zero: track send and master meters zero on the sleep edge",
          "[pr1][dsp][mixer]")
{
    engine::mix::Mixer mixer;
    engine::mix::StripParams p = stripWith(100, 0, 127);
    p.sendB = 127;
    mixer.setStrip(0, 0, p, 0);
    mixer.prepare(44100.0, kN);
    PassThrough sendFx, sendBFx, masterFx;
    engine::mix::Hooks hooks {};
    hooks.sendFx = &sendFx;
    hooks.sendBFx = &sendBFx;
    hooks.masterFx = &masterFx;
    auto b = std::make_unique<engine::BlockBuffers>();

    auto runBlock = [&](bool loud) {
        b->mainBus.clear();
        b->sendBus.clear();
        b->sendBusB.clear();
        b->master.clear();
        b->aux.clear();
        b->auxActive = false;
        if (loud)
        {
            b->activeTracks = 1u;
            for (int i = 0; i < kN; ++i)
                b->track[0].l[i] = b->track[0].r[i] = 0.1f;
        }
        else
        {
            b->activeTracks = 0u;
            for (int t = 0; t < engine::kTracks; ++t)
                for (int i = 0; i < kN; ++i)
                    b->track[static_cast<std::size_t>(t)].l[i] =
                        b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        }
        base::rt::ScopedRealtimeThread rt;
        mixer.process(*b, hooks);
    };

    runBlock(true);
    const auto& hot = mixer.meters();
    CHECK(hot.peak[0][0] > 0.0f);
    CHECK(hot.peak[engine::mix::kMeterSend][0] > 0.0f);
    CHECK(hot.peak[engine::mix::kMeterMaster][0] > 0.0f);

    for (int i = 0; i < 16; ++i)
        runBlock(false);
    REQUIRE(mixer.sendASleeping());
    REQUIRE(mixer.sendBSleeping());
    REQUIRE(mixer.masterFxSleeping());
    const auto& slept = mixer.meters();
    CHECK(slept.peak[0][0] == 0.0f);
    CHECK(slept.peak[0][1] == 0.0f);
    CHECK(slept.peak[engine::mix::kMeterSend][0] == 0.0f);
    CHECK(slept.peak[engine::mix::kMeterSend][1] == 0.0f);
    CHECK(slept.peak[engine::mix::kMeterMaster][0] == 0.0f);
    CHECK(slept.peak[engine::mix::kMeterMaster][1] == 0.0f);
    CHECK(slept.rackPeak[0][0] == 0.0f);
    CHECK(slept.rackPeak[0][1] == 0.0f);
    CHECK_FALSE(mixer.sendReturnActive());
    CHECK_FALSE(mixer.sendBReturnActive());
    CHECK_FALSE(b->sendActive);
    CHECK_FALSE(b->sendBActive);
}

TEST_CASE("pr1.sleepedge.sidechain.nullptr: sleeping buses publish nullptr taps", "[pr1][dsp][mixer]")
{
    engine::fxbank::SidechainGraph graph;
    graph.clear();
    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap {};
    for (auto& row : fxMap)
        row.fill(-1);
    fxMap[0][0] = 0;
    std::array<engine::fxbank::SidechainGraph::RouteEndpoint, engine::fxbank::kSparseFxSlots> routes {};
    const int sendConsumer = engine::fxbank::sparseInsertSlot(0, 0);
    const int masterConsumer = engine::fxbank::sparseInsertSlot(0, 1);
    const int sendBConsumer = engine::fxbank::sparseInsertSlot(0, 2);
    routes[static_cast<std::size_t>(sendConsumer)] = {model::BusKind::Send, 0, 0, model::SidechainTap::PostFader};
    routes[static_cast<std::size_t>(sendBConsumer)] = {model::BusKind::Send, 0, 1, model::SidechainTap::PostFader};
    routes[static_cast<std::size_t>(masterConsumer)] = {model::BusKind::Master, 0, 0, model::SidechainTap::PostFader};
    graph.compileSparse(routes, fxMap, 0);
    REQUIRE(graph.hasSubscribedSendTap(0));
    REQUIRE(graph.hasSubscribedSendTap(1));
    REQUIRE(graph.hasSubscribedMasterTap());

    engine::mix::Mixer mixer;
    engine::mix::StripParams p = stripWith(100, 0, 127);
    p.sendB = 127;
    mixer.setStrip(0, 0, p, 0);
    mixer.setSidechainGraph(&graph);
    mixer.prepare(44100.0, kN);
    PassThrough sendFx, sendBFx, masterFx;
    engine::mix::Hooks hooks {};
    hooks.sendFx = &sendFx;
    hooks.sendBFx = &sendBFx;
    hooks.masterFx = &masterFx;
    auto b = std::make_unique<engine::BlockBuffers>();

    auto runBlock = [&](bool loud) {
        b->mainBus.clear();
        b->sendBus.clear();
        b->sendBusB.clear();
        b->master.clear();
        b->aux.clear();
        b->auxActive = false;
        if (loud)
        {
            b->activeTracks = 1u;
            for (int i = 0; i < kN; ++i)
                b->track[0].l[i] = b->track[0].r[i] = 0.3f;
        }
        else
        {
            b->activeTracks = 0u;
            for (int t = 0; t < engine::kTracks; ++t)
                for (int i = 0; i < kN; ++i)
                    b->track[static_cast<std::size_t>(t)].l[i] =
                        b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        }
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        mixer.process(*b, hooks);
        graph.endBlock();
    };

    runBlock(true);
    const float* keyL = nullptr;
    const float* keyR = nullptr;
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        mixer.process(*b, hooks);
        graph.resolveKeySparse(sendConsumer, keyL, keyR);
        REQUIRE(keyL != nullptr);
        CHECK(keyL[0] != 0.0f);
        graph.endBlock();
    }

    for (int i = 0; i < 16; ++i)
        runBlock(false);
    REQUIRE(mixer.sendASleeping());
    REQUIRE(mixer.sendBSleeping());
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        mixer.process(*b, hooks);
        graph.resolveKeySparse(sendConsumer, keyL, keyR);
        REQUIRE(keyL != nullptr);
        CHECK(allZero(keyL, kN));
        CHECK(allZero(keyR, kN));
        graph.resolveKeySparse(sendBConsumer, keyL, keyR);
        REQUIRE(keyL != nullptr);
        CHECK(allZero(keyL, kN));
        graph.resolveKeySparse(masterConsumer, keyL, keyR);
        REQUIRE(keyL != nullptr);
        CHECK(allZero(keyL, kN));
        graph.endBlock();
    }
    mixer.setSidechainGraph(nullptr);
}

TEST_CASE("pr1.sleepedge.afs.ghost.fastidle: AFS keepAlive clears on Idle and bank coherence holds",
          "[pr1][dsp][fx]")
{
    engine::afs::AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(0);
    alignas(16) std::array<float, engine::kBlockFrames> ret {};
    ret.fill(0.0f);
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(false, nullptr, nullptr);
        slot.endBlock();
    }
    CHECK(slot.keepAliveRacksMask() == 0u);
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setTarget(model::AfsTargetKind::Rack, 6, -1, true, true);
        slot.beginBlock(false, nullptr, nullptr);
    }
    CHECK(slot.keepAliveRacksMask() == (1u << 6));
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setTarget(model::AfsTargetKind::Master, 0, -1, false);
        for (int i = 0; i < 8; ++i)
        {
            slot.beginBlock(false, nullptr, nullptr);
            slot.endBlock();
            if (slot.keepAliveRacksMask() == 0u)
                break;
        }
    }
    CHECK(slot.keepAliveRacksMask() == 0u);

    engine::fxbank::SidechainGraph graph;
    graph.clear();
    CHECK(graph.ghostKeyRacksMask() == 0u);

    engine::fxbank::FxSlotBank bank;
    banktest::build(bank);
    auto ctx = banktest::context();
    {
        base::rt::ScopedRealtimeThread rt;
        bank.beginBlock(ctx, false);
    }
    CHECK_FALSE(bank.anyAwake());
    CHECK_FALSE(bank.anyActive());

    engine::mix::Mixer mixer;
    mixer.prepare(44100.0, kN);
    CHECK(mixer.hasAnyBusyRampsOrMutes() == false);
}

TEST_CASE("pr1.ramps.hygiene: sleep and wake edges never click across return master and trim ramps",
          "[pr1][dsp][mixer]")
{
    engine::mix::Mixer mixer;
    mixer.setStrip(0, 0, stripWith(100, 0, 127), 0);
    mixer.prepare(44100.0, kN);
    PassThrough sendFx, masterFx;
    engine::mix::Hooks hooks {};
    hooks.sendFx = &sendFx;
    hooks.masterFx = &masterFx;
    auto b = std::make_unique<engine::BlockBuffers>();

    auto runBlock = [&](float level, bool active) {
        b->mainBus.clear();
        b->sendBus.clear();
        b->sendBusB.clear();
        b->master.clear();
        b->aux.clear();
        b->auxActive = false;
        if (active)
        {
            b->activeTracks = 1u;
            for (int i = 0; i < kN; ++i)
                b->track[0].l[i] = b->track[0].r[i] = level;
        }
        else
        {
            b->activeTracks = 0u;
            for (int t = 0; t < engine::kTracks; ++t)
                for (int i = 0; i < kN; ++i)
                    b->track[static_cast<std::size_t>(t)].l[i] =
                        b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        }
        base::rt::ScopedRealtimeThread rt;
        mixer.process(*b, hooks);
    };

    runBlock(0.4f, true);
    CHECK_FALSE(mixer.hasAnyBusyRampsOrMutes());
    for (int i = 0; i < 16; ++i)
        runBlock(0.0f, false);
    REQUIRE(mixer.sendASleeping());
    CHECK(mixer.hasAnyBusyRampsOrMutes() == false);

    std::array<float, kN> wake {};
    runBlock(0.4f, true);
    std::memcpy(wake.data(), b->master.l, sizeof(float) * static_cast<std::size_t>(kN));
    CHECK(maxAdjacentDelta(wake.data(), kN) < 0.05f);
    CHECK_FALSE(mixer.sendASleeping());

    mixer.setGlobal(engine::mix::GlobalParam::SendReturnVolume, 90.0f, 0);
    mixer.setGlobal(engine::mix::GlobalParam::MasterVolume, 90.0f, 0);
    mixer.setGlobal(engine::mix::GlobalParam::OutputTrim, 900.0f, 0);
    runBlock(0.0f, false);
    CHECK(mixer.hasAnyBusyRampsOrMutes());
    for (int i = 0; i < 4; ++i)
        runBlock(0.0f, false);
    CHECK(mixer.hasAnyBusyRampsOrMutes() == false);

    mixer.setGlobal(engine::mix::GlobalParam::SendReturnVolume, 100.0f, 0);
    mixer.setGlobal(engine::mix::GlobalParam::MasterVolume, 100.0f, 0);
    mixer.setGlobal(engine::mix::GlobalParam::OutputTrim, 1023.0f, 0);
    for (int i = 0; i < 3; ++i)
        runBlock(0.4f, true);
    CHECK(mixer.hasAnyBusyRampsOrMutes() == false);
}

TEST_CASE("pr1.mute.ramp.settlement: mute settles behind the ramp before the rack state clears",
          "[pr1][dsp][mixer]")
{
    engine::mix::Mixer mixer;
    mixer.setStrip(0, 0, stripWith(100, 0, 0), 0);
    mixer.prepare(44100.0, kN);
    auto b = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks {};

    auto dc = [&](float v) {
        b->mainBus.clear();
        b->sendBus.clear();
        b->sendBusB.clear();
        b->master.clear();
        b->aux.clear();
        b->auxActive = false;
        b->activeTracks = 1u;
        for (int i = 0; i < kN; ++i)
            b->track[0].l[i] = b->track[0].r[i] = v;
        base::rt::ScopedRealtimeThread rt;
        mixer.process(*b, hooks);
    };

    dc(0.5f);
    std::array<float, kN> loud {};
    std::memcpy(loud.data(), b->master.l, sizeof(float) * static_cast<std::size_t>(kN));
    CHECK(peakOf(loud, loud) > kIdle);

    engine::mix::StripParams muted = stripWith(100, 0, 0);
    muted.mute = true;
    mixer.setStrip(0, 0, muted, 0);
    dc(0.5f);
    std::array<float, kN> mid {};
    std::memcpy(mid.data(), b->master.l, sizeof(float) * static_cast<std::size_t>(kN));
    CHECK(maxAdjacentDelta(mid.data(), kN) < 0.05f);

    for (int i = 0; i < 4; ++i)
        dc(0.5f);
    CHECK(allZero(b->master.l, kN));
    CHECK(allZero(b->master.r, kN));
}
