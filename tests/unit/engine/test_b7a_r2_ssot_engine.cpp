// PR-B7A-R2 Pass 2 forensic engine QA suite (engine):
//   - MixerRack.cpp:205,236-282: stripRack() muted/active/ghostKey/scSub/rackFx/xyFx/busy-ramp/null-graph matrix
//     verifying live PreFader & PostInsert taps vs silenced PostFader taps via SidechainGraph::resolveKeySparse().
//   - Sequencer.cpp:165-166: gateFrames() non-concurrent normal + boundary split vs concurrent per-rack masking.
//   - PerfStage.cpp:163: process() non-concurrent scene_ override vs concurrent e.rack & kSceneMask retrigger counts.
//   - EngineBridge.h:101: prefetchFxForRack() bounds checks, OnDemand vs AllTypes, rack slot, allocated &
//     unallocated track chain deduplication.
#include "unit/engine/MixerTestUtil.h"
#include "unit/engine/SeqRig.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/seq/PerfStage.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

using engine::fxbank::SidechainGraph;
using engine::fxbank::sparseMasterSlot;
using engine::fxbank::sparseSendASlot;
using engine::fxbank::sparseSendBSlot;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using mixertest::kN;

namespace
{
struct MulFx final : engine::mix::BusInsert
{
    float gain = 1.0f;
    int calls = 0;

    explicit MulFx(float g = 1.0f) noexcept : gain(g) {}

    void process(float* l, float* r) noexcept override
    {
        ++calls;
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= gain;
            r[i] *= gain;
        }
    }
};

bool allNear(const float* buf, float expected, float eps = 1e-6f) noexcept
{
    if (buf == nullptr)
        return false;
    for (int i = 0; i < kN; ++i)
    {
        if (std::fabs(buf[i] - expected) > eps)
            return false;
    }
    return true;
}

void fillRackDc(engine::BlockBuffers& b, int rack, float value) noexcept
{
    auto& blk = b.rackBus[static_cast<std::size_t>(rack)];
    for (int i = 0; i < kN; ++i)
    {
        blk.l[i] = value;
        blk.r[i] = value;
    }
}

void bindRackTapConsumers(SidechainGraph& g, int rack, bool subPre, bool subPostInsert, bool subPostFader,
                          bool markMuted) noexcept
{
    g.clear();
    if (subPre)
    {
        const SidechainGraph::RouteEndpoint consumer{model::BusKind::Send, 0, 0, model::SidechainTap::PostFader};
        const SidechainGraph::RouteEndpoint source{model::BusKind::Rack, static_cast<std::int8_t>(rack), 0,
                                                   model::SidechainTap::PreFader};
        REQUIRE(g.setRoute(sparseSendASlot(0), consumer, source));
    }
    if (subPostInsert)
    {
        const SidechainGraph::RouteEndpoint consumer{model::BusKind::Send, 0, 1, model::SidechainTap::PostFader};
        const SidechainGraph::RouteEndpoint source{model::BusKind::Rack, static_cast<std::int8_t>(rack), 0,
                                                   model::SidechainTap::PostInsert};
        REQUIRE(g.setRoute(sparseSendBSlot(0), consumer, source));
    }
    if (subPostFader)
    {
        const SidechainGraph::RouteEndpoint consumer{model::BusKind::Master, 0, 0, model::SidechainTap::PostFader};
        const SidechainGraph::RouteEndpoint source{model::BusKind::Rack, static_cast<std::int8_t>(rack), 0,
                                                   model::SidechainTap::PostFader};
        REQUIRE(g.setRoute(sparseMasterSlot(0), consumer, source));
    }
    std::array<std::uint16_t, base::kRacks> mutedTracks{};
    g.setMutedMask(markMuted ? static_cast<std::uint16_t>(1u << rack) : std::uint16_t{0}, mutedTracks);
}

engine::mix::RackBusParams makeRackParams(std::uint8_t volume, std::uint8_t send, std::uint8_t sendB,
                                          bool mute) noexcept
{
    engine::mix::RackBusParams rp{};
    rp.volume = volume;
    rp.pan = 0;
    rp.send = send;
    rp.sendB = sendB;
    rp.mute = mute;
    rp.solo = false;
    rp.outAssign = 0;
    return rp;
}

void runEngineBlocks(engine::Engine& eng, int blocks)
{
    std::vector<float> inL(static_cast<std::size_t>(kN), 0.0f);
    std::vector<float> inR(static_cast<std::size_t>(kN), 0.0f);
    std::vector<std::vector<float>> outs;
    outs.reserve(static_cast<std::size_t>(engine::Engine::kOutputs));
    for (int ch = 0; ch < engine::Engine::kOutputs; ++ch)
        outs.push_back(std::vector<float>(static_cast<std::size_t>(kN), 0.0f));
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    for (int ch = 0; ch < engine::Engine::kOutputs; ++ch)
        outPtrs[static_cast<std::size_t>(ch)] = outs[static_cast<std::size_t>(ch)].data();
    std::array<const float*, 2> inPtrs{inL.data(), inR.data()};
    for (int blk = 0; blk < blocks; ++blk)
    {
        engine::AudioIO io{};
        io.in = inPtrs.data();
        io.numIn = 2;
        io.out = outPtrs.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = kN;
        base::rt::ScopedRealtimeThread rt;
        eng.process(io);
    }
}

engine::BlockBuffers::Timing makeTiming(std::uint8_t scene, bool hasBoundary, std::uint8_t boundaryFrame,
                                        double boundaryPpq = 0.0) noexcept
{
    engine::BlockBuffers::Timing t{};
    t.scene = scene;
    t.pattern = 0;
    t.patternStartPpq = 0.0;
    t.boundary.has = hasBoundary;
    t.boundary.frame = boundaryFrame;
    t.boundary.ppq = boundaryPpq;
    t.preCount = false;
    t.sceneChanged = hasBoundary;
    return t;
}

std::int64_t expectedGateFrames(float steps, double bpm, double sampleRate) noexcept
{
    const double ppf = bpm / (60.0 * sampleRate);
    return static_cast<std::int64_t>(
        std::floor(static_cast<double>(steps) * engine::seq::Sequencer::kStepPpq / ppf + 0.5));
}

} // namespace

TEST_CASE("b7a.r2.engine: MixerRack stripRack muted ghostKey, scSub, busy ramps, and null/empty graph matrix",
          "[b7a-r2][engine][mixer][sidechain]")
{
    constexpr int kRack = 3;
    constexpr float kIn = 0.25f;
    constexpr float kRackGain = 2.0f;
    constexpr float kXyGain = 1.2f;

    SECTION("1. muted + ghostKey + rackFx + matching xyFx")
    {
        mixertest::Rig rig;
        auto graph = std::make_unique<SidechainGraph>();
        bindRackTapConsumers(*graph, kRack, true, true, true, true);
        REQUIRE(((graph->ghostKeyRacksMask() >> kRack) & 1u) != 0u);
        rig.m().setSidechainGraph(graph.get());
        rig.m().setRackBus(0, kRack, makeRackParams(100, 0, 0, true), 0);
        rig.m().prepare(44100.0, kN);
        REQUIRE(rig.m().rackMuteSettledClosed(kRack));

        MulFx rackFx{kRackGain};
        MulFx xyFx{kXyGain};
        rig.hooks.rackFx[static_cast<std::size_t>(kRack)] = &rackFx;
        rig.hooks.xyFx = &xyFx;
        rig.hooks.xyFxTargetRack = kRack;
        rig.hooks.xyFxAwake = true;

        rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << kRack);
        fillRackDc(*rig.b, kRack, kIn);
        graph->beginBlock();
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);

        const float* preL = nullptr;
        const float* preR = nullptr;
        const float* piL = nullptr;
        const float* piR = nullptr;
        const float* pfL = nullptr;
        const float* pfR = nullptr;
        graph->resolveKeySparse(sparseSendASlot(0), preL, preR);
        graph->resolveKeySparse(sparseSendBSlot(0), piL, piR);
        graph->resolveKeySparse(sparseMasterSlot(0), pfL, pfR);

        CHECK(rackFx.calls == 1);
        CHECK(xyFx.calls == 1);
        CHECK(allNear(preL, 0.25f));
        CHECK(allNear(preR, 0.25f));
        CHECK(allNear(piL, 0.60f));
        CHECK(allNear(piR, 0.60f));
        CHECK(allNear(pfL, 0.0f));
        CHECK(allNear(pfR, 0.0f));
        CHECK(rig.m().rackOutputMask() == 0u);
        graph->endBlock();
    }

    SECTION("2. muted + ghostKey + rackFx + mismatched xyFxTargetRack")
    {
        mixertest::Rig rig;
        auto graph = std::make_unique<SidechainGraph>();
        bindRackTapConsumers(*graph, kRack, true, true, true, true);
        rig.m().setSidechainGraph(graph.get());
        rig.m().setRackBus(0, kRack, makeRackParams(100, 0, 0, true), 0);
        rig.m().setRackBus(0, kRack + 1, makeRackParams(100, 0, 0, true), 0);
        rig.m().prepare(44100.0, kN);

        MulFx rackFx{kRackGain};
        MulFx xyFx{kXyGain};
        rig.hooks.rackFx[static_cast<std::size_t>(kRack)] = &rackFx;
        rig.hooks.xyFx = &xyFx;
        rig.hooks.xyFxTargetRack = kRack + 1;
        rig.hooks.xyFxAwake = true;

        rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << kRack);
        fillRackDc(*rig.b, kRack, kIn);
        graph->beginBlock();
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);

        const float* preL = nullptr;
        const float* preR = nullptr;
        const float* piL = nullptr;
        const float* piR = nullptr;
        const float* pfL = nullptr;
        const float* pfR = nullptr;
        graph->resolveKeySparse(sparseSendASlot(0), preL, preR);
        graph->resolveKeySparse(sparseSendBSlot(0), piL, piR);
        graph->resolveKeySparse(sparseMasterSlot(0), pfL, pfR);

        CHECK(rackFx.calls == 1);
        CHECK(xyFx.calls == 0);
        CHECK(allNear(preL, 0.25f));
        CHECK(allNear(preR, 0.25f));
        CHECK(allNear(piL, 0.50f));
        CHECK(allNear(piR, 0.50f));
        CHECK(allNear(pfL, 0.0f));
        CHECK(allNear(pfR, 0.0f));
        graph->endBlock();
    }

    SECTION("3. muted + ghostKey + null rackFx + matching xyFx")
    {
        mixertest::Rig rig;
        auto graph = std::make_unique<SidechainGraph>();
        bindRackTapConsumers(*graph, kRack, true, true, true, true);
        rig.m().setSidechainGraph(graph.get());
        rig.m().setRackBus(0, kRack, makeRackParams(100, 0, 0, true), 0);
        rig.m().prepare(44100.0, kN);

        MulFx xyFx{kXyGain};
        rig.hooks.rackFx[static_cast<std::size_t>(kRack)] = nullptr;
        rig.hooks.xyFx = &xyFx;
        rig.hooks.xyFxTargetRack = kRack;
        rig.hooks.xyFxAwake = true;

        rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << kRack);
        fillRackDc(*rig.b, kRack, kIn);
        graph->beginBlock();
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);

        const float* preL = nullptr;
        const float* preR = nullptr;
        const float* piL = nullptr;
        const float* piR = nullptr;
        const float* pfL = nullptr;
        const float* pfR = nullptr;
        graph->resolveKeySparse(sparseSendASlot(0), preL, preR);
        graph->resolveKeySparse(sparseSendBSlot(0), piL, piR);
        graph->resolveKeySparse(sparseMasterSlot(0), pfL, pfR);

        CHECK(xyFx.calls == 1);
        CHECK(allNear(preL, 0.25f));
        CHECK(allNear(preR, 0.25f));
        CHECK(allNear(piL, 0.30f));
        CHECK(allNear(piR, 0.30f));
        CHECK(allNear(pfL, 0.0f));
        CHECK(allNear(pfR, 0.0f));
        graph->endBlock();
    }

    SECTION("4. muted + ghostKey + busy volume, send, and sendB ramps")
    {
        mixertest::Rig rig;
        auto graph = std::make_unique<SidechainGraph>();
        bindRackTapConsumers(*graph, kRack, true, true, true, true);
        rig.m().setSidechainGraph(graph.get());
        rig.m().setRackBus(0, kRack, makeRackParams(100, 0, 0, true), 0);
        rig.m().prepare(44100.0, kN);
        rig.m().setRackBus(0, kRack, makeRackParams(40, 60, 50, true), 0);
        REQUIRE(rig.m().rackRampsBusy(kRack));

        MulFx rackFx{kRackGain};
        MulFx xyFx{kXyGain};
        rig.hooks.rackFx[static_cast<std::size_t>(kRack)] = &rackFx;
        rig.hooks.xyFx = &xyFx;
        rig.hooks.xyFxTargetRack = kRack;
        rig.hooks.xyFxAwake = true;

        rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << kRack);
        fillRackDc(*rig.b, kRack, kIn);
        graph->beginBlock();
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);

        const float* preL = nullptr;
        const float* preR = nullptr;
        const float* piL = nullptr;
        const float* piR = nullptr;
        const float* pfL = nullptr;
        const float* pfR = nullptr;
        graph->resolveKeySparse(sparseSendASlot(0), preL, preR);
        graph->resolveKeySparse(sparseSendBSlot(0), piL, piR);
        graph->resolveKeySparse(sparseMasterSlot(0), pfL, pfR);

        CHECK(rackFx.calls == 1);
        CHECK(xyFx.calls == 1);
        CHECK(allNear(preL, 0.25f));
        CHECK(allNear(preR, 0.25f));
        CHECK(allNear(piL, 0.60f));
        CHECK(allNear(piR, 0.60f));
        CHECK(allNear(pfL, 0.0f));
        CHECK(allNear(pfR, 0.0f));
        graph->endBlock();

        for (int blk = 0; blk < 4; ++blk)
        {
            rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << kRack);
            fillRackDc(*rig.b, kRack, kIn);
            graph->beginBlock();
            rig.m().processRacks(*rig.b, rig.hooks, nullptr);
            graph->endBlock();
        }
        CHECK_FALSE(rig.m().rackRampsBusy(kRack));
    }

    SECTION("5. muted + !ghostKey + scSub (PostFader only, rackFx skipped)")
    {
        mixertest::Rig rig;
        auto graph = std::make_unique<SidechainGraph>();
        bindRackTapConsumers(*graph, kRack, false, false, true, true);
        REQUIRE(graph->hasSubscribedRackTap(kRack));
        REQUIRE(((graph->ghostKeyRacksMask() >> kRack) & 1u) == 0u);
        rig.m().setSidechainGraph(graph.get());
        rig.m().setRackBus(0, kRack, makeRackParams(100, 0, 0, true), 0);
        rig.m().prepare(44100.0, kN);

        MulFx rackFx{kRackGain};
        MulFx xyFx{kXyGain};
        rig.hooks.rackFx[static_cast<std::size_t>(kRack)] = &rackFx;
        rig.hooks.xyFx = &xyFx;
        rig.hooks.xyFxTargetRack = kRack;
        rig.hooks.xyFxAwake = true;

        rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << kRack);
        fillRackDc(*rig.b, kRack, kIn);
        graph->beginBlock();
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);

        const float* pfL = nullptr;
        const float* pfR = nullptr;
        graph->resolveKeySparse(sparseMasterSlot(0), pfL, pfR);
        CHECK(rackFx.calls == 0);
        CHECK(xyFx.calls == 0);
        CHECK(allNear(pfL, 0.0f));
        CHECK(allNear(pfR, 0.0f));
        graph->endBlock();
    }

    SECTION("6. muted + !active + busy + scSub (null rackFx, activeRacksMask = 0)")
    {
        mixertest::Rig rig;
        auto graph = std::make_unique<SidechainGraph>();
        bindRackTapConsumers(*graph, kRack, true, true, true, true);
        rig.m().setSidechainGraph(graph.get());
        rig.m().setRackBus(0, kRack, makeRackParams(100, 0, 0, true), 0);
        rig.m().prepare(44100.0, kN);
        rig.m().setRackBus(0, kRack, makeRackParams(20, 40, 30, true), 0);
        REQUIRE(rig.m().rackRampsBusy(kRack));

        rig.hooks.rackFx[static_cast<std::size_t>(kRack)] = nullptr;
        rig.hooks.xyFx = nullptr;
        rig.b->activeRacksMask = 0u;
        fillRackDc(*rig.b, kRack, kIn);
        graph->beginBlock();
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);

        const float* preL = nullptr;
        const float* preR = nullptr;
        const float* piL = nullptr;
        const float* piR = nullptr;
        const float* pfL = nullptr;
        const float* pfR = nullptr;
        graph->resolveKeySparse(sparseSendASlot(0), preL, preR);
        graph->resolveKeySparse(sparseSendBSlot(0), piL, piR);
        graph->resolveKeySparse(sparseMasterSlot(0), pfL, pfR);

        CHECK(allNear(preL, 0.0f));
        CHECK(allNear(preR, 0.0f));
        CHECK(allNear(piL, 0.0f));
        CHECK(allNear(piR, 0.0f));
        CHECK(allNear(pfL, 0.0f));
        CHECK(allNear(pfR, 0.0f));
        CHECK(rig.m().rackOutputMask() == 0u);
        graph->endBlock();
    }

    SECTION("7. muted with nullptr vs empty SidechainGraph")
    {
        for (const bool useEmptyGraph : {false, true})
        {
            mixertest::Rig rig;
            auto emptyGraph = std::make_unique<SidechainGraph>();
            rig.m().setSidechainGraph(useEmptyGraph ? emptyGraph.get() : nullptr);
            rig.m().setRackBus(0, kRack, makeRackParams(100, 0, 0, true), 0);
            rig.m().prepare(44100.0, kN);

            MulFx rackFx{kRackGain};
            rig.hooks.rackFx[static_cast<std::size_t>(kRack)] = &rackFx;
            rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << kRack);
            fillRackDc(*rig.b, kRack, kIn);
            rig.m().processRacks(*rig.b, rig.hooks, nullptr);

            CHECK(rackFx.calls == 0);
            CHECK(rig.m().rackOutputMask() == 0u);
        }
    }

    SECTION("8. unmuted + scSub publishes live PreFader, PostInsert, and PostFader")
    {
        mixertest::Rig rig;
        auto graph = std::make_unique<SidechainGraph>();
        bindRackTapConsumers(*graph, kRack, true, true, true, false);
        rig.m().setSidechainGraph(graph.get());
        rig.m().setRackBus(0, kRack, makeRackParams(100, 0, 0, false), 0);
        rig.m().prepare(44100.0, kN);

        MulFx rackFx{kRackGain};
        MulFx xyFx{kXyGain};
        rig.hooks.rackFx[static_cast<std::size_t>(kRack)] = &rackFx;
        rig.hooks.xyFx = &xyFx;
        rig.hooks.xyFxTargetRack = kRack;
        rig.hooks.xyFxAwake = true;

        rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << kRack);
        fillRackDc(*rig.b, kRack, kIn);
        graph->beginBlock();
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);

        const float* preL = nullptr;
        const float* preR = nullptr;
        const float* piL = nullptr;
        const float* piR = nullptr;
        const float* pfL = nullptr;
        const float* pfR = nullptr;
        graph->resolveKeySparse(sparseSendASlot(0), preL, preR);
        graph->resolveKeySparse(sparseSendBSlot(0), piL, piR);
        graph->resolveKeySparse(sparseMasterSlot(0), pfL, pfR);

        CHECK(rackFx.calls == 1);
        CHECK(xyFx.calls == 1);
        CHECK(allNear(preL, 0.25f));
        CHECK(allNear(preR, 0.25f));
        CHECK(allNear(piL, 0.60f));
        CHECK(allNear(piR, 0.60f));
        CHECK(allNear(pfL, 0.60f));
        CHECK(allNear(pfR, 0.60f));
        CHECK(((rig.m().rackOutputMask() >> kRack) & 1u) != 0u);
        graph->endBlock();
    }

    SECTION("producer-side PostFader silence holds even when SidechainGraph markMuted=false (kills M-B8-07)")
    {
        mixertest::Rig rig;
        auto graph = std::make_unique<SidechainGraph>();
        bindRackTapConsumers(*graph, kRack, /*subPre=*/true, /*subPostInsert=*/true, /*subPostFader=*/true,
                             /*markMuted=*/false);
        REQUIRE(((graph->ghostKeyRacksMask() >> kRack) & 1u) != 0u);
        rig.m().setSidechainGraph(graph.get());
        rig.m().setRackBus(0, kRack, makeRackParams(100, 0, 0, true), 0);
        rig.m().prepare(44100.0, kN);
        REQUIRE(rig.m().rackMuteSettledClosed(kRack));

        MulFx rackFx{kRackGain};
        MulFx xyFx{kXyGain};
        rig.hooks.rackFx[static_cast<std::size_t>(kRack)] = &rackFx;
        rig.hooks.xyFx = &xyFx;
        rig.hooks.xyFxTargetRack = kRack;
        rig.hooks.xyFxAwake = true;

        rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << kRack);
        fillRackDc(*rig.b, kRack, kIn);
        graph->beginBlock();
        // Pre-seed PostFader tap with non-zero DC so deleting or mutating MixerRack.cpp:267
        // (publishRackTap(..., PostFader, nullptr, nullptr)) cannot hide behind unresolved silence.
        std::array<float, kN> stale{};
        stale.fill(0.77f);
        graph->publishRackTap(kRack, model::SidechainTap::PostFader, stale.data(), stale.data());
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);

        const float* preL = nullptr;
        const float* preR = nullptr;
        const float* piL = nullptr;
        const float* piR = nullptr;
        const float* pfL = nullptr;
        const float* pfR = nullptr;
        graph->resolveKeySparse(sparseSendASlot(0), preL, preR);
        graph->resolveKeySparse(sparseSendBSlot(0), piL, piR);
        graph->resolveKeySparse(sparseMasterSlot(0), pfL, pfR);

        CHECK(rackFx.calls == 1);
        CHECK(xyFx.calls == 1);
        CHECK(allNear(preL, 0.25f));
        CHECK(allNear(preR, 0.25f));
        CHECK(allNear(piL, 0.60f));
        CHECK(allNear(piR, 0.60f));
        CHECK(pfL != pfR);
        CHECK(allNear(pfL, 0.0f));
        CHECK(allNear(pfR, 0.0f));
        CHECK(rig.m().rackOutputMask() == 0u);
        graph->endBlock();
    }
}

TEST_CASE("b7a.r2.engine: Sequencer::gateFrames non-concurrent boundary vs concurrent per-rack masking",
          "[b7a-r2][engine][sequencer]")
{
    seqtest::Rig rig;
    rig.seq.setGateSteps(0, 0, 1.0f);
    rig.seq.setGateSteps(2, 0, 2.0f);
    rig.seq.setGateSteps(3, 0, 4.0f);
    rig.seq.setGateSteps(5, 0, 8.0f);

    const std::int64_t g1 = expectedGateFrames(1.0f, rig.clock.bpm, rig.clock.sampleRate);
    const std::int64_t g2 = expectedGateFrames(2.0f, rig.clock.bpm, rig.clock.sampleRate);
    const std::int64_t g4 = expectedGateFrames(4.0f, rig.clock.bpm, rig.clock.sampleRate);
    const std::int64_t g8 = expectedGateFrames(8.0f, rig.clock.bpm, rig.clock.sampleRate);

    rig.clock.play(0.0);

    // Block 1: non-concurrent, scene 2, no boundary.
    rig.seq.setConcurrentRacks(false);
    const auto ctx1 = rig.clock.next();
    rig.seq.collect(ctx1, makeTiming(2, false, 0), rig.router);

    NoteEvent ev{};
    ev.kind = NoteKind::On;
    ev.track = 0;
    ev.frame = 10;
    ev.rack = 0;
    CHECK(rig.seq.gateFrames(ev) == g2);
    ev.rack = 5;
    CHECK(rig.seq.gateFrames(ev) == g2);
    ev.rack = 16;
    CHECK(rig.seq.gateFrames(ev) == g2);

    // Block 2: non-concurrent, switch boundary at frame 32 from scene 2 -> scene 3.
    const auto ctx2 = rig.clock.next();
    const double midPpq = ctx2.ppqStart + (ctx2.ppqEnd - ctx2.ppqStart) * 0.5;
    rig.seq.collect(ctx2, makeTiming(3, true, 32, midPpq), rig.router);

    ev.frame = 10;
    ev.rack = 0;
    CHECK(rig.seq.gateFrames(ev) == g2);
    ev.rack = 5;
    CHECK(rig.seq.gateFrames(ev) == g2);
    ev.frame = 31;
    CHECK(rig.seq.gateFrames(ev) == g2);

    ev.frame = 32;
    ev.rack = 0;
    CHECK(rig.seq.gateFrames(ev) == g4);
    ev.rack = 5;
    CHECK(rig.seq.gateFrames(ev) == g4);
    ev.frame = 63;
    CHECK(rig.seq.gateFrames(ev) == g4);

    // Concurrent mode: step.rack & kSceneMask selects gate regardless of boundary or frame.
    rig.seq.setConcurrentRacks(true);
    ev.frame = 10;
    ev.rack = 0;
    CHECK(rig.seq.gateFrames(ev) == g1);
    ev.rack = 3;
    CHECK(rig.seq.gateFrames(ev) == g4);
    ev.rack = 5;
    CHECK(rig.seq.gateFrames(ev) == g8);
    ev.rack = 16;
    CHECK(rig.seq.gateFrames(ev) == g1);

    ev.frame = 40;
    ev.rack = 0;
    CHECK(rig.seq.gateFrames(ev) == g1);
    ev.rack = 5;
    CHECK(rig.seq.gateFrames(ev) == g8);
    ev.rack = 16;
    CHECK(rig.seq.gateFrames(ev) == g1);

    // Non-note kind produces zero gate.
    ev.kind = NoteKind::LockOnly;
    CHECK(rig.seq.gateFrames(ev) == 0);
}

TEST_CASE("b7a.r2.engine: PerfStage non-concurrent scene_ override vs concurrent e.rack masking",
          "[b7a-r2][engine][perfstage]")
{
    auto pumpPerf = [](seqtest::Rig& rig, engine::seq::PerfStage& perf, std::uint8_t scene, int blocks,
                       std::vector<NoteEvent>& outRetrigs)
    {
        for (int b = 0; b < blocks; ++b)
        {
            const auto ctx = rig.clock.next();
            const auto timing = makeTiming(scene, false, 0);
            perf.process(ctx, timing, rig.router);
            for (const auto& ev : rig.router.pendingEvents())
            {
                if (ev.source == NoteSource::Retrigger && ev.kind == NoteKind::On)
                    outRetrigs.push_back(ev);
            }
            rig.router.process();
            perf.afterRouter(rig.router);
        }
    };

    SECTION("non-concurrent mode ignores non-zero e.rack and uses scene_")
    {
        seqtest::Rig rig;
        engine::seq::PerfStage perf;
        perf.prepare(rig.clock.sampleRate);
        perf.setSequencer(&rig.seq);
        rig.seq.setConcurrentRacks(false);
        perf.setRetrig(0, 1, 4, 0); // 3 repeats on scene 0
        perf.setRetrig(5, 1, 2, 0); // 1 repeat on rack 5 (must be ignored)
        rig.clock.play(0.0);

        NoteEvent step{};
        step.kind = NoteKind::On;
        step.source = NoteSource::Sequencer;
        step.rack = 5;
        step.track = 1;
        step.velocity = 100;
        step.frame = 0;
        REQUIRE(rig.router.push(step));

        std::vector<NoteEvent> retrigs;
        retrigs.reserve(16);
        pumpPerf(rig, perf, 0, 200, retrigs);

        REQUIRE(retrigs.size() == 3u);
        for (const auto& ev : retrigs)
            CHECK(ev.track == 1);
    }

    SECTION("concurrent mode routes retriggers per e.rack & kSceneMask including rack 15 and drops OOB rack 16")
    {
        seqtest::Rig rig;
        engine::seq::PerfStage perf;
        perf.prepare(rig.clock.sampleRate);
        perf.setSequencer(&rig.seq);
        rig.seq.setConcurrentRacks(true);
        perf.setRetrig(0, 2, 2, 0);  // 1 repeat per hit
        perf.setRetrig(3, 2, 3, 0);  // 2 repeats
        perf.setRetrig(5, 2, 5, 0);  // 4 repeats
        perf.setRetrig(15, 2, 4, 0); // 3 repeats
        rig.clock.play(0.0);

        auto pushStep = [&](std::int8_t rack, int track)
        {
            NoteEvent step{};
            step.kind = NoteKind::On;
            step.source = NoteSource::Sequencer;
            step.rack = rack;
            step.track = static_cast<std::uint8_t>(track);
            step.velocity = 100;
            step.frame = 0;
            REQUIRE(rig.router.push(step));
        };

        std::vector<NoteEvent> retrigs;
        retrigs.reserve(32);
        std::array<int, base::kRacks> perRack{};

        // Fire valid racks 0, 3, 5, 15 on track 2, then confirm OOB rack 16 is consumed with 0 extra repeats.
        pushStep(0, 2);
        pushStep(3, 2);
        pushStep(5, 2);
        pushStep(15, 2);
        pumpPerf(rig, perf, 0, 200, retrigs);

        pushStep(16, 2);
        pumpPerf(rig, perf, 0, 200, retrigs);

        for (const auto& ev : retrigs)
            ++perRack[static_cast<std::size_t>(ev.rack & (base::kRacks - 1))];

        CHECK(retrigs.size() == 10u);
        CHECK(perRack[0] == 1);  // rack 0 (2 - 1)
        CHECK(perRack[3] == 2);  // rack 3 (3 - 1)
        CHECK(perRack[5] == 4);  // rack 5 (5 - 1)
        CHECK(perRack[15] == 3); // rack 15 (4 - 1)
    }
}

TEST_CASE("b7a.r2.engine: EngineBridge::prefetchFxForRack bounds, OnDemand vs AllTypes, allocated & unallocated dedup",
          "[b7a-r2][engine][bridge][fx]")
{
    SECTION("OnDemand mode")
    {
        auto eng = std::make_unique<engine::Engine>();
        engine::EngineConfig cfg{};
        cfg.fxInstances = ::fx::Instances::OnDemand;
        eng->prepare(cfg);
        engine::bridge::EngineBridge bridge{*eng};

        // Bounds rejections.
        CHECK_FALSE(bridge.prefetchFxForRack(0, -1, 0));
        CHECK_FALSE(bridge.prefetchFxForRack(0, engine::fxbank::kFxSlots, 0));
        CHECK_FALSE(bridge.prefetchFxForRack(0, 0, -1));
        CHECK_FALSE(bridge.prefetchFxForRack(0, 0, 64));

        // Rack slot prefetch.
        const int rackLogical = engine::fxbank::rackSlot(2, 0);
        REQUIRE(eng->fx().instances() == ::fx::Instances::OnDemand);
        CHECK(bridge.prefetchFxForRack(2, rackLogical, 0));
        CHECK_FALSE(bridge.prefetchFxForRack(2, rackLogical, 0));

        // Allocated track chain (3, 2).
        REQUIRE(eng->fx().allocateTrackChain(3, 2) >= 0);
        const int allocSlot = engine::fxbank::insertSlot(2, 0);
        CHECK(bridge.prefetchFxForRack(3, allocSlot, 0));
        CHECK_FALSE(bridge.prefetchFxForRack(3, allocSlot, 0));

        // Unallocated track chain (12, 4) deduplicates repeated same-type requests via unallocTrackSent_.
        REQUIRE(eng->fx().insertSlotForRack(12, 4, 0) < 0);
        const int unallocSlot = engine::fxbank::insertSlot(4, 0);
        CHECK(bridge.prefetchFxForRack(12, unallocSlot, 0));
        CHECK_FALSE(bridge.prefetchFxForRack(12, unallocSlot, 0));
        CHECK(bridge.prefetchFxForRack(12, unallocSlot, 1));

        runEngineBlocks(*eng, 4);
        bridge.collect();
        CHECK(bridge.dropped() == 0u);
    }

    SECTION("AllTypes mode never prefetches")
    {
        auto eng = std::make_unique<engine::Engine>();
        engine::EngineConfig cfg{};
        cfg.fxInstances = ::fx::Instances::AllTypes;
        eng->prepare(cfg);
        engine::bridge::EngineBridge bridge{*eng};

        REQUIRE(eng->fx().instances() == ::fx::Instances::AllTypes);
        CHECK_FALSE(bridge.prefetchFxForRack(2, engine::fxbank::rackSlot(2, 0), 0));
        REQUIRE(eng->fx().allocateTrackChain(3, 2) >= 0);
        CHECK_FALSE(bridge.prefetchFxForRack(3, engine::fxbank::insertSlot(2, 0), 0));
        REQUIRE(eng->fx().insertSlotForRack(12, 4, 0) < 0);
        CHECK_FALSE(bridge.prefetchFxForRack(12, engine::fxbank::insertSlot(4, 0), 0));
    }
}
