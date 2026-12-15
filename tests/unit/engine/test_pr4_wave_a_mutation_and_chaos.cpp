// PR-4 Wave-A mutation-kill and chaos certification (SoD: tests only, no src changes).
// Kills surviving L4 mutants M-DSP-02/03/06/07/08/09/10/13 and covers Wave-A chaos storms.
// 100% executable compiled-symbol assertions, zero source-text grep, zero placeholders.
#include "base/Limits.h"
#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/BlockOps.h"
#include "dsp/SampleBuffer.h"
#include "dsp/Vec.h"
#include "engine/Block.h"
#include "engine/BlockBuffers.h"
#include "engine/Engine.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/mix/Mixer.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/voice/PreviewVoice.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/EffectBase.h"
#include "fx/FxProcessor.h"
#include "fx/effects/Plugin.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr float kIdle = base::kIdleSleepThreshold;
constexpr float kPhones = base::kPhonesSleepThreshold;

float dbToAmp(float db)
{
    return std::pow(10.0f, db / 20.0f);
}

::fx::ProcessContext awakeCtx()
{
    ::fx::ProcessContext c{44100.0, 120.0, true, 0u, {}, 0};
    c.triggerOffset.fill(-1);
    return c;
}

float peakOf(const float* x, int n)
{
    float m = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float a = std::fabs(x[i]);
        if (a > m)
            m = a;
    }
    return m;
}

float peakPair(const float* l, const float* r, int n)
{
    return std::max(peakOf(l, n), peakOf(r, n));
}

float maxAdjacentDelta(const float* x, int n)
{
    float m = 0.0f;
    for (int i = 1; i < n; ++i)
        m = std::max(m, std::fabs(x[i] - x[i - 1]));
    return m;
}

bool allZero(const float* x, int n)
{
    for (int i = 0; i < n; ++i)
        if (x[i] != 0.0f)
            return false;
    return true;
}

bool allFinite(const float* x, int n)
{
    for (int i = 0; i < n; ++i)
        if (!std::isfinite(x[i]))
            return false;
    return true;
}

engine::mix::StripParams stripWith(int volume, int pan, int send)
{
    engine::mix::StripParams p;
    p.volume = static_cast<std::uint8_t>(volume);
    p.pan = static_cast<std::int8_t>(pan);
    p.send = static_cast<std::uint8_t>(send);
    return p;
}

struct CountingClear final : ::fx::EffectBase
{
    int resetCount = 0;
    int clearOptionCount = 0;
    void prepare(double, int) override {}
    void reset() noexcept override { ++resetCount; }
    void setParam(int, float) noexcept override {}
    void setOption(int which, int v) noexcept override
    {
        if (which == ::fx::kClearState && v != 0)
            ++clearOptionCount;
    }
    void process(float*, float*, const ::fx::ProcessContext&) noexcept override {}
};

struct Minus95SendTail final : engine::mix::BusInsert
{
    bool tail = false;
    float loud = 0.5f;
    float quiet = 0.0f;
    void process(float* l, float* r) noexcept override
    {
        const float v = tail ? quiet : loud;
        for (int i = 0; i < kN; ++i)
            l[i] = r[i] = v;
    }
};

struct Minus95MasterTail final : engine::mix::BusInsert
{
    bool tail = false;
    float loud = 0.5f;
    float quiet = 0.0f;
    void process(float* l, float* r) noexcept override
    {
        const float v = tail ? quiet : loud;
        for (int i = 0; i < kN; ++i)
            l[i] = r[i] = v;
    }
};

struct PassThrough final : engine::mix::BusInsert
{
    void process(float*, float*) noexcept override {}
};

dsp::SampleBuffer* makeDcBuffer(float dc, std::int64_t frames = 44100)
{
    auto* buf = dsp::allocateSampleBuffer(frames, 1, 44100.0);
    if (buf == nullptr)
        return nullptr;
    float* ch = dsp::writableChannel(buf, 0);
    for (std::int64_t i = 0; i < frames; ++i)
        ch[i] = dc;
    return buf;
}
} // namespace

TEST_CASE("pr4.dsp02.qnan.never.sleeps.tail.even.when.tail.candidate", "[pr4][dsp]")
{
    base::os::enableFlushToZero();
    ::fx::FxProcessor proc;
    const auto& reg = ::fx::EffectRegistry::builtin();
    const auto list = ::fx::engineTypes(reg, ::fx::SlotKind::Insert);
    const int idx = ::fx::typeIndexOf(list, "distortion");
    REQUIRE(idx >= 0);
    proc.build(::fx::SlotKind::Insert, list, ::fx::Instances::AllTypes);
    REQUIRE(proc.prepare(44100.0, kN));
    proc.setMetered(false);
    proc.requestType(idx);
    auto ctx = awakeCtx();
    std::array<float, kN> l{}, r{};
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
    for (int b = 0; b < 4; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    CHECK_FALSE(proc.tailSleeping());
    CHECK(proc.silentBlocks() == 0);
    for (int b = 0; b < 64 && !proc.tailSleeping(); ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    REQUIRE(proc.tailSleeping());
    const float q = std::numeric_limits<float>::quiet_NaN();
    l.fill(0.0f);
    r.fill(0.0f);
    r[5] = q;
    {
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    CHECK_FALSE(proc.tailSleeping());
    CHECK(proc.silentBlocks() <= 1);
    for (int b = 0; b < 64 && !proc.tailSleeping(); ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    REQUIRE(proc.tailSleeping());
    l.fill(q);
    r.fill(0.0f);
    {
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    CHECK_FALSE(proc.tailSleeping());
    CHECK(proc.silentBlocks() <= 1);
    l.fill(0.0f);
    r.fill(0.0f);
    l[0] = q;
    r[kN - 1] = q;
    {
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    CHECK_FALSE(proc.tailSleeping());
}

TEST_CASE("pr4.dsp03.plugin.deferral.no.sync.clear.on.sleep.or.behind.mute", "[pr4][dsp][fx]")
{
    base::os::enableFlushToZero();
    const auto& reg = ::fx::EffectRegistry::builtin();
    const auto list = ::fx::engineTypes(reg, ::fx::SlotKind::Insert);
    const int pluginIdx = ::fx::typeIndexOf(list, "plugin");
    REQUIRE(pluginIdx >= 0);
    REQUIRE(::fx::isPluginEffect(*list[static_cast<std::size_t>(pluginIdx)]));
    ::fx::FxProcessor proc;
    proc.build(::fx::SlotKind::Insert, list, ::fx::Instances::OnDemand);
    REQUIRE(proc.prepare(44100.0, kN));
    auto* raw = new CountingClear();
    raw->prepare(44100.0, kN);
    {
        base::rt::ScopedRealtimeThread rt;
        [[maybe_unused]] const std::size_t before = base::rt::violationCount();
        ::fx::EffectBase* leaked = proc.adopt(pluginIdx, raw);
        CHECK(leaked == nullptr);
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == before);
#endif
    }
    proc.requestType(pluginIdx);
    auto ctx = awakeCtx();
    std::array<float, kN> l{}, r{};
    for (int b = 0; b < 12 && !proc.shell(pluginIdx)->settledRunning(); ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    REQUIRE(proc.shell(pluginIdx)->settledRunning());
    l.fill(0.5f);
    r.fill(0.5f);
    for (int b = 0; b < 4; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    const int baseResets = raw->resetCount;
    const int baseClearOpts = raw->clearOptionCount;
    CHECK(baseResets >= 1);
    for (int b = 0; b < 80 && !proc.tailSleeping(); ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        proc.process(l.data(), r.data(), ctx);
    }
    REQUIRE(proc.tailSleeping());
    CHECK(raw->resetCount == baseResets);
    CHECK(raw->clearOptionCount == baseClearOpts);
    {
        base::rt::ScopedRealtimeThread rt;
        proc.clearBehindMute();
    }
    CHECK(raw->resetCount == baseResets);
    CHECK(raw->clearOptionCount == baseClearOpts);
    CHECK(proc.tailSleeping());
}

TEST_CASE("pr4.dsp06.codecgroup.s16.s24.silence.and.nullptr.wire", "[pr4][dsp]")
{
    const float minus105 = 5.623e-6f;
    const float minus125 = 5.623e-7f;
    CHECK(kIdle == Catch::Approx(3.16227766e-5f).margin(1e-12f));
    CHECK(kPhones == Catch::Approx(1.0e-6f).margin(1e-12f));
    std::array<float, kN> s16quiet{}, s16loud{}, s24quiet{}, s24loud{};
    s16quiet.fill(dbToAmp(-90.001f));
    s16loud.fill(dbToAmp(-89.999f));
    s24quiet.fill(dbToAmp(-120.001f));
    s24loud.fill(dbToAmp(-119.999f));
    CHECK(dsp::isBlockSilentBelow(s16quiet.data(), kN, kIdle));
    CHECK_FALSE(dsp::isBlockSilentBelow(s16loud.data(), kN, kIdle));
    CHECK(dsp::isBlockSilentBelow(s24quiet.data(), kN, kPhones));
    CHECK_FALSE(dsp::isBlockSilentBelow(s24loud.data(), kN, kPhones));
    CHECK(dsp::isPairSilentBelow(nullptr, nullptr, kN, kIdle));
    CHECK(dsp::isPairSilentBelow(nullptr, nullptr, kN, kPhones));
    CHECK(dsp::isBlockSilentBelow(nullptr, kN, kIdle));
    CHECK(dsp::isBlockSilentBelow(nullptr, kN, kPhones));
    std::array<float, kN> silent{}, loud{};
    silent.fill(0.0f);
    loud.fill(0.5f);
    CHECK(dsp::isPairSilentBelow(silent.data(), nullptr, kN, kIdle));
    CHECK(dsp::isPairSilentBelow(nullptr, silent.data(), kN, kIdle));
    CHECK_FALSE(dsp::isPairSilentBelow(loud.data(), nullptr, kN, kIdle));
    CHECK_FALSE(dsp::isPairSilentBelow(nullptr, loud.data(), kN, kIdle));
    CHECK(dsp::isPairSilentBelow(silent.data(), nullptr, kN, kPhones));
    CHECK(dsp::isPairSilentBelow(nullptr, silent.data(), kN, kPhones));
    CHECK_FALSE(dsp::isPairSilentBelow(loud.data(), nullptr, kN, kPhones));
    std::array<float, kN> b105{}, b125{};
    b105.fill(minus105);
    b125.fill(minus125);
    CHECK(dsp::isBlockSilentBelow(b105.data(), kN, kIdle));
    CHECK_FALSE(dsp::isBlockSilentBelow(b105.data(), kN, kPhones));
    CHECK(dsp::isPairSilentBelow(b105.data(), b105.data(), kN, kIdle));
    CHECK_FALSE(dsp::isPairSilentBelow(b105.data(), b105.data(), kN, kPhones));
    CHECK(dsp::isBlockSilentBelow(b125.data(), kN, kIdle));
    CHECK(dsp::isBlockSilentBelow(b125.data(), kN, kPhones));
    CHECK(dsp::isPairSilentBelow(b125.data(), b125.data(), kN, kPhones));
}

TEST_CASE("pr4.dsp07.sendab.minus95.holdout.meters.then.sleepedge.zero.with.taps", "[pr4][dsp][mixer]")
{
    base::os::enableFlushToZero();
    const float minus95 = dbToAmp(-95.0f);
    REQUIRE(minus95 < kIdle);
    REQUIRE(minus95 > kPhones);
    for (int bus = 0; bus < 2; ++bus)
    {
        INFO("send bus " << bus);
        engine::mix::Mixer mixer;
        mixer.setStrip(0, 0, stripWith(100, 0, 127), 0);
        engine::mix::StripParams p1 = stripWith(100, 0, 0);
        p1.sendB = 127;
        mixer.setStrip(0, 1, p1, 0);
        engine::fxbank::SidechainGraph graph;
        graph.clear();
        std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap{};
        for (auto& row : fxMap)
            row.fill(-1);
        fxMap[0][0] = 0;
        fxMap[0][1] = 1;
        fxMap[0][2] = 2;
        fxMap[0][3] = 3;
        std::array<engine::fxbank::SidechainGraph::RouteEndpoint, engine::fxbank::kSparseFxSlots> routes{};
        const int cPreA = engine::fxbank::sparseInsertSlot(0, 0);
        const int cPostA = engine::fxbank::sparseInsertSlot(0, 1);
        const int cPreB = engine::fxbank::sparseInsertSlot(0, 2);
        const int cPostB = engine::fxbank::sparseInsertSlot(0, 3);
        routes[static_cast<std::size_t>(cPreA)] = {model::BusKind::Send, 0, 0, model::SidechainTap::PreFader};
        routes[static_cast<std::size_t>(cPostA)] = {model::BusKind::Send, 0, 0, model::SidechainTap::PostInsert};
        routes[static_cast<std::size_t>(cPreB)] = {model::BusKind::Send, 0, 1, model::SidechainTap::PreFader};
        routes[static_cast<std::size_t>(cPostB)] = {model::BusKind::Send, 0, 1, model::SidechainTap::PostInsert};
        graph.compileSparse(routes, fxMap, 0);
        REQUIRE(graph.hasSubscribedSendTap(0));
        REQUIRE(graph.hasSubscribedSendTap(1));
        mixer.setSidechainGraph(&graph);
        mixer.prepare(44100.0, kN);
        Minus95SendTail sendA, sendB;
        sendA.quiet = minus95;
        sendB.quiet = minus95;
        engine::mix::Hooks hooks{};
        hooks.sendFx = &sendA;
        hooks.sendBFx = &sendB;
        auto b = std::make_unique<engine::BlockBuffers>();
        auto runLoud = [&] {
            b->mainBus.clear();
            b->sendBus.clear();
            b->sendBusB.clear();
            b->master.clear();
            b->aux.clear();
            b->auxActive = false;
            b->activeTracks = 1u;
            for (int i = 0; i < kN; ++i)
                b->track[0].l[i] = b->track[0].r[i] = 0.5f;
            for (int t = 1; t < engine::kTracks; ++t)
                for (int i = 0; i < kN; ++i)
                    b->track[static_cast<std::size_t>(t)].l[i] = b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            mixer.process(*b, hooks);
            graph.endBlock();
        };
        auto runTail = [&] {
            b->mainBus.clear();
            b->sendBus.clear();
            b->sendBusB.clear();
            b->master.clear();
            b->aux.clear();
            b->auxActive = false;
            b->activeTracks = 0u;
            for (int t = 0; t < engine::kTracks; ++t)
                for (int i = 0; i < kN; ++i)
                    b->track[static_cast<std::size_t>(t)].l[i] = b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            mixer.process(*b, hooks);
            graph.endBlock();
        };
        runLoud();
        CHECK_FALSE(mixer.sendASleeping());
        CHECK_FALSE(mixer.sendBSleeping());
        sendA.tail = true;
        sendB.tail = true;
        runTail();
        CHECK_FALSE(mixer.sendASleeping());
        CHECK_FALSE(mixer.sendBSleeping());
        CHECK(mixer.meters().peak[engine::mix::kMeterSend][0] > 0.0f);
        CHECK(mixer.sendBReturnActive());
        CHECK(b->sendBActive);
        runTail();
        CHECK_FALSE(mixer.sendASleeping());
        CHECK(mixer.meters().peak[engine::mix::kMeterSend][0] > 0.0f);
        runTail();
        runTail();
        REQUIRE(mixer.sendASleeping());
        REQUIRE(mixer.sendBSleeping());
        CHECK(mixer.meters().peak[engine::mix::kMeterSend][0] == 0.0f);
        CHECK(mixer.meters().peak[engine::mix::kMeterSend][1] == 0.0f);
        CHECK_FALSE(mixer.sendReturnActive());
        CHECK_FALSE(mixer.sendBReturnActive());
        const float* kl = nullptr;
        const float* kr = nullptr;
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            mixer.process(*b, hooks);
            graph.resolveKeySparse(cPreA, kl, kr);
            REQUIRE(kl != nullptr);
            CHECK(allZero(kl, kN));
            CHECK(allZero(kr, kN));
            graph.resolveKeySparse(cPostA, kl, kr);
            REQUIRE(kl != nullptr);
            CHECK(allZero(kl, kN));
            graph.resolveKeySparse(cPreB, kl, kr);
            REQUIRE(kl != nullptr);
            CHECK(allZero(kl, kN));
            graph.resolveKeySparse(cPostB, kl, kr);
            REQUIRE(kl != nullptr);
            CHECK(allZero(kl, kN));
            graph.endBlock();
        }
        mixer.setSidechainGraph(nullptr);
    }
}

TEST_CASE("pr4.dsp08.master.minus95.holdout.meter.then.sleepedge.zero", "[pr4][dsp][mixer]")
{
    base::os::enableFlushToZero();
    const float minus95 = dbToAmp(-95.0f);
    REQUIRE(minus95 < kIdle);
    engine::mix::Mixer mixer;
    mixer.setStrip(0, 0, stripWith(100, 0, 0), 0);
    mixer.prepare(44100.0, kN);
    Minus95MasterTail tail;
    tail.quiet = minus95;
    engine::mix::Hooks hooks{};
    hooks.masterFx = &tail;
    auto b = std::make_unique<engine::BlockBuffers>();
    auto runLoud = [&] {
        b->mainBus.clear();
        b->sendBus.clear();
        b->sendBusB.clear();
        b->master.clear();
        b->aux.clear();
        b->auxActive = false;
        b->activeTracks = 1u;
        for (int i = 0; i < kN; ++i)
            b->track[0].l[i] = b->track[0].r[i] = 0.5f;
        for (int t = 1; t < engine::kTracks; ++t)
            for (int i = 0; i < kN; ++i)
                b->track[static_cast<std::size_t>(t)].l[i] = b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        base::rt::ScopedRealtimeThread rt;
        mixer.process(*b, hooks);
    };
    auto runTail = [&] {
        b->mainBus.clear();
        b->sendBus.clear();
        b->sendBusB.clear();
        b->master.clear();
        b->aux.clear();
        b->auxActive = false;
        b->activeTracks = 0u;
        for (int t = 0; t < engine::kTracks; ++t)
            for (int i = 0; i < kN; ++i)
                b->track[static_cast<std::size_t>(t)].l[i] = b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        base::rt::ScopedRealtimeThread rt;
        mixer.process(*b, hooks);
    };
    runLoud();
    CHECK_FALSE(mixer.masterFxSleeping());
    CHECK(mixer.meters().peak[engine::mix::kMeterMaster][0] > 0.0f);
    tail.tail = true;
    runTail();
    CHECK_FALSE(mixer.masterFxSleeping());
    CHECK(mixer.meters().peak[engine::mix::kMeterMaster][0] > 0.0f);
    runTail();
    CHECK(mixer.meters().peak[engine::mix::kMeterMaster][0] > 0.0f);
    runTail();
    runTail();
    REQUIRE(mixer.masterFxSleeping());
    CHECK(mixer.meters().peak[engine::mix::kMeterMaster][0] == 0.0f);
    CHECK(mixer.meters().peak[engine::mix::kMeterMaster][1] == 0.0f);
}

TEST_CASE("pr4.dsp09.afs.keepalive.zero.lag.same.block.beginblock.first", "[pr4][dsp][afs]")
{
    base::os::enableFlushToZero();
    engine::afs::AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(0);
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
    CHECK(slot.keepAliveRacksMask() != 0u);
    const std::uint16_t staleInit = 0;
    std::uint16_t stale = staleInit;
    std::uint16_t fresh = 0;
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setTarget(model::AfsTargetKind::Master, 0, -1, false);
        for (int i = 0; i < 12; ++i)
        {
            stale = slot.keepAliveRacksMask();
            slot.beginBlock(false, nullptr, nullptr);
            fresh = slot.keepAliveRacksMask();
            slot.endBlock();
            if (stale != 0u && fresh == 0u)
                break;
        }
    }
    (void)staleInit;
    CHECK(fresh == 0u);
    CHECK(stale != 0u);
    {
        base::rt::ScopedRealtimeThread rt;
        [[maybe_unused]] const std::size_t before = base::rt::violationCount();
        slot.beginBlock(false, nullptr, nullptr);
        CHECK(slot.keepAliveRacksMask() == 0u);
        slot.endBlock();
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == before);
#endif
    }
}

TEST_CASE("pr4.dsp10.engine.fastidle.with.sleeping.fx.skips.forkjoin", "[pr4][dsp][engine]")
{
    base::os::enableFlushToZero();
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg;
    cfg.sampleRate = 44100.0;
    e->prepare(cfg);
    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (!fj.hasWorker())
        std::this_thread::yield();
    e->setForkJoin(&fj);
    const auto& reg = ::fx::EffectRegistry::builtin();
    const auto insertTypes = ::fx::engineTypes(reg, ::fx::SlotKind::Insert);
    const int distIdx = ::fx::typeIndexOf(insertTypes, "distortion");
    REQUIRE(distIdx >= 0);
    REQUIRE(e->fx().allocateTrackChain(0, 0) >= 0);
    REQUIRE(e->fx().setTrackType(0, 0, 0, distIdx));
    auto fxCtx = awakeCtx();
    std::array<float, kN> l{}, r{};
    for (int b = 0; b < 8; ++b)
    {
        l.fill(0.5f);
        r.fill(0.5f);
        base::rt::ScopedRealtimeThread rt;
        e->fx().beginBlock(fxCtx, false);
        e->fx().processTrackChain(0, 0, l.data(), r.data());
    }
    for (int b = 0; b < 80; ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        e->fx().beginBlock(fxCtx, false);
        e->fx().processTrackChain(0, 0, l.data(), r.data());
        const int p = engine::fxbank::sparseInsertSlot(e->fx().trackChainFor(0, 0), 0);
        if (e->fx().physicalSlot(p).tailSleeping())
            break;
    }
    const int chain = e->fx().trackChainFor(0, 0);
    REQUIRE(chain >= 0);
    const int phys = engine::fxbank::sparseInsertSlot(chain, 0);
    CHECK(e->fx().physicalSlot(phys).tailSleeping());
    CHECK(e->fx().anyActive());
    CHECK_FALSE(e->fx().anyAwake());
    for (int b = 0; b < base::kIdleSleepHoldBlocks + 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }
    REQUIRE(e->sleepingRacksMask() == 0xFFFFu);
    CHECK(e->fx().anyActive());
    CHECK_FALSE(e->fx().anyAwake());
    CHECK_FALSE(e->mixer().hasActiveAudio());
    CHECK(e->buffers().activeScenesMask == 0u);
    const std::uint64_t forksBefore = fj.forks();
    const std::uint64_t skipsBefore = fj.skippedWorkers();
    for (int b = 0; b < 4; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }
    CHECK(fj.skippedWorkers() > skipsBefore);
    CHECK(fj.forks() == forksBefore);
    e->setForkJoin(nullptr);
    fj.stop();
    helper.join();
}

TEST_CASE("pr4.dsp13.preview.dc.switch.fade.pool.click.free", "[pr4][dsp][preview]")
{
    base::os::enableFlushToZero();
    engine::voice::PreviewVoice v;
    v.prepare(44100.0);
    auto* a = makeDcBuffer(0.8f);
    auto* b = makeDcBuffer(-0.8f);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    std::vector<float> out;
    out.reserve(static_cast<std::size_t>(16 * kN));
    std::array<float, kN> auxL{}, auxR{};
    auto render = [&] {
        auxL.fill(0.0f);
        auxR.fill(0.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            v.render(auxL.data(), auxR.data());
        }
        out.insert(out.end(), auxL.begin(), auxL.end());
    };
    {
        base::rt::ScopedRealtimeThread rt;
        v.install(a);
    }
    render();
    {
        base::rt::ScopedRealtimeThread rt;
        v.install(b);
    }
    render();
    {
        base::rt::ScopedRealtimeThread rt;
        v.install(a);
    }
    CHECK(v.activeFadingCount() >= 2);
    render();
    {
        base::rt::ScopedRealtimeThread rt;
        v.install(b);
    }
    CHECK(v.activeFadingCount() >= 2);
    for (int i = 0; i < 6; ++i)
        render();
    REQUIRE(out.size() >= static_cast<std::size_t>(4 * kN));
    const int steadyStart = static_cast<int>(out.size()) - 2 * kN;
    CHECK(maxAdjacentDelta(out.data() + steadyStart, 2 * kN) < 0.05f);
    CHECK(peakPair(out.data(), out.data(), static_cast<int>(out.size())) > 0.05f);
    for (float s : out)
        CHECK(std::isfinite(s));
    {
        base::rt::ScopedRealtimeThread rt;
        v.install(nullptr);
    }
    for (int i = 0; i < 8 && v.active(); ++i)
        render();
    CHECK_FALSE(v.active());
    v.prepare(44100.0);
    dsp::freeSampleBuffer(a);
    dsp::freeSampleBuffer(b);
}

TEST_CASE("pr4.chaos.mute.mid.drain.sleep.wake.storm", "[pr4][chaos][mixer]")
{
    base::os::enableFlushToZero();
    engine::mix::Mixer mixer;
    mixer.setStrip(0, 0, stripWith(100, 0, 127), 0);
    mixer.prepare(44100.0, kN);
    PassThrough sendFx, masterFx;
    engine::mix::Hooks hooks{};
    hooks.sendFx = &sendFx;
    hooks.masterFx = &masterFx;
    auto b = std::make_unique<engine::BlockBuffers>();
    std::vector<float> trail;
    trail.reserve(static_cast<std::size_t>(64 * kN));
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    auto run = [&](bool loud) {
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
        }
        else
        {
            b->activeTracks = 0u;
            for (int t = 0; t < engine::kTracks; ++t)
                for (int i = 0; i < kN; ++i)
                    b->track[static_cast<std::size_t>(t)].l[i] = b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        }
        {
            base::rt::ScopedRealtimeThread rt;
            mixer.process(*b, hooks);
        }
        trail.insert(trail.end(), b->master.l, b->master.l + kN);
    };
    run(true);
    run(true);
    engine::mix::StripParams muted = stripWith(100, 0, 127);
    muted.mute = true;
    mixer.setStrip(0, 0, muted, 0);
    for (int blk = 0; blk < 64; ++blk)
    {
        run(blk % 2 == 0);
        if (blk == 30)
        {
            mixer.setStrip(0, 0, stripWith(100, 0, 127), 0);
        }
        if (blk == 46)
        {
            mixer.setStrip(0, 0, muted, 0);
        }
    }
    for (int blk = 0; blk < 8; ++blk)
        run(false);
    REQUIRE(mixer.sendASleeping());
    REQUIRE(mixer.masterFxSleeping());
    CHECK(mixer.meters().peak[engine::mix::kMeterMaster][0] == 0.0f);
    for (float s : trail)
    {
        CHECK(std::isfinite(s));
    }
    CHECK(maxAdjacentDelta(trail.data(), static_cast<int>(trail.size())) < 1.05f);
    const int tailStart = static_cast<int>(trail.size()) - 8 * kN;
    CHECK(maxAdjacentDelta(trail.data() + tailStart, 8 * kN) < 0.05f);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("pr4.chaos.preview.xy.storm.under.16tracks", "[pr4][chaos][preview]")
{
    base::os::enableFlushToZero();
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg;
    cfg.sampleRate = 44100.0;
    e->prepare(cfg);
    dsp::SampleBuffer* bufs[4] = {makeDcBuffer(0.5f), makeDcBuffer(-0.5f), makeDcBuffer(0.25f), makeDcBuffer(-0.25f)};
    for (auto* q : bufs)
        REQUIRE(q != nullptr);
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    for (int blk = 0; blk < 24; ++blk)
    {
        {
            base::rt::ScopedRealtimeThread rt;
            e->preview().install(bufs[static_cast<std::size_t>(blk % 4)]);
            e->xyFx().onField(engine::fxbank::XyField::Effect,
                              static_cast<float>(engine::fxbank::xyIndexOf("FILTER")), 0);
            e->xyFx().onField(engine::fxbank::XyField::Touch, (blk % 3 == 0) ? 1.0f : 0.0f, 0);
            e->processBlock();
        }
        const auto& bb = e->buffers();
        for (int i = 0; i < kN; ++i)
        {
            CHECK(std::isfinite(bb.master.l[i]));
            CHECK(std::isfinite(bb.master.r[i]));
        }
    }
    {
        base::rt::ScopedRealtimeThread rt;
        e->preview().install(nullptr);
        e->xyFx().onField(engine::fxbank::XyField::Touch, 0.0f, 0);
        for (int blk = 0; blk < 8; ++blk)
            e->processBlock();
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
    e->preview().prepare(44100.0);
    for (auto* q : bufs)
        dsp::freeSampleBuffer(q);
}

TEST_CASE("pr4.chaos.stock.24fx.reset.noalloc.sweep", "[pr4][chaos][fx]")
{
    base::os::enableFlushToZero();
    const auto& reg = ::fx::EffectRegistry::builtin();
    CHECK(reg.all().size() == 24u);
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    for (const auto& d : reg.all())
    {
        INFO("effect sweep");
        auto inst = d.create();
        REQUIRE(inst != nullptr);
        inst->prepare(44100.0, kN);
        std::array<float, kN> l{}, r{};
        l.fill(0.4f);
        r.fill(-0.4f);
        ::fx::ProcessContext ctx = awakeCtx();
        {
            base::rt::ScopedRealtimeThread rt;
            inst->process(l.data(), r.data(), ctx);
            inst->reset();
        }
        CHECK(allFinite(l.data(), kN));
        CHECK(allFinite(r.data(), kN));
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}
