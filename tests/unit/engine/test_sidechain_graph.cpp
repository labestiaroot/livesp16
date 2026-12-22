// SidechainGraph: Tier A (Tracks) -> Tier B (Racks) -> Tier C (Send/Master) DAG waves, zero-latency N keys, and
// deterministic N-1 (64-frame) fallback on self-edges, upstream edges, and intra-tier cycles.
#include "unit/engine/FxBankTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "engine/fx/SidechainGraph.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"

#include <catch_amalgamated.hpp>

#include <array>

using namespace engine::fxbank;

namespace
{
struct KeyProbeEffect final : fx::HostedEffect
{
    float lastKeyL0 = -1.0f;
    bool hadKey = false;
    void process(const fx::ProcessContext& ctx, float*, float*) noexcept override
    {
        hadKey = (ctx.sidechainL != nullptr && ctx.sidechainR != nullptr);
        if (hadKey)
            lastKeyL0 = ctx.sidechainL[0];
    }
    void setMix(float) noexcept override {}
    void setBypass(bool) noexcept override {}
    int latencySamples() const noexcept override { return 0; }
    void drop(const fx::ProcessContext&) noexcept override {}
};

int waveOfBus(const SidechainGraph& g, bool rack, int bus)
{
    const int n = rack ? g.rackWaveCount() : g.trackWaveCount();
    for (int w = 0; w < n; ++w)
    {
        const std::uint16_t mask = rack ? g.rackWave(w) : g.trackWave(w);
        if (((mask >> bus) & 1u) != 0)
            return w;
    }
    return -1;
}
} // namespace

TEST_CASE("fx.sidechain: intra-tier topological waves and deterministic N vs N-1 resolution", "[engine][fx][sidechain]")
{
    SidechainGraph graph;
    std::array<model::SidechainSource, kFxSlots> sources{};

    // Intra-tier Track DAG: Track 4 <- Track 1 <- Track 0 (Track 4 reads Track 1, Track 1 reads Track 0).
    sources[static_cast<std::size_t>(insertSlot(1, 0))] = {model::BusKind::Track, 0, model::SidechainTap::PostFader};
    sources[static_cast<std::size_t>(insertSlot(4, 0))] = {model::BusKind::Track, 1, model::SidechainTap::PostFader};

    // Intra-tier Rack DAG: Rack 5 <- Rack 2.
    sources[static_cast<std::size_t>(rackSlot(5, 0))] = {model::BusKind::Rack, 2, model::SidechainTap::PreFader};

    // Downstream cross-tier edges (always block N):
    sources[static_cast<std::size_t>(rackSlot(0, 0))] = {model::BusKind::Track, 4, model::SidechainTap::PostFader};
    sources[static_cast<std::size_t>(sendSlot(0))] = {model::BusKind::Rack, 5, model::SidechainTap::PostFader};
    sources[static_cast<std::size_t>(masterSlot(0))] = {model::BusKind::Send, 0, model::SidechainTap::PostFader};

    // Self-edges & upstream edges (must use block N-1):
    sources[static_cast<std::size_t>(insertSlot(2, 0))] = {model::BusKind::Track, 2,
                                                           model::SidechainTap::PostFader}; // self
    sources[static_cast<std::size_t>(insertSlot(3, 0))] = {model::BusKind::Rack, 0,
                                                           model::SidechainTap::PostFader}; // upstream Tier B->A
    sources[static_cast<std::size_t>(rackSlot(1, 0))] = {model::BusKind::Send, 0,
                                                         model::SidechainTap::PostFader}; // upstream Tier C->B
    sources[static_cast<std::size_t>(sendSlot(1))] = {model::BusKind::Master, 0,
                                                      model::SidechainTap::PostFader}; // upstream Master->Send
    sources[static_cast<std::size_t>(masterSlot(1))] = {model::BusKind::Master, 0,
                                                        model::SidechainTap::PostFader}; // self Master

    // Intra-tier Track cycle: Track 8 <-> Track 9 (deterministic back-edge break -> Track 8 reads N-1 from Track 9,
    // Track 9 reads N from Track 8 in wave after Track 8).
    sources[static_cast<std::size_t>(insertSlot(8, 0))] = {model::BusKind::Track, 9, model::SidechainTap::PostFader};
    sources[static_cast<std::size_t>(insertSlot(9, 0))] = {model::BusKind::Track, 8, model::SidechainTap::PostFader};

    graph.compile(sources);
    CHECK(graph.hasActiveEdges());

    // Topological wave ordering checks.
    CHECK(waveOfBus(graph, false, 0) < waveOfBus(graph, false, 1));
    CHECK(waveOfBus(graph, false, 1) < waveOfBus(graph, false, 4));
    CHECK(waveOfBus(graph, true, 2) < waveOfBus(graph, true, 5));

    // Zero-latency N edges:
    CHECK_FALSE(graph.usesPrevBlock(insertSlot(1, 0)));
    CHECK_FALSE(graph.usesPrevBlock(insertSlot(4, 0)));
    CHECK_FALSE(graph.usesPrevBlock(rackSlot(5, 0)));
    CHECK_FALSE(graph.usesPrevBlock(rackSlot(0, 0)));
    CHECK_FALSE(graph.usesPrevBlock(sendSlot(0)));
    CHECK_FALSE(graph.usesPrevBlock(masterSlot(0)));

    // N-1 fallback edges:
    CHECK(graph.usesPrevBlock(insertSlot(2, 0)));
    CHECK(graph.usesPrevBlock(insertSlot(3, 0)));
    CHECK(graph.usesPrevBlock(rackSlot(1, 0)));
    CHECK(graph.usesPrevBlock(sendSlot(1)));
    CHECK(graph.usesPrevBlock(masterSlot(1)));
    // Cycle T8<->T9: deterministic lowest-node break puts usesPrevBlock on T8->T9 and keeps T9->T8 in block N.
    CHECK(graph.usesPrevBlock(insertSlot(8, 0)));
    CHECK_FALSE(graph.usesPrevBlock(insertSlot(9, 0)));

    // Simulate 3 audio blocks and verify N vs N-1 buffers frame-by-frame.
    graph.clear();
    alignas(16) std::array<float, base::kBlockFrames> buf{};
    const float* keyL = nullptr;
    const float* keyR = nullptr;

    base::rt::ScopedRealtimeThread rt;
    for (int blk = 0; blk < 3; ++blk)
    {
        graph.beginBlock();

        // Publish Track 0 = 10 + blk, Track 2 = 20 + blk, Track 9 = 90 + blk, Rack 0 = 30 + blk.
        buf.fill(static_cast<float>(10 + blk));
        graph.publishTrackTap(0, model::SidechainTap::PostFader, buf.data(), buf.data());
        buf.fill(static_cast<float>(20 + blk));
        graph.publishTrackTap(2, model::SidechainTap::PostFader, buf.data(), buf.data());
        buf.fill(static_cast<float>(90 + blk));
        graph.publishTrackTap(9, model::SidechainTap::PostFader, buf.data(), buf.data());
        buf.fill(static_cast<float>(30 + blk));
        graph.publishRackTap(0, model::SidechainTap::PostFader, buf.data(), buf.data());

        // Forward intra-tier Track 1 reads Track 0 from CURRENT block N immediately.
        graph.resolveKey(insertSlot(1, 0), keyL, keyR);
        REQUIRE(keyL != nullptr);
        CHECK(keyL[0] == static_cast<float>(10 + blk));
        CHECK(keyL[base::kBlockFrames - 1] == static_cast<float>(10 + blk));

        // Self-edge Track 2->2 reads silence in block 0, then block N-1 (20 + blk - 1) in blocks 1..2.
        graph.resolveKey(insertSlot(2, 0), keyL, keyR);
        REQUIRE(keyL != nullptr);
        const float expectedSelf = (blk == 0) ? 0.0f : static_cast<float>(20 + blk - 1);
        CHECK(keyL[0] == expectedSelf);

        // Upstream Rack 0 -> Track 3 reads N-1.
        graph.resolveKey(insertSlot(3, 0), keyL, keyR);
        REQUIRE(keyL != nullptr);
        const float expectedUp = (blk == 0) ? 0.0f : static_cast<float>(30 + blk - 1);
        CHECK(keyL[0] == expectedUp);

        // Cycle back-edge Track 8 -> Track 9 reads N-1.
        graph.resolveKey(insertSlot(8, 0), keyL, keyR);
        REQUIRE(keyL != nullptr);
        const float expectedCycle = (blk == 0) ? 0.0f : static_cast<float>(90 + blk - 1);
        CHECK(keyL[0] == expectedCycle);

        graph.endBlock();
    }
}

TEST_CASE("fx.sidechain: FxSlotBank delivers resolved N / N-1 sidechain key to HostedEffect", "[engine][fx][sidechain]")
{
    FxSlotBank bank;
    banktest::build(bank);
    SidechainGraph graph;
    bank.setSidechainGraph(&graph);

    const int insPlugin = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "plugin");
    REQUIRE(insPlugin >= 0);

    const int sForward = insertSlot(1, 0);
    const int sBack = insertSlot(0, 0);
    KeyProbeEffect probeFwd, probeBack;
    bank.setPlugin(sForward, &probeFwd);
    bank.setPlugin(sBack, &probeBack);

    FxSlotState st;
    st.slot[static_cast<std::size_t>(sForward)].type = static_cast<std::int8_t>(insPlugin);
    st.slot[static_cast<std::size_t>(sForward)].params[fx::effects::Plugin::kMix] = 1.0f;
    st.slot[static_cast<std::size_t>(sForward)].sidechain = {model::BusKind::Track, 0, model::SidechainTap::PostFader};

    st.slot[static_cast<std::size_t>(sBack)].type = static_cast<std::int8_t>(insPlugin);
    st.slot[static_cast<std::size_t>(sBack)].params[fx::effects::Plugin::kMix] = 1.0f;
    st.slot[static_cast<std::size_t>(sBack)].sidechain = {model::BusKind::Rack, 0, model::SidechainTap::PostFader};

    graph.compile(st);
    graph.clear();

    alignas(16) std::array<float, base::kBlockFrames> tap{}, io{};
    base::rt::ScopedRealtimeThread rt;
    bank.applyScene(st);

    for (int blk = 0; blk < 2; ++blk)
    {
        graph.beginBlock();
        bank.beginBlock(banktest::context(), false);

        tap.fill(blk == 0 ? 0.25f : 0.75f);
        graph.publishTrackTap(0, model::SidechainTap::PostFader, tap.data(), tap.data());
        tap.fill(blk == 0 ? 0.40f : 0.90f);
        graph.publishRackTap(0, model::SidechainTap::PostFader, tap.data(), tap.data());

        io.fill(0.5f);
        bank.processTrackChain(1, io.data(), io.data());
        CHECK(probeFwd.hadKey);
        CHECK(probeFwd.lastKeyL0 == (blk == 0 ? 0.25f : 0.75f));

        io.fill(0.5f);
        bank.processTrackChain(0, io.data(), io.data());
        CHECK(probeBack.hadKey);
        CHECK(probeBack.lastKeyL0 == (blk == 0 ? 0.0f : 0.40f));

        graph.endBlock();
    }
}

TEST_CASE(
    "fx.sidechain.sparse_multirack: 147-bus sparse routing, Send A/B, ghost-key mute guard & iterative cycle rejection",
    "[engine][fx][sidechain][multirack][MR-03.1]")
{
    STATIC_REQUIRE(SidechainGraph::kBusCount == 147);
    STATIC_REQUIRE(SidechainGraph::kTotalTaps == 441);
    STATIC_REQUIRE(SidechainGraph::kLogicalNodes == 275);
    STATIC_REQUIRE(SidechainGraph::sendKey(0) == 144);
    STATIC_REQUIRE(SidechainGraph::sendKey(1) == 145);
    STATIC_REQUIRE(SidechainGraph::masterKey() == 146);

    SidechainGraph graph;
    graph.clear();

    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap{};
    for (auto& row : fxMap)
        row.fill(-1);
    fxMap[0][0] = 0; // chain 0 -> (Rack 0, Track 0)
    fxMap[0][1] = 1; // chain 1 -> (Rack 0, Track 1)
    fxMap[3][2] = 2; // chain 2 -> (Rack 3, Track 2)
    fxMap[4][0] = 3; // chain 3 -> (Rack 4, Track 0)
    fxMap[7][5] = 4; // chain 4 -> (Rack 7, Track 5)

    std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> routes{};
    // Focused same-rack forward edge: (0,1) <- (0,0) PostFader (block N)
    const int slotSameRack = sparseInsertSlot(1, 0);
    routes[static_cast<std::size_t>(slotSameRack)] = {model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
    // Cross-rack Stage A edge: (3,2) <- (0,0) PostFader (deterministic N-1)
    const int slotCrossRack = sparseInsertSlot(2, 0);
    routes[static_cast<std::size_t>(slotCrossRack)] = {model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
    // Downstream Tier A -> Tier B: Rack 2 <- (0,0) PostFader (block N)
    const int slotRack2 = sparseRackSlot(2, 0);
    routes[static_cast<std::size_t>(slotRack2)] = {model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
    // Ghost-key PreFader subscription on muted source (7, 5)
    const int slotGhostConsumer = sparseInsertSlot(3, 0);
    routes[static_cast<std::size_t>(slotGhostConsumer)] = {model::BusKind::Track, 7, 5, model::SidechainTap::PreFader};

    graph.compileSparse(routes, fxMap, 0);
    REQUIRE(graph.isSparseCompiled());
    REQUIRE(graph.hasActiveEdges());
    CHECK_FALSE(graph.usesPrevBlockSparse(slotSameRack));
    CHECK(graph.usesPrevBlockSparse(slotCrossRack));
    CHECK_FALSE(graph.usesPrevBlockSparse(slotRack2));
    CHECK(graph.hasSubscribedTrackTap(0, 0));
    CHECK(graph.hasSubscribedTrackTap(7, 5));
    CHECK(graph.hasGhostKey(7, 5));
    CHECK((graph.ghostKeyRacksMask() & (1u << 7)) != 0u);

    // Mute (Rack 0, Track 0) via setMutedMask: PostFader consumers resolve cleanly to silence (0.0f),
    // while PreFader ghost-key tap on muted (Rack 7, Track 5) still delivers valid key signal.
    std::array<std::uint16_t, base::kRacks> mutedTracks{};
    mutedTracks[0] = static_cast<std::uint16_t>(1u << 0);
    mutedTracks[7] = static_cast<std::uint16_t>(1u << 5);
    graph.setMutedMask(static_cast<std::uint16_t>(1u << 7), mutedTracks);

    alignas(16) std::array<float, base::kBlockFrames> tap0{}, tapGhost{};
    tap0.fill(0.6f);
    tapGhost.fill(0.35f);
    const float* keyL = nullptr;
    const float* keyR = nullptr;

    {
        base::rt::ScopedRealtimeThread rt;
        for (int blk = 0; blk < 2; ++blk)
        {
            graph.beginBlock();
            graph.publishTrackTap(0, 0, model::SidechainTap::PostFader, tap0.data(), tap0.data());
            graph.publishTrackTap(7, 5, model::SidechainTap::PreFader, tapGhost.data(), tapGhost.data());

            graph.resolveKeySparse(slotSameRack, keyL, keyR);
            REQUIRE(keyL != nullptr);
            CHECK(keyL[0] == 0.0f); // muted PostFader source resolves to silence

            graph.resolveKeySparse(slotGhostConsumer, keyL, keyR);
            REQUIRE(keyL != nullptr);
            const float expectedGhost = (blk == 0) ? 0.0f : 0.35f; // cross-rack N-1 ghost key intact
            CHECK(keyL[0] == expectedGhost);
            graph.endBlock();
        }
    }

    // Iterative DFS non-mutating cross-rack cycle rejection:
    // (Rack 2, Track 1) <- (Rack 7, Track 4) <- (Rack 11, Rack) <- (Rack 2, Track 1)
    SidechainGraph acyclicGraph;
    acyclicGraph.clear();
    const SidechainGraph::RouteEndpoint r2t1{model::BusKind::Track, 2, 1, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint r7t4{model::BusKind::Track, 7, 4, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint r11{model::BusKind::Rack, 11, 0, model::SidechainTap::PostFader};

    REQUIRE(acyclicGraph.setRoute(sparseInsertSlot(10, 0), r2t1, r7t4));
    REQUIRE(acyclicGraph.setRoute(sparseInsertSlot(11, 0), r7t4, r11));
    CHECK(acyclicGraph.wouldCreateCycle(r11, r2t1));
    CHECK_FALSE(acyclicGraph.validateRoute(r11, r2t1));
    CHECK_FALSE(acyclicGraph.setRoute(sparseRackSlot(11, 0), r11, r2t1));
    // Existing routes remain intact after rejected cycle attempt.
    CHECK(acyclicGraph.hasSubscribedTrackTap(7, 4));
    CHECK(acyclicGraph.hasSubscribedRackTap(11));
}

TEST_CASE("fx.sidechain.cross_rack_studiocomp: acyclic Rack 1 Track 2 key modulates StudioComp GR on Rack 0 Track 0",
          "[engine][fx][sidechain][multirack][p1-2]")
{
    FxSlotBank bank;
    banktest::build(bank);
    SidechainGraph graph;
    graph.clear();
    bank.setSidechainGraph(&graph);

    const int scIdx = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "studioComp");
    REQUIRE(scIdx >= 0);

    // Allocate chain 0 -> (Rack 0, Track 0) with StudioComp, chain 1 -> (Rack 1, Track 2) key source.
    REQUIRE(bank.allocateTrackChain(0, 0) == 0);
    REQUIRE(bank.allocateTrackChain(1, 2) == 1);
    const int physConsumer = bank.insertSlotForRack(0, 0, 0);
    const int physKey = bank.insertSlotForRack(1, 2, 0);
    REQUIRE(physConsumer >= 0);
    REQUIRE(physKey >= 0);

    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap{};
    for (auto& row : fxMap)
        row.fill(-1);
    fxMap[0][0] = 0;
    fxMap[1][2] = 1;

    // Configure StudioComp on (Rack 0, Track 0) with low threshold (0.0 -> -60 dB), high ratio (1.0), fast attack
    // (0.0), and 100% mix (1.0), keyed by Rack 1 Track 2 PostFader.
    const SidechainGraph::RouteEndpoint dst{model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint src{model::BusKind::Track, 1, 2, model::SidechainTap::PostFader};
    REQUIRE(graph.validateRoute(dst, src));
    std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> sparseRoutes{};
    sparseRoutes[static_cast<std::size_t>(physConsumer)] = src;
    graph.compileSparse(sparseRoutes, fxMap, 0);
    REQUIRE(graph.hasActiveEdges());
    REQUIRE(graph.hasSubscribedTrackTap(1, 2));

    {
        base::rt::ScopedRealtimeThread rt;
        REQUIRE(bank.setTrackType(0, 0, 0, scIdx));
        REQUIRE(bank.setTrackKnob(0, 0, 0, scIdx, 0, 0.0f)); // Threshold: min
        REQUIRE(bank.setTrackKnob(0, 0, 0, scIdx, 1, 1.0f)); // Ratio: max
        REQUIRE(bank.setTrackKnob(0, 0, 0, scIdx, 2, 0.0f)); // Attack: fastest
        REQUIRE(bank.setTrackKnob(0, 0, 0, scIdx, 5, 1.0f)); // Mix: 100%
        REQUIRE(bank.setTrackSidechain(0, 0, 0, {model::BusKind::Track, 2, model::SidechainTap::PostFader, 1}));

        alignas(16) std::array<float, base::kBlockFrames> keyBuf{}, targetBuf{};
        // First pass: silent key (0.0f) on Rack 1 Track 2 -> StudioComp does NOT compress quiet 0.01f target!
        for (int b = 0; b < 6; ++b)
        {
            graph.beginBlock();
            bank.beginBlock(banktest::context(), false);
            keyBuf.fill(0.0f);
            graph.publishTrackTap(1, 2, model::SidechainTap::PostFader, keyBuf.data(), keyBuf.data());
            targetBuf.fill(0.01f);
            bank.processTrackChain(0, 0, targetBuf.data(), targetBuf.data());
            graph.endBlock();
        }
        const float silentKeyOut = targetBuf[base::kBlockFrames - 1];
        const float silentKeyGr = bank.physicalSlot(physConsumer).telemetry(0);
        CHECK(silentKeyGr == Catch::Approx(0.0f).margin(1e-3f));

        // Second pass: loud key (0.9f) on Rack 1 Track 2 -> StudioComp triggers substantial GR and ducks Rack 0 Track
        // 0!
        for (int b = 0; b < 8; ++b)
        {
            graph.beginBlock();
            bank.beginBlock(banktest::context(), false);
            keyBuf.fill(0.9f);
            graph.publishTrackTap(1, 2, model::SidechainTap::PostFader, keyBuf.data(), keyBuf.data());
            targetBuf.fill(0.01f);
            bank.processTrackChain(0, 0, targetBuf.data(), targetBuf.data());
            graph.endBlock();
        }
        const float loudKeyOut = targetBuf[base::kBlockFrames - 1];
        const float loudKeyGr = bank.physicalSlot(physConsumer).telemetry(0);
        CHECK(loudKeyGr > 0.2f);
        CHECK(loudKeyOut < silentKeyOut * 0.5f);
    }
}

TEST_CASE("fx.sidechain.bug08: SidechainGraph recompiles on immediate & deferred chain release and reallocation",
          "[engine][fx][sidechain][bug-08]")
{
    FxSlotBank bank;
    banktest::build(bank);
    SidechainGraph graph;
    graph.clear();
    bank.setSidechainGraph(&graph);

    const int gainIdx = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "gainTest");
    const int scIdx = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "studioComp");
    REQUIRE(gainIdx >= 0);
    REQUIRE(scIdx >= 0);

    const model::SidechainSource srcTrackA{model::BusKind::Track, 0, model::SidechainTap::PostFader, 0};

    // Part 1: Immediate idle release of key source Track A (rack 0, track 0), then reallocate chain 0 to Track B (rack
    // 2, track 5).
    {
        base::rt::ScopedRealtimeThread rt;
        REQUIRE(bank.setTrackType(0, 0, 0, gainIdx)); // allocates physical chain 0 for Track A
        REQUIRE(bank.trackChainFor(0, 0) == 0);
        REQUIRE(bank.setTrackType(0, 1, 0, scIdx)); // allocates physical chain 1 for target Track C
        REQUIRE(bank.setTrackKnob(0, 1, 0, scIdx, 0, 0.0f));
        REQUIRE(bank.setTrackKnob(0, 1, 0, scIdx, 1, 1.0f));
        REQUIRE(bank.setTrackKnob(0, 1, 0, scIdx, 2, 0.0f));
        REQUIRE(bank.setTrackKnob(0, 1, 0, scIdx, 5, 1.0f));
        REQUIRE(bank.setTrackSidechain(0, 1, 0, srcTrackA));
    }
    {
        base::rt::ScopedRealtimeThread rt;
        bank.flushSidechainGraph();
    }
    const int physC = bank.insertSlotForRack(0, 1, 0);
    REQUIRE(physC >= 0);
    REQUIRE(graph.isSparseCompiled());
    REQUIRE(graph.hasActiveEdges());
    REQUIRE(graph.hasSubscribedTrackTap(0, 0));

    // Track A is idle (never processed): setTrackType(..., -1) releases chain 0 immediately; the dirty flag
    // publishes at the next block boundary via flushSidechainGraph()/beginBlock().
    {
        base::rt::ScopedRealtimeThread rt;
        REQUIRE(bank.setTrackType(0, 0, 0, -1));
        bank.flushSidechainGraph();
    }
    CHECK(bank.trackChainFor(0, 0) == -1);
    REQUIRE(graph.hasSubscribedTrackTap(0, 0));

    // Reallocate freed physical chain 0 to unrelated Track B (rack 2, track 5); publish at the block boundary.
    {
        base::rt::ScopedRealtimeThread rt;
        REQUIRE(bank.setTrackType(2, 5, 0, gainIdx));
        CHECK(bank.trackChainFor(2, 5) == 0);
        bank.flushSidechainGraph();
    }

    // Publish loud 0.9f on Track B (rack 2, track 5) and silence on Track A (0, 0): Track C must NOT hear Track B!
    {
        base::rt::ScopedRealtimeThread rt;
        alignas(16) std::array<float, base::kBlockFrames> tapB{}, tapZero{}, targetBuf{};
        for (int blk = 0; blk < 6; ++blk)
        {
            graph.beginBlock();
            bank.beginBlock(banktest::context(), false);
            tapB.fill(0.9f);
            tapZero.fill(0.0f);
            graph.publishTrackTap(2, 5, model::SidechainTap::PostFader, tapB.data(), tapB.data());
            graph.publishTrackTap(0, 0, model::SidechainTap::PostFader, tapZero.data(), tapZero.data());
            const float* keyL = nullptr;
            const float* keyR = nullptr;
            graph.resolveKeySparse(physC, keyL, keyR);
            REQUIRE(keyL != nullptr);
            CHECK(keyL[0] == 0.0f);

            targetBuf.fill(0.01f);
            bank.processTrackChain(0, 1, targetBuf.data(), targetBuf.data());
            graph.endBlock();
        }
        CHECK(bank.physicalSlot(physC).telemetry(0) == Catch::Approx(0.0f).margin(1e-3f));
    }

    // Part 2: Deferred tail release drained in beginBlock() on Track A2 (rack 0, track 3), which also had a sidechain
    // edge.
    {
        base::rt::ScopedRealtimeThread rt;
        // Clear Track C edge first so only Part 2 edges govern the graph.
        REQUIRE(bank.setTrackSidechain(0, 1, 0, {}));
        REQUIRE(bank.setTrackType(0, 1, 0, -1));
        REQUIRE(bank.setTrackType(2, 5, 0, -1));

        // Track A2 (0, 3) has active GainTest + subscribes to Track 4 (0, 4); Track D (0, 2) subscribes to Track A2 (0,
        // 3).
        REQUIRE(bank.setTrackType(0, 3, 0, gainIdx));
        REQUIRE(bank.setTrackKnob(0, 3, 0, gainIdx, 0, 1.0f));
        REQUIRE(bank.setTrackSidechain(0, 3, 0, {model::BusKind::Track, 4, model::SidechainTap::PostFader, 0}));
        REQUIRE(bank.setTrackType(0, 2, 0, scIdx));
        REQUIRE(bank.setTrackSidechain(0, 2, 0, {model::BusKind::Track, 3, model::SidechainTap::PostFader, 0}));
        bank.flushSidechainGraph();
    }
    const int chainA2 = bank.trackChainFor(0, 3);
    REQUIRE(chainA2 >= 0);
    REQUIRE(graph.hasSubscribedTrackTap(0, 4));
    REQUIRE(graph.hasSubscribedTrackTap(0, 3));

    // Process audio on Track A2 so its shell is running() and cannot release immediately.
    {
        base::rt::ScopedRealtimeThread rt;
        alignas(16) std::array<float, base::kBlockFrames> buf{};
        for (int blk = 0; blk < 4; ++blk)
        {
            graph.beginBlock();
            bank.beginBlock(banktest::context(), false);
            buf.fill(0.5f);
            bank.processTrackChain(0, 3, buf.data(), buf.data());
            graph.endBlock();
        }

        // Clear Track A2's sidechain and set its type Off -> enters deferred pendingChainRelease_.
        REQUIRE(bank.setTrackSidechain(0, 3, 0, {}));
        REQUIRE(bank.setTrackType(0, 3, 0, -1));
        CHECK(bank.trackChainFor(0, 3) == chainA2); // still allocated while tail is running

        // Pump silent blocks until beginBlock() drains pendingChainRelease_ and releases the chain.
        for (int blk = 0; blk < 16 && bank.trackChainFor(0, 3) >= 0; ++blk)
        {
            graph.beginBlock();
            bank.beginBlock(banktest::context(), false);
            buf.fill(0.0f);
            bank.processTrackChain(0, 3, buf.data(), buf.data());
            graph.endBlock();
        }
    }
    CHECK(bank.trackChainFor(0, 3) == -1);
    CHECK_FALSE(graph.hasSubscribedTrackTap(0, 4)); // stale key subscription removed on release!

    // Reallocate that freed physical chain to Track B2 (rack 3, track 6) and confirm zero stale routing.
    {
        base::rt::ScopedRealtimeThread rt;
        REQUIRE(bank.setTrackType(3, 6, 0, gainIdx));
        CHECK(bank.trackChainFor(3, 6) == chainA2);
        bank.flushSidechainGraph();

        const int physB2 = bank.insertSlotForRack(3, 6, 0);
        const int physD = bank.insertSlotForRack(0, 2, 0);
        REQUIRE(physB2 >= 0);
        REQUIRE(physD >= 0);

        const float* keyL = nullptr;
        const float* keyR = nullptr;
        graph.resolveKeySparse(physB2, keyL, keyR);
        CHECK(keyL == nullptr); // freed slot has no stale sidechain edge

        alignas(16) std::array<float, base::kBlockFrames> tapB2{}, tapZero{};
        for (int blk = 0; blk < 3; ++blk)
        {
            graph.beginBlock();
            bank.beginBlock(banktest::context(), false);
            tapB2.fill(0.85f);
            tapZero.fill(0.0f);
            graph.publishTrackTap(3, 6, model::SidechainTap::PostFader, tapB2.data(), tapB2.data());
            graph.publishTrackTap(0, 3, model::SidechainTap::PostFader, tapZero.data(), tapZero.data());
            graph.resolveKeySparse(physD, keyL, keyR);
            REQUIRE(keyL != nullptr);
            CHECK(keyL[0] == 0.0f); // Track D never reads Track B2's unrelated audio
            graph.endBlock();
        }
    }
}

TEST_CASE("fx.sidechain.bug08: releaseTrackChain publishes SidechainGraph at the block boundary",
          "[engine][fx][sidechain][bug-08]")
{
    FxSlotBank bank;
    banktest::build(bank);
    SidechainGraph graph;
    graph.clear();
    bank.setSidechainGraph(&graph);

    const int scIdx = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "studioComp");
    REQUIRE(scIdx >= 0);

    constexpr int rack = 0;
    constexpr int srcTrack = 0;
    constexpr int targetTrack = 1;
    const model::SidechainSource src{model::BusKind::Track, srcTrack, model::SidechainTap::PostFader, rack};

    bool setupOk = false;
    {
        base::rt::ScopedRealtimeThread rt;
        setupOk = bank.setTrackType(rack, targetTrack, 0, scIdx) &&
                  bank.setTrackKnob(rack, targetTrack, 0, scIdx, 0, 0.0f) &&
                  bank.setTrackKnob(rack, targetTrack, 0, scIdx, 1, 1.0f) &&
                  bank.setTrackKnob(rack, targetTrack, 0, scIdx, 2, 0.0f) &&
                  bank.setTrackKnob(rack, targetTrack, 0, scIdx, 5, 1.0f) &&
                  bank.setTrackSidechain(rack, targetTrack, 0, src);
        bank.flushSidechainGraph();
    }
    REQUIRE(setupOk);

    const int physConsumer = bank.insertSlotForRack(rack, targetTrack, 0);
    REQUIRE(physConsumer >= 0);
    REQUIRE(bank.trackChainFor(rack, targetTrack) >= 0);
    REQUIRE(graph.isSparseCompiled());
    REQUIRE(graph.hasSubscribedTrackTap(rack, srcTrack));
    REQUIRE(graph.hasActiveEdges());

    // Confirm the active outgoing sidechain key is live before releasing the chain.
    const float* preKeyL = nullptr;
    const float* preKeyR = nullptr;
    float preKey0 = -1.0f;
    {
        base::rt::ScopedRealtimeThread rt;
        alignas(16) std::array<float, base::kBlockFrames> tap{}, targetBuf{};
        for (int blk = 0; blk < 8; ++blk)
        {
            graph.beginBlock();
            bank.beginBlock(banktest::context(), false);
            tap.fill(0.9f);
            graph.publishTrackTap(rack, srcTrack, model::SidechainTap::PostFader, tap.data(), tap.data());
            graph.resolveKeySparse(physConsumer, preKeyL, preKeyR);
            if (preKeyL != nullptr)
                preKey0 = preKeyL[0];
            targetBuf.fill(0.01f);
            bank.processTrackChain(rack, targetTrack, targetBuf.data(), targetBuf.data());
            graph.endBlock();
        }
    }
    REQUIRE(preKeyL != nullptr);
    CHECK(preKey0 == 0.9f);
    REQUIRE(bank.physicalSlot(physConsumer).telemetry(0) > 0.2f);

    // Release the track chain directly WITHOUT calling setTrackSidechain(..., {}) first
    // and WITHOUT calling allocateTrackChain() afterward: the dirty flag publishes at the next block boundary.
    bool released = false;
    {
        base::rt::ScopedRealtimeThread rt;
        released = bank.releaseTrackChain(rack, targetTrack);
        bank.flushSidechainGraph();
    }
    REQUIRE(released);
    CHECK(bank.trackChainFor(rack, targetTrack) == -1);
    CHECK_FALSE(graph.hasSubscribedTrackTap(rack, srcTrack));
    CHECK_FALSE(graph.hasActiveEdges());

    const float* postKeyL = nullptr;
    const float* postKeyR = nullptr;
    alignas(16) std::array<float, base::kBlockFrames> postTap{}, postTargetBuf{};
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        bank.beginBlock(banktest::context(), false);
        postTap.fill(0.9f);
        graph.publishTrackTap(rack, srcTrack, model::SidechainTap::PostFader, postTap.data(), postTap.data());
        graph.resolveKeySparse(physConsumer, postKeyL, postKeyR);
        postTargetBuf.fill(0.01f);
        bank.processTrackChain(rack, targetTrack, postTargetBuf.data(), postTargetBuf.data());
        graph.endBlock();
    }
    CHECK(postKeyL == nullptr);
    CHECK(postKeyR == nullptr);
    CHECK_FALSE(bank.sidechains()[static_cast<std::size_t>(physConsumer)].isActive());
    CHECK(postTargetBuf[base::kBlockFrames - 1] == 0.01f);
}

TEST_CASE("fx.sidechain.dirty_coalescing: N mutations coalesce into exactly one compilation at beginBlock",
          "[engine][fx][sidechain][coalescing]")
{
    FxSlotBank bank;
    banktest::build(bank);
    SidechainGraph graph;
    graph.clear();
    bank.setSidechainGraph(&graph);

    const int scIdx = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "studioComp");
    REQUIRE(scIdx >= 0);

    const model::SidechainSource srcA{model::BusKind::Track, 0, model::SidechainTap::PostFader, 0};
    const model::SidechainSource srcB{model::BusKind::Track, 2, model::SidechainTap::PostFader, 0};
    const model::SidechainSource srcC{model::BusKind::Track, 3, model::SidechainTap::PostFader, 0};

    // Baseline: one edge, published once.
    {
        base::rt::ScopedRealtimeThread rt;
        REQUIRE(bank.setTrackType(0, 1, 0, scIdx));
        REQUIRE(bank.setTrackSidechain(0, 1, 0, srcA));
        CHECK(bank.sidechainDirty());
        CHECK(graph.compileCount() == 0u);
        bank.flushSidechainGraph();
    }
    REQUIRE(graph.isSparseCompiled());
    REQUIRE(graph.hasActiveEdges());
    REQUIRE(graph.hasSubscribedTrackTap(0, 0));
    const std::uint64_t baseCount = graph.compileCount();
    CHECK(baseCount == 1u);
    CHECK_FALSE(bank.sidechainDirty());

    // N consecutive mutations without an intermediate publish must not recompile.
    {
        base::rt::ScopedRealtimeThread rt;
        REQUIRE(bank.setTrackSidechain(0, 1, 0, srcB));
        CHECK(bank.sidechainDirty());
        CHECK(graph.compileCount() == baseCount);
        const int chain = bank.allocateTrackChain(1, 2);
        REQUIRE(chain >= 0);
        CHECK(bank.sidechainDirty());
        CHECK(graph.compileCount() == baseCount);
        FxSlotState scene{};
        scene.slot[static_cast<std::size_t>(insertSlot(1, 0))].sidechain = srcC;
        bank.applyScene(scene);
        CHECK(bank.sidechainDirty());
        CHECK(graph.compileCount() == baseCount);
        REQUIRE(bank.setTrackSidechain(0, 1, 0, srcB));
        CHECK(bank.sidechainDirty());
        CHECK(graph.compileCount() == baseCount);
        REQUIRE(bank.setTrackSidechain(0, 2, 0, srcA));
        CHECK(bank.sidechainDirty());
        CHECK(graph.compileCount() == baseCount);
    }
    // Readers still see the pre-mutation compilation.
    CHECK(graph.hasSubscribedTrackTap(0, 0));
    CHECK_FALSE(graph.hasSubscribedTrackTap(0, 2));
    CHECK(graph.compileCount() == baseCount);
    CHECK(bank.sidechainDirty());

    // A single beginBlock() publishes all N mutations as exactly one compilation.
    {
        base::rt::ScopedRealtimeThread rt;
        bank.beginBlock(banktest::context(), false);
    }
    CHECK_FALSE(bank.sidechainDirty());
    CHECK(graph.compileCount() == baseCount + 1u);
    CHECK(graph.hasSubscribedTrackTap(0, 2));

    // Redundant flush/beginBlock without mutations must not recompile.
    {
        base::rt::ScopedRealtimeThread rt;
        bank.flushSidechainGraph();
        CHECK(graph.compileCount() == baseCount + 1u);
        bank.beginBlock(banktest::context(), false);
        CHECK(graph.compileCount() == baseCount + 1u);
    }
}

TEST_CASE("fx.sidechain.double_buffer: readers stay consistent until beginBlock publishes the new compilation",
          "[engine][fx][sidechain][double-buffer]")
{
    FxSlotBank bank;
    banktest::build(bank);
    SidechainGraph graph;
    graph.clear();
    bank.setSidechainGraph(&graph);

    const int scIdx = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "studioComp");
    REQUIRE(scIdx >= 0);

    const model::SidechainSource srcOld{model::BusKind::Track, 0, model::SidechainTap::PostFader, 0};
    const model::SidechainSource srcNew{model::BusKind::Track, 2, model::SidechainTap::PostFader, 0};

    {
        base::rt::ScopedRealtimeThread rt;
        REQUIRE(bank.setTrackType(0, 1, 0, scIdx));
        REQUIRE(bank.setTrackSidechain(0, 1, 0, srcOld));
        bank.flushSidechainGraph();
    }
    const int physC = bank.insertSlotForRack(0, 1, 0);
    REQUIRE(physC >= 0);
    REQUIRE(graph.isSparseCompiled());
    const std::uint64_t baseCount = graph.compileCount();
    const int wavesBefore = graph.trackWaveCount();
    const std::uint16_t wave0Before = graph.trackWave(0);
    REQUIRE(graph.hasSubscribedTrackTap(0, 0));
    REQUIRE_FALSE(graph.hasSubscribedTrackTap(0, 2));
    REQUIRE_FALSE(graph.usesPrevBlockSparse(physC));

    // Old routing resolves the old key.
    {
        base::rt::ScopedRealtimeThread rt;
        alignas(16) std::array<float, base::kBlockFrames> tapOld{}, tapNew{};
        tapOld.fill(0.5f);
        tapNew.fill(0.9f);
        graph.beginBlock();
        graph.publishTrackTap(0, 0, model::SidechainTap::PostFader, tapOld.data(), tapOld.data());
        graph.publishTrackTap(0, 2, model::SidechainTap::PostFader, tapNew.data(), tapNew.data());
        const float* keyL = nullptr;
        const float* keyR = nullptr;
        graph.resolveKeySparse(physC, keyL, keyR);
        REQUIRE(keyL != nullptr);
        CHECK(keyL[0] == 0.5f);
        graph.endBlock();
    }

    // Mutate without publishing: readers must remain on the old compilation.
    {
        base::rt::ScopedRealtimeThread rt;
        REQUIRE(bank.setTrackSidechain(0, 1, 0, srcNew));
        CHECK(bank.sidechainDirty());
    }
    CHECK(graph.compileCount() == baseCount);
    CHECK(graph.hasSubscribedTrackTap(0, 0));
    CHECK_FALSE(graph.hasSubscribedTrackTap(0, 2));
    CHECK(graph.trackWaveCount() == wavesBefore);
    CHECK(graph.trackWave(0) == wave0Before);
    CHECK_FALSE(graph.usesPrevBlockSparse(physC));
    {
        base::rt::ScopedRealtimeThread rt;
        alignas(16) std::array<float, base::kBlockFrames> tapOld{}, tapNew{};
        tapOld.fill(0.5f);
        tapNew.fill(0.9f);
        graph.beginBlock();
        graph.publishTrackTap(0, 0, model::SidechainTap::PostFader, tapOld.data(), tapOld.data());
        graph.publishTrackTap(0, 2, model::SidechainTap::PostFader, tapNew.data(), tapNew.data());
        const float* keyL = nullptr;
        const float* keyR = nullptr;
        graph.resolveKeySparse(physC, keyL, keyR);
        REQUIRE(keyL != nullptr);
        CHECK(keyL[0] == 0.5f);
        graph.endBlock();
    }

    // Publish at the block boundary: readers flip cleanly to the new compilation.
    {
        base::rt::ScopedRealtimeThread rt;
        bank.beginBlock(banktest::context(), false);
    }
    CHECK(graph.compileCount() == baseCount + 1u);
    CHECK_FALSE(bank.sidechainDirty());
    CHECK(graph.hasSubscribedTrackTap(0, 2));
    {
        base::rt::ScopedRealtimeThread rt;
        alignas(16) std::array<float, base::kBlockFrames> tapOld{}, tapNew{};
        tapOld.fill(0.5f);
        tapNew.fill(0.9f);
        graph.beginBlock();
        graph.publishTrackTap(0, 0, model::SidechainTap::PostFader, tapOld.data(), tapOld.data());
        graph.publishTrackTap(0, 2, model::SidechainTap::PostFader, tapNew.data(), tapNew.data());
        const float* keyL = nullptr;
        const float* keyR = nullptr;
        graph.resolveKeySparse(physC, keyL, keyR);
        REQUIRE(keyL != nullptr);
        CHECK(keyL[0] == 0.9f);
        graph.endBlock();
    }
}
