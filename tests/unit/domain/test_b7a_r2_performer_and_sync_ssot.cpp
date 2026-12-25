// PR-B7A-R2 Pass 2 forensic domain QA suite (domain):
//   - Performer.cpp:288-314 / Performer.h:270: padPress() and padPressForRack() shared postPadNote() boundary checks
//     (OOB rack/pad, NaN/+Inf/-Inf, rounding/clamping, directPads, null bridge, Fixed velocity curve).
//   - EngineSync.cpp:108: syncFxSlot() calls prefetchFxForRack(targetScene, globalSlot, settings.type) across
//     Track/Rack/SendA/SendB/Master on Racks 3, 12, 5 + OOB scene/unit while focusedRack = 0.
#include "domain/EngineSync.h"
#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
#include "domain/Performer.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "model/Enums.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstddef>
#include <limits>
#include <memory>
#include <vector>

namespace
{
void runBlocks(engine::Engine& eng, int blocks)
{
    std::vector<float> inL(static_cast<std::size_t>(engine::kBlockFrames), 0.0f);
    std::vector<float> inR(static_cast<std::size_t>(engine::kBlockFrames), 0.0f);
    std::vector<std::vector<float>> bufs;
    bufs.reserve(static_cast<std::size_t>(engine::Engine::kOutputs));
    for (int ch = 0; ch < engine::Engine::kOutputs; ++ch)
        bufs.push_back(std::vector<float>(static_cast<std::size_t>(engine::kBlockFrames), 0.0f));
    std::array<float*, engine::Engine::kOutputs> out{};
    for (int ch = 0; ch < engine::Engine::kOutputs; ++ch)
        out[static_cast<std::size_t>(ch)] = bufs[static_cast<std::size_t>(ch)].data();
    std::array<const float*, 2> in{inL.data(), inR.data()};
    for (int blk = 0; blk < blocks; ++blk)
    {
        engine::AudioIO io{};
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        eng.process(io);
    }
}

void drainAll(engine::Engine& eng, engine::bridge::EngineBridge& bridge)
{
    for (int round = 0; round < 32 && bridge.queuedApprox() > 0; ++round)
    {
        runBlocks(eng, 4);
        bridge.collect();
    }
    runBlocks(eng, 4);
    bridge.collect();
}
} // namespace

TEST_CASE("b7a.r2.domain: Performer padPress and padPressForRack share postPadNote clamping and guards",
          "[b7a-r2][domain][performer]")
{
    SECTION("online Performer posts exact rack, track, and clamped/rounded velocity")
    {
        auto engine = std::make_unique<engine::Engine>();
        engine->prepare(engine::EngineConfig{});
        engine::bridge::EngineBridge bridge{*engine};
        edit::CommandBus bus;
        domain::Performer perf{bus, &bridge};

        // OOB rack / pad and non-finite velocities emit nothing.
        CHECK(perf.padPressForRack(-1, 0, 100.0f) == 0);
        CHECK(perf.padPressForRack(base::kRacks, 0, 100.0f) == 0);
        CHECK(perf.padPressForRack(2, -1, 100.0f) == 0);
        CHECK(perf.padPressForRack(2, base::kPads, 100.0f) == 0);
        CHECK(perf.padPress(-1, 100) == 0);
        CHECK(perf.padPress(base::kPads, 100) == 0);
        CHECK(perf.padPressForRack(2, 3, std::numeric_limits<float>::quiet_NaN()) == 0);
        CHECK(perf.padPressForRack(2, 3, std::numeric_limits<float>::infinity()) == 0);
        CHECK(perf.padPressForRack(2, 3, -std::numeric_limits<float>::infinity()) == 0);

        // Negative / zero / sub-0.5 velocities round to 0 and post nothing.
        CHECK(perf.padPressForRack(2, 3, -5.0f) == 0);
        CHECK(perf.padPressForRack(2, 3, 0.0f) == 0);
        CHECK(perf.padPressForRack(2, 3, 0.4f) == 0);
        engine->router().process();
        bridge.drain(*engine);
        CHECK(engine->router().pendingEvents().empty());

        // Valid rounding & clamping cases posted via postPadNote.
        CHECK(perf.padPressForRack(2, 3, 0.6f) == 1);
        CHECK(perf.padPressForRack(4, 5, 1.0f) == 1);
        CHECK(perf.padPressForRack(6, 7, 64.6f) == 65);
        CHECK(perf.padPressForRack(8, 9, 127.0f) == 127);
        CHECK(perf.padPressForRack(10, 11, 200.0f) == 127);
        CHECK(perf.padPress(12, 91) == 91);

        engine->router().process();
        bridge.drain(*engine);
        const auto events = engine->router().pendingEvents();
        REQUIRE(events.size() == 6u);
        CHECK(events[0].rack == 2);
        CHECK(events[0].track == 3);
        CHECK(events[0].velocity == 1);
        CHECK(events[1].rack == 4);
        CHECK(events[1].track == 5);
        CHECK(events[1].velocity == 1);
        CHECK(events[2].rack == 6);
        CHECK(events[2].track == 7);
        CHECK(events[2].velocity == 65);
        CHECK(events[3].rack == 8);
        CHECK(events[3].track == 9);
        CHECK(events[3].velocity == 127);
        CHECK(events[4].rack == 10);
        CHECK(events[4].track == 11);
        CHECK(events[4].velocity == 127);
        CHECK(events[5].rack == 0); // -1 resolves to focusedRack_ (0)
        CHECK(events[5].track == 12);
        CHECK(events[5].velocity == 91);

        // directPads reports velocity without queueing into bridge.
        engine->router().process();
        perf.setDirectPads(true);
        CHECK(perf.padPressForRack(3, 4, 88.0f) == 88);
        CHECK(perf.padPress(4, 77) == 77);
        bridge.drain(*engine);
        CHECK(engine->router().pendingEvents().empty());

        // Fixed curve overrides positive raw velocity.
        perf.setDirectPads(false);
        domain::PadFeel fixed{};
        fixed.curve = domain::VelocityCurve::Fixed;
        fixed.fixed = 73;
        fixed.velocityOn = true;
        perf.setFeel(fixed);
        CHECK(perf.padPressForRack(1, 2, 12.0f) == 73);
        CHECK(perf.padPress(2, 12) == 73);
        bridge.drain(*engine);
        const auto fixedEvents = engine->router().pendingEvents();
        REQUIRE(fixedEvents.size() == 2u);
        CHECK(fixedEvents[0].velocity == 73);
        CHECK(fixedEvents[1].velocity == 73);
    }

    SECTION("null bridge returns 0 safely")
    {
        edit::CommandBus bus;
        domain::Performer offline{bus, nullptr};
        CHECK(offline.padPress(0, 100) == 0);
        CHECK(offline.padPressForRack(0, 0, 100.0f) == 0);
    }
}

TEST_CASE("b7a.r2.domain: EngineSync::syncFxSlot prefetches target rack slots while focusedRack stays 0",
          "[b7a-r2][domain][enginesync][fx]")
{
    auto engine = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg{};
    cfg.fxInstances = ::fx::Instances::OnDemand;
    engine->prepare(cfg);
    engine::bridge::EngineBridge bridge{*engine};
    domain::EngineSync sync{bridge, engine->fx()};

    REQUIRE(engine->fx().focusedRack() == 0);
    REQUIRE(engine->fx().allocateTrackChain(3, 2) >= 0);
    REQUIRE(engine->fx().allocateTrackChain(12, 4) >= 0);

    auto p = model::newProject();
    const domain::ChainAddress trk3{domain::ChainTarget::Track, 2, 0};
    const domain::ChainAddress trk12{domain::ChainTarget::Track, 4, 0};
    const domain::ChainAddress rack5{domain::ChainTarget::Rack, 5, 0};
    const domain::ChainAddress sendA{domain::ChainTarget::Send, 0, 0};
    const domain::ChainAddress sendB{domain::ChainTarget::Send, 1, 0};
    const domain::ChainAddress master{domain::ChainTarget::Master, 0, 0};

    domain::mutableChainSlotOf(*p, 3, trk3).type = model::EffectType::Reverb;
    domain::mutableChainSlotOf(*p, 12, trk12).type = model::EffectType::Chorus;
    domain::mutableChainSlotOf(*p, 5, rack5).type = model::EffectType::StudioEq;
    domain::mutableChainSlotOf(*p, 0, sendA).type = model::EffectType::MultiDelay;
    domain::mutableChainSlotOf(*p, 0, sendB).type = model::EffectType::Compressor;
    domain::mutableChainSlotOf(*p, 0, master).type = model::EffectType::AutoFilter;

    // OOB scene / unit rejected cleanly.
    CHECK_FALSE(sync.syncFxSlot(*p, -1, trk3));
    CHECK_FALSE(sync.syncFxSlot(*p, base::kScenes, trk3));
    CHECK_FALSE(sync.syncFxSlot(*p, 3, {domain::ChainTarget::Track, 2, base::kTrackChainMax}));

    CHECK(sync.syncFxSlot(*p, 3, trk3));
    CHECK(sync.syncFxSlot(*p, 12, trk12));
    CHECK(sync.syncFxSlot(*p, 5, rack5));
    CHECK(sync.syncFxSlot(*p, 0, sendA));
    CHECK(sync.syncFxSlot(*p, 0, sendB));
    CHECK(sync.syncFxSlot(*p, 0, master));

    drainAll(*engine, bridge);

    const int trk3Global = domain::toGlobalFxSlot(trk3);
    const int trk12Global = domain::toGlobalFxSlot(trk12);
    const int rack5Global = domain::toGlobalFxSlot(rack5);
    const int sendAGlobal = domain::toGlobalFxSlot(sendA);
    const int sendBGlobal = domain::toGlobalFxSlot(sendB);
    const int masterGlobal = domain::toGlobalFxSlot(master);

    const auto expectedTrk3 = engine::fxbank::settingsOf(domain::chainSlotOf(*p, 3, trk3), ::fx::SlotKind::Insert,
                                                         engine->fx().types(::fx::SlotKind::Insert));
    const auto expectedTrk12 = engine::fxbank::settingsOf(domain::chainSlotOf(*p, 12, trk12), ::fx::SlotKind::Insert,
                                                          engine->fx().types(::fx::SlotKind::Insert));
    const auto expectedRack5 = engine::fxbank::settingsOf(domain::chainSlotOf(*p, 5, rack5), ::fx::SlotKind::Insert,
                                                          engine->fx().types(::fx::SlotKind::Insert));
    const auto expectedSendA = engine::fxbank::settingsOf(domain::chainSlotOf(*p, 0, sendA), ::fx::SlotKind::Send,
                                                          engine->fx().types(::fx::SlotKind::Send));
    const auto expectedSendB = engine::fxbank::settingsOf(domain::chainSlotOf(*p, 0, sendB), ::fx::SlotKind::Send,
                                                          engine->fx().types(::fx::SlotKind::Send));
    const auto expectedMaster = engine::fxbank::settingsOf(domain::chainSlotOf(*p, 0, master), ::fx::SlotKind::Master,
                                                           engine->fx().types(::fx::SlotKind::Master));

    CHECK(engine->fxScene(3).slot[static_cast<std::size_t>(trk3Global)].type == expectedTrk3.type);
    CHECK(engine->fxScene(12).slot[static_cast<std::size_t>(trk12Global)].type == expectedTrk12.type);
    CHECK(engine->fxScene(5).slot[static_cast<std::size_t>(rack5Global)].type == expectedRack5.type);
    CHECK(engine->fxScene(0).slot[static_cast<std::size_t>(sendAGlobal)].type == expectedSendA.type);
    CHECK(engine->fxScene(0).slot[static_cast<std::size_t>(sendBGlobal)].type == expectedSendB.type);
    CHECK(engine->fxScene(0).slot[static_cast<std::size_t>(masterGlobal)].type == expectedMaster.type);

    // Focused rack 0 track slots remain untouched.
    CHECK(engine->fxScene(0).slot[static_cast<std::size_t>(trk3Global)].type == -1);
    CHECK(engine->fxScene(0).slot[static_cast<std::size_t>(trk12Global)].type == -1);

    if (engine->fx().instances() == ::fx::Instances::OnDemand)
    {
        const int pTrk3 = engine->fx().insertSlotForRack(3, 2, 0);
        const int pTrk12 = engine->fx().insertSlotForRack(12, 4, 0);
        const int pRack5 = engine::fxbank::sparseRackSlot(5, 0);
        const int pSendA = engine::fxbank::sparseSendASlot(0);
        const int pSendB = engine::fxbank::sparseSendBSlot(0);
        const int pMaster = engine::fxbank::sparseMasterSlot(0);
        REQUIRE(pTrk3 >= 0);
        REQUIRE(pTrk12 >= 0);
        CHECK(((engine->fx().physicalSlot(pTrk3).presentMask() >> expectedTrk3.type) & 1u) != 0u);
        CHECK(((engine->fx().physicalSlot(pTrk12).presentMask() >> expectedTrk12.type) & 1u) != 0u);
        CHECK(((engine->fx().physicalSlot(pRack5).presentMask() >> expectedRack5.type) & 1u) != 0u);
        CHECK(((engine->fx().physicalSlot(pSendA).presentMask() >> expectedSendA.type) & 1u) != 0u);
        CHECK(((engine->fx().physicalSlot(pSendB).presentMask() >> expectedSendB.type) & 1u) != 0u);
        CHECK(((engine->fx().physicalSlot(pMaster).presentMask() >> expectedMaster.type) & 1u) != 0u);
    }

    CHECK(sync.stats().failed == 0u);
}
