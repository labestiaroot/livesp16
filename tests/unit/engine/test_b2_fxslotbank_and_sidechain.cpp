// PR-B2-1 Pass 1 behavioural coverage: sparse 64-chain pool ordering (Engine::setFxPlugin,
// FxSlotBank bypass/knob/option no-alloc + exhaustion accounting), SidechainGraph deterministic
// cycle/order validation, and RetireQueue grace + uint64 wrap safety. Every assertion links
// against compiled symbols and checks runtime state; no static string tests.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "base/rt/RetireQueue.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/SidechainGraph.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"
#include "unit/engine/FxBankTestUtil.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

using engine::fxbank::FxSlotBank;
using engine::fxbank::SidechainGraph;
using engine::fxbank::insertSlot;
using engine::fxbank::kFxSlots;
using engine::fxbank::kInsertUnits;
using engine::fxbank::kMaxTrackChains;
using engine::fxbank::kSparseFxSlots;
using engine::fxbank::sparseInsertSlot;
using engine::fxbank::sparseRackSlot;

namespace
{
constexpr int kN = base::kBlockFrames;

struct TestPlugin final : fx::HostedEffect
{
    float gain = 0.5f;
    int processed = 0;
    int drops = 0;
    void process(const fx::ProcessContext&, float* l, float* r) noexcept override
    {
        ++processed;
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= gain;
            r[i] *= gain;
        }
    }
    void setMix(float) noexcept override {}
    void setBypass(bool) noexcept override {}
    int latencySamples() const noexcept override { return 0; }
    void drop(const fx::ProcessContext&) noexcept override { ++drops; }
};

int gBridgeFreed = 0;
void countBridgeFree(const void*) noexcept { ++gBridgeFreed; }

int gRetireFreed = 0;
void countRetireFree(const void*) noexcept { ++gRetireFreed; }

std::unique_ptr<engine::Engine> makeEngine()
{
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg;
    e->prepare(cfg);
    return e;
}

void pump(engine::Engine& e, int n)
{
    std::vector<std::vector<float>> bufs(static_cast<std::size_t>(engine::Engine::kOutputs),
                                         std::vector<float>(static_cast<std::size_t>(kN), 0.0f));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    for (int k = 0; k < n; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = kN;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

int waveOfTrack(const SidechainGraph& g, int bus)
{
    const int n = g.trackWaveCount();
    for (int w = 0; w < n; ++w)
    {
        const std::uint16_t mask = g.trackWave(w);
        if (((mask >> bus) & 1u) != 0)
            return w;
    }
    return -1;
}

int gainInsertType(FxSlotBank& bank)
{
    return fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "gainTest");
}
} // namespace

TEST_CASE("b2.fxslotbank: bypass/knob/option on chain-less tracks consume no sparse chains",
          "[b2][fxslotbank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gainIdx = gainInsertType(bank);
    REQUIRE(gainIdx >= 0);
    REQUIRE(bank.allocatedChainCount() == 0);
    REQUIRE(bank.chainAllocFailed() == 0u);
    REQUIRE_FALSE(bank.chainPoolExhausted());

    bool okBypass = true;
    bool okKnob = true;
    bool okOption = true;
    {
        base::rt::ScopedRealtimeThread rt;
        okBypass = bank.setTrackBypass(0, 7, 0, true);
        okKnob = bank.setTrackKnob(0, 7, 0, gainIdx, 0, 0.5f);
        okOption = bank.setTrackOption(0, 7, 0, gainIdx, 0, 1);
    }
    CHECK_FALSE(okBypass);
    CHECK_FALSE(okKnob);
    CHECK_FALSE(okOption);
    CHECK(bank.trackChainFor(0, 7) == -1);
    CHECK(bank.allocatedChainCount() == 0);
    CHECK(bank.chainAllocFailed() == 0u);
    CHECK_FALSE(bank.chainPoolExhausted());
    CHECK(bank.insertSlotForRack(0, 7, 0) == -1);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

TEST_CASE("b2.fxslotbank: allocated chain applies bypass/knob/option; exhaustion accounting is exact",
          "[b2][fxslotbank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gainIdx = gainInsertType(bank);
    REQUIRE(gainIdx >= 0);

    bool okType = false;
    bool okBypass = false;
    bool okKnob = false;
    bool okOption = false;
    {
        base::rt::ScopedRealtimeThread rt;
        okType = bank.setTrackType(0, 7, 0, gainIdx);
    }
    REQUIRE(okType);
    {
        base::rt::ScopedRealtimeThread rt;
        okBypass = bank.setTrackBypass(0, 7, 0, true);
        okKnob = bank.setTrackKnob(0, 7, 0, gainIdx, 0, 0.5f);
        okOption = bank.setTrackOption(0, 7, 0, gainIdx, 0, 1);
    }
    CHECK(okBypass);
    CHECK(okKnob);
    CHECK(okOption);
    CHECK(bank.trackChainFor(0, 7) >= 0);
    CHECK(bank.allocatedChainCount() == 1);
    CHECK(bank.chainAllocFailed() == 0u);
    CHECK_FALSE(bank.chainPoolExhausted());
    const int phys = bank.insertSlotForRack(0, 7, 0);
    REQUIRE(phys >= 0);
    CHECK(bank.physicalSlot(phys).bypassed());
    CHECK(bank.storedTrack(0, 7, 0, gainIdx, 0) == 0.5f);

    // Fill the remaining 63 chains: racks 0..3 x tracks 0..15 = 64 total.
    bool allOk = true;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int r = 0; r < 4; ++r)
        {
            for (int t = 0; t < base::kTracks; ++t)
            {
                if (r == 0 && t == 7)
                    continue;
                if (! bank.setTrackType(r, t, 0, gainIdx))
                    allOk = false;
            }
        }
    }
    CHECK(allOk);
    CHECK(bank.allocatedChainCount() == 64);
    CHECK(bank.chainPoolExhausted());
    CHECK(bank.chainAllocFailed() == 0u);

    // 65th request is rejected cleanly.
    const std::uint64_t failedBefore = bank.chainAllocFailed();
    bool okExtra = true;
    {
        base::rt::ScopedRealtimeThread rt;
        okExtra = bank.setTrackType(4, 0, 0, gainIdx);
    }
    CHECK_FALSE(okExtra);
    CHECK(bank.trackChainFor(4, 0) == -1);
    CHECK(bank.allocatedChainCount() == 64);
    CHECK(bank.chainPoolExhausted());
    CHECK(bank.chainAllocFailed() == failedBefore + 1u);

    // Bypass/knob/option on the still-unallocated track do NOT consume chains nor bump the failure counter.
    bool extraBypass = true;
    bool extraKnob = true;
    bool extraOption = true;
    {
        base::rt::ScopedRealtimeThread rt;
        extraBypass = bank.setTrackBypass(4, 0, 0, true);
        extraKnob = bank.setTrackKnob(4, 0, 0, gainIdx, 0, 0.5f);
        extraOption = bank.setTrackOption(4, 0, 0, gainIdx, 0, 1);
    }
    CHECK_FALSE(extraBypass);
    CHECK_FALSE(extraKnob);
    CHECK_FALSE(extraOption);
    CHECK(bank.allocatedChainCount() == 64);
    CHECK(bank.chainAllocFailed() == failedBefore + 1u);
    CHECK(bank.chainPoolExhausted());
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

TEST_CASE("b2.engine: setFxPlugin validates the physical slot first; bridge retires the rejected plugin",
          "[b2][engine][plugin]")
{
    auto e = makeEngine();

    // Exhaust the 64-chain sparse pool directly: racks 0..3 x tracks 0..15.
    for (int r = 0; r < 4; ++r)
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(e->fx().allocateTrackChain(r, t) >= 0);
    REQUIRE(e->fx().allocatedChainCount() == 64);
    REQUIRE(e->fx().chainPoolExhausted());

    TestPlugin okPlugin;
    TestPlugin rejectedPlugin;
    const int slot00 = insertSlot(0, 0);

    // Allocated (scene 0, track 0) accepts the plugin.
    bool okAlloc = false;
    {
        base::rt::ScopedRealtimeThread rt;
        okAlloc = e->setFxPlugin(0, slot00, &okPlugin);
    }
    CHECK(okAlloc);
    CHECK(e->fxPlugin(0, slot00) == &okPlugin);
    const int phys00 = e->fx().insertSlotForRack(0, 0, 0);
    REQUIRE(phys00 >= 0);
    CHECK(e->fx().plugin(phys00) == &okPlugin);

    // Unallocated (scene 7, track 0) is exhausted: rejected without touching the mirror.
    bool okExhausted = true;
    {
        base::rt::ScopedRealtimeThread rt;
        okExhausted = e->setFxPlugin(7, slot00, &rejectedPlugin);
    }
    CHECK_FALSE(okExhausted);
    CHECK(e->fxPlugin(7, slot00) == nullptr);
    CHECK(e->fxPlugin(0, slot00) == &okPlugin);
    CHECK(e->fx().trackChainFor(7, 0) == -1);

    // Out-of-range slots are rejected without touching valid mirrors.
    bool okOob1 = true;
    bool okOob2 = true;
    {
        base::rt::ScopedRealtimeThread rt;
        okOob1 = e->setFxPlugin(0, kFxSlots, &rejectedPlugin);
        okOob2 = e->setFxPlugin(0, -1, &rejectedPlugin);
    }
    CHECK_FALSE(okOob1);
    CHECK_FALSE(okOob2);
    CHECK(e->fxPlugin(0, slot00) == &okPlugin);

    // Bridge: installing on the exhausted slot retires the rejected object cleanly.
    gBridgeFreed = 0;
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    TestPlugin bridgeRejected;
    [[maybe_unused]] const bool installed =
        bridge->installRaw(engine::bridge::InstallKind::FxPlugin, 7, 0,
                           static_cast<const engine::fxbank::FxPlugin*>(&bridgeRejected), &countBridgeFree);
    REQUIRE(installed);
    pump(*e, 1);
    CHECK(e->fxPlugin(7, slot00) == nullptr);
    CHECK(e->fx().trackChainFor(7, 0) == -1);
    pump(*e, 3);
    [[maybe_unused]] const std::size_t freed = bridge->collect();
    CHECK(gBridgeFreed == 1);
    CHECK(e->fxPlugin(0, slot00) == &okPlugin);
    CHECK(e->fx().plugin(phys00) == &okPlugin);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

TEST_CASE("b2.sidechain: self/2-hop/3-hop cycles and OOB routes rejected without mutating valid routes",
          "[b2][sidechain]")
{
    SidechainGraph graph;
    graph.clear();

    const SidechainGraph::RouteEndpoint r2t1 {model::BusKind::Track, 2, 1, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint r7t4 {model::BusKind::Track, 7, 4, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint r11 {model::BusKind::Rack, 11, 0, model::SidechainTap::PostFader};
    const int slotA = sparseInsertSlot(10, 0);
    const int slotB = sparseInsertSlot(11, 0);

    bool okA = false;
    bool okB = false;
    {
        base::rt::ScopedRealtimeThread rt;
        okA = graph.setRoute(slotA, r2t1, r7t4);
        okB = graph.setRoute(slotB, r7t4, r11);
    }
    REQUIRE(okA);
    REQUIRE(okB);
    REQUIRE(graph.hasSubscribedTrackTap(7, 4));
    REQUIRE(graph.hasSubscribedRackTap(11));
    const std::uint64_t compileBefore = graph.compileCount();

    // Self-loop is a cycle.
    const SidechainGraph::RouteEndpoint self {model::BusKind::Track, 5, 5, model::SidechainTap::PostFader};
    bool selfCycle = false;
    bool selfValid = true;
    bool selfSet = true;
    {
        base::rt::ScopedRealtimeThread rt;
        selfCycle = graph.wouldCreateCycle(self, self);
        selfValid = graph.validateRoute(self, self);
        selfSet = graph.setRoute(sparseInsertSlot(12, 0), self, self);
    }
    CHECK(selfCycle);
    CHECK_FALSE(selfValid);
    CHECK_FALSE(selfSet);

    // 2-hop cycle: r7t4 <- r2t1 would close r2t1 <- r7t4.
    bool twoHopCycle = false;
    bool twoHopValid = true;
    bool twoHopSet = true;
    {
        base::rt::ScopedRealtimeThread rt;
        twoHopCycle = graph.wouldCreateCycle(r7t4, r2t1);
        twoHopValid = graph.validateRoute(r7t4, r2t1);
        twoHopSet = graph.setRoute(sparseInsertSlot(13, 0), r7t4, r2t1);
    }
    CHECK(twoHopCycle);
    CHECK_FALSE(twoHopValid);
    CHECK_FALSE(twoHopSet);

    // 3-hop cycle: r11 <- r2t1 would close r2t1 <- r7t4 <- r11.
    bool threeHopCycle = false;
    bool threeHopValid = true;
    bool threeHopSet = true;
    {
        base::rt::ScopedRealtimeThread rt;
        threeHopCycle = graph.wouldCreateCycle(r11, r2t1);
        threeHopValid = graph.validateRoute(r11, r2t1);
        threeHopSet = graph.setRoute(sparseRackSlot(11, 0), r11, r2t1);
    }
    CHECK(threeHopCycle);
    CHECK_FALSE(threeHopValid);
    CHECK_FALSE(threeHopSet);

    // Out-of-range consumer / source / physical slot are rejected.
    const SidechainGraph::RouteEndpoint badConsumer {model::BusKind::Track, 16, 0,
                                                     model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint badSource {model::BusKind::Track, 16, 0,
                                                   model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint inactive {model::BusKind::None, 0, 0, model::SidechainTap::PostFader};
    bool oobConsumerValid = true;
    bool oobSourceValid = true;
    bool oobSlotLo = true;
    bool oobSlotHi = true;
    bool oobConsumerSet = true;
    bool oobSourceSet = true;
    {
        base::rt::ScopedRealtimeThread rt;
        oobConsumerValid = graph.validateRoute(badConsumer, r7t4);
        oobSourceValid = graph.validateRoute(r2t1, badSource);
        oobConsumerSet = graph.setRoute(slotA, badConsumer, r7t4);
        oobSourceSet = graph.setRoute(slotA, r2t1, badSource);
        oobSlotLo = graph.setRoute(-1, r2t1, r7t4);
        oobSlotHi = graph.setRoute(kSparseFxSlots, r2t1, r7t4);
    }
    CHECK_FALSE(oobConsumerValid);
    CHECK_FALSE(oobSourceValid);
    CHECK_FALSE(oobConsumerSet);
    CHECK_FALSE(oobSourceSet);
    CHECK_FALSE(oobSlotLo);
    CHECK_FALSE(oobSlotHi);
    const model::SidechainSource logicalSrc {model::BusKind::Track, 0, model::SidechainTap::PostFader, 0};
    CHECK_FALSE(graph.validateRoute(-1, logicalSrc));
    CHECK_FALSE(graph.validateRoute(kFxSlots, logicalSrc));

    // Existing valid routes are intact after all rejections.
    CHECK(graph.hasSubscribedTrackTap(7, 4));
    CHECK(graph.hasSubscribedRackTap(11));
    CHECK_FALSE(graph.wouldCreateCycle(r2t1, r11));
    CHECK(graph.validateRoute(r2t1, r11));
    CHECK(graph.compileCount() == compileBefore);
    CHECK(inactive.kind == model::BusKind::None);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

TEST_CASE("b2.sidechain: compileSparse produces a deterministic topological order", "[b2][sidechain]")
{
    SidechainGraph graph;
    graph.clear();

    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap {};
    for (auto& row : fxMap)
        row.fill(-1);
    fxMap[0][0] = 0;
    fxMap[0][1] = 1;
    fxMap[0][2] = 2;

    std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> routes {};
    const SidechainGraph::RouteEndpoint src0 {model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint src1 {model::BusKind::Track, 0, 1, model::SidechainTap::PostFader};
    routes[static_cast<std::size_t>(sparseInsertSlot(1, 0))] = src0;
    routes[static_cast<std::size_t>(sparseInsertSlot(2, 0))] = src1;

    {
        base::rt::ScopedRealtimeThread rt;
        graph.compileSparse(routes, fxMap, 0);
    }
    REQUIRE(graph.isSparseCompiled());
    REQUIRE(graph.hasActiveEdges());
    CHECK_FALSE(graph.usesPrevBlockSparse(sparseInsertSlot(1, 0)));
    CHECK_FALSE(graph.usesPrevBlockSparse(sparseInsertSlot(2, 0)));
    const int w0 = waveOfTrack(graph, 0);
    const int w1 = waveOfTrack(graph, 1);
    const int w2 = waveOfTrack(graph, 2);
    REQUIRE(w0 >= 0);
    REQUIRE(w1 >= 0);
    REQUIRE(w2 >= 0);
    CHECK(w0 < w1);
    CHECK(w1 < w2);
    const int waveCount = graph.trackWaveCount();
    const std::uint16_t wave0 = graph.trackWave(0);
    const std::uint16_t wave1 = graph.trackWave(1);
    const std::uint64_t compileOne = graph.compileCount();

    // Recompiling identical inputs yields the identical wave layout (deterministic).
    {
        base::rt::ScopedRealtimeThread rt;
        graph.compileSparse(routes, fxMap, 0);
    }
    CHECK(graph.trackWaveCount() == waveCount);
    CHECK(graph.trackWave(0) == wave0);
    CHECK(graph.trackWave(1) == wave1);
    CHECK(graph.compileCount() == compileOne + 1u);
    CHECK(waveOfTrack(graph, 0) == w0);
    CHECK(waveOfTrack(graph, 1) == w1);
    CHECK(waveOfTrack(graph, 2) == w2);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

TEST_CASE("b2.retirequeue: grace period is at least two blocks", "[b2][retirequeue]")
{
    STATIC_REQUIRE(base::rt::RetireQueue<8>::kGraceBlocks >= 2u);
    base::rt::RetireQueue<8> q;
    gRetireFreed = 0;
    static int objA = 1;
    static int objB = 2;

    bool retiredA = false;
    bool retiredB = false;
    {
        base::rt::ScopedRealtimeThread rt;
        retiredA = q.retire(&objA, &countRetireFree, 100ULL);
        retiredB = q.retire(&objB, &countRetireFree, 100ULL);
    }
    REQUIRE(retiredA);
    REQUIRE(retiredB);
    CHECK(q.collect(100ULL) == 0u);
    CHECK(gRetireFreed == 0);
    CHECK(q.collect(101ULL) == 0u);
    CHECK(gRetireFreed == 0);
    CHECK(q.pending() == 2u);
    CHECK(q.collect(102ULL) == 2u);
    CHECK(gRetireFreed == 2);
    CHECK(q.pending() == 0u);
    CHECK(q.collect(103ULL) == 0u);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

TEST_CASE("b2.retirequeue: uint64 wrap-around never frees early and frees exactly after grace",
          "[b2][retirequeue]")
{
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    gRetireFreed = 0;

    // Near-max retirement: 0 and 1 block later stay pending even though retired+grace wraps.
    {
        base::rt::RetireQueue<8> q;
        static int objW = 3;
        bool retired = false;
        {
            base::rt::ScopedRealtimeThread rt;
            retired = q.retire(&objW, &countRetireFree, kMax - 1ULL);
        }
        REQUIRE(retired);
        CHECK(q.collect(kMax - 1ULL) == 0u);
        CHECK(gRetireFreed == 0);
        CHECK(q.pending() == 1u);
        CHECK(q.collect(kMax) == 0u);
        CHECK(gRetireFreed == 0);
        CHECK(q.pending() == 1u);
    }

    // Exactly two blocks later without wrapping the collector frees cleanly (wrap-safe subtraction).
    gRetireFreed = 0;
    {
        base::rt::RetireQueue<8> q;
        static int objE = 4;
        bool retired = false;
        {
            base::rt::ScopedRealtimeThread rt;
            retired = q.retire(&objE, &countRetireFree, kMax - 2ULL);
        }
        REQUIRE(retired);
        CHECK(q.collect(kMax - 2ULL) == 0u);
        CHECK(q.collect(kMax - 1ULL) == 0u);
        CHECK(gRetireFreed == 0);
        CHECK(q.collect(kMax) == 1u);
        CHECK(gRetireFreed == 1);
        CHECK(q.pending() == 0u);
    }

    // A wrapped collector value never resurrects or prematurely frees a max-block retirement.
    gRetireFreed = 0;
    {
        base::rt::RetireQueue<8> q;
        static int objZ = 5;
        bool retired = false;
        {
            base::rt::ScopedRealtimeThread rt;
            retired = q.retire(&objZ, &countRetireFree, kMax);
        }
        REQUIRE(retired);
        CHECK(q.collect(0ULL) == 0u);
        CHECK(gRetireFreed == 0);
        CHECK(q.pending() == 1u);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}
