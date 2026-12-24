// PR-B7A Pass 2 P1-1 forensic domain test:
// EngineSync::apply() immediately invokes syncGlobalFx() whenever Send A, Send B, or Master FX changes
// (live edit, insert/remove, and Undo/Redo) without requiring a full installProject().
#include "domain/EngineSync.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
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
#include <memory>
#include <vector>

using domain::ChainAddress;
using domain::ChainTarget;
using engine::Engine;
using engine::fxbank::masterSlot;
using engine::fxbank::sendASlot;
using engine::fxbank::sendBSlot;
using model::EffectType;

namespace
{
void runBlocks(Engine& eng, int blocks)
{
    std::vector<float> inL(engine::kBlockFrames, 0.0f);
    std::vector<float> inR(engine::kBlockFrames, 0.0f);
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f));
    std::array<float*, Engine::kOutputs> out{};
    for (int ch = 0; ch < Engine::kOutputs; ++ch)
        out[static_cast<std::size_t>(ch)] = bufs[static_cast<std::size_t>(ch)].data();
    std::array<const float*, 2> in{inL.data(), inR.data()};
    for (int blk = 0; blk < blocks; ++blk)
    {
        engine::AudioIO io{};
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        eng.process(io);
    }
}

struct GlobalFxSyncRig
{
    std::unique_ptr<Engine> engine = []
    {
        auto eng = std::make_unique<Engine>();
        eng->prepare(engine::EngineConfig{});
        return eng;
    }();
    engine::bridge::EngineBridge bridge{*engine};
    domain::EngineSync sync{bridge, engine->fx()};
    edit::CommandBus bus;

    GlobalFxSyncRig()
    {
        bus.setApplyHook([this](const edit::ChangeSet& cs, const model::Project& p) { sync.apply(cs, p); });
        sync.installProject(bus.project());
        drainAll();
    }

    void drainAll()
    {
        for (int round = 0; round < 32 && bridge.queuedApprox() > 0; ++round)
        {
            runBlocks(*engine, 4);
            bridge.collect();
        }
        runBlocks(*engine, 4);
        bridge.collect();
    }

    void verifyGlobalSlot(const ChainAddress& addr, ::fx::SlotKind kind, int liveLogicalSlot, int checkScene = 0)
    {
        const int globalIdx = domain::toGlobalFxSlot(addr);
        REQUIRE(globalIdx >= 0);
        const auto& modelSlot = domain::chainSlotOf(bus.project(), checkScene, addr);
        const auto expected = engine::fxbank::settingsOf(modelSlot, kind, engine->fx().types(kind));
        const auto& sceneActual = engine->fxScene(checkScene).slot[static_cast<std::size_t>(globalIdx)];
        CHECK(sceneActual.type == expected.type);
        CHECK(sceneActual.bypass == expected.bypass);
        CHECK(sceneActual.optionMask == expected.optionMask);
        CHECK(sceneActual.sidechain == expected.sidechain);
        if (expected.type >= 0)
        {
            for (int k = 0; k < base::kKnobs; ++k)
                CHECK(sceneActual.params[k] == Catch::Approx(expected.params[k]));
        }

        CHECK(engine->fx().slot(liveLogicalSlot).pending() == expected.type);
        CHECK(engine->fx().slot(liveLogicalSlot).bypassed() == expected.bypass);
        if (expected.type >= 0)
        {
            for (int k = 0; k < base::kKnobs; ++k)
                CHECK(engine->fx().stored(liveLogicalSlot, expected.type, k) == Catch::Approx(expected.params[k]));
        }
    }
};
} // namespace

TEST_CASE("b7a.p1_1.enginesync_global_fx: Send A, Send B & Master live edits + Undo/Redo sync via apply()",
          "[b7a][domain][enginesync][parity]")
{
    GlobalFxSyncRig rig;
    // Advance clock between knob edits so UndoStack does not coalesce distinct test steps.
    double nowMs = 1000.0;
    rig.bus.setClock([&nowMs]() { return nowMs; });
    auto tick = [&nowMs]() { nowMs += 5000.0; };

    const ChainAddress sendA0{ChainTarget::Send, 0, 0};
    const ChainAddress sendB0{ChainTarget::Send, 1, 0};
    const ChainAddress master0{ChainTarget::Master, 0, 0};

    // Baseline: all global slots are Off.
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));
    rig.verifyGlobalSlot(sendB0, ::fx::SlotKind::Send, sendBSlot(0));
    rig.verifyGlobalSlot(master0, ::fx::SlotKind::Master, masterSlot(0));

    // 1. Send A: select Reverb -> knob 0 -> bypass -> Undo x3 -> Redo x3.
    tick();
    REQUIRE(domain::selectChainFxType(rig.bus, 0, sendA0, EffectType::Reverb));
    rig.drainAll();
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));
    CHECK(rig.engine->fx().slot(sendASlot(0)).pending() >= 0);

    tick();
    REQUIRE(domain::setChainFxKnob(rig.bus, 0, sendA0, 0, 0.77));
    rig.drainAll();
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));

    tick();
    REQUIRE(domain::setChainFxBypass(rig.bus, 0, sendA0, true));
    rig.drainAll();
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));

    REQUIRE(rig.bus.undo());
    rig.drainAll();
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));
    CHECK_FALSE(rig.engine->fx().slot(sendASlot(0)).bypassed());

    REQUIRE(rig.bus.undo());
    rig.drainAll();
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));

    REQUIRE(rig.bus.undo());
    rig.drainAll();
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));
    CHECK(rig.engine->fx().slot(sendASlot(0)).pending() == -1);

    REQUIRE(rig.bus.redo());
    rig.drainAll();
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));
    REQUIRE(rig.bus.redo());
    rig.drainAll();
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));
    REQUIRE(rig.bus.redo());
    rig.drainAll();
    rig.verifyGlobalSlot(sendA0, ::fx::SlotKind::Send, sendASlot(0));
    CHECK(rig.engine->fx().slot(sendASlot(0)).bypassed());

    // 2. Send B (including Ducker allowed on Send scope): select Ducker -> knob 5 -> Undo -> Redo.
    tick();
    REQUIRE(domain::selectChainFxType(rig.bus, 3, sendB0, EffectType::Ducker));
    rig.drainAll();
    rig.verifyGlobalSlot(sendB0, ::fx::SlotKind::Send, sendBSlot(0), 0);
    rig.verifyGlobalSlot(sendB0, ::fx::SlotKind::Send, sendBSlot(0), 3);

    tick();
    REQUIRE(domain::setChainFxKnob(rig.bus, 3, sendB0, 5, 0.42));
    rig.drainAll();
    rig.verifyGlobalSlot(sendB0, ::fx::SlotKind::Send, sendBSlot(0), 0);

    REQUIRE(rig.bus.undo());
    rig.drainAll();
    rig.verifyGlobalSlot(sendB0, ::fx::SlotKind::Send, sendBSlot(0), 0);
    REQUIRE(rig.bus.redo());
    rig.drainAll();
    rig.verifyGlobalSlot(sendB0, ::fx::SlotKind::Send, sendBSlot(0), 0);

    // 3. Master: select Ducker -> bypass -> Undo x2 -> Redo -> insertDevice Compressor -> removeDevice.
    tick();
    REQUIRE(domain::selectChainFxType(rig.bus, 5, master0, EffectType::Ducker));
    rig.drainAll();
    rig.verifyGlobalSlot(master0, ::fx::SlotKind::Master, masterSlot(0), 0);
    rig.verifyGlobalSlot(master0, ::fx::SlotKind::Master, masterSlot(0), 5);

    tick();
    REQUIRE(domain::setChainFxBypass(rig.bus, 5, master0, true));
    rig.drainAll();
    rig.verifyGlobalSlot(master0, ::fx::SlotKind::Master, masterSlot(0), 0);

    REQUIRE(rig.bus.undo());
    rig.drainAll();
    rig.verifyGlobalSlot(master0, ::fx::SlotKind::Master, masterSlot(0), 0);
    CHECK_FALSE(rig.engine->fx().slot(masterSlot(0)).bypassed());

    REQUIRE(rig.bus.undo());
    rig.drainAll();
    rig.verifyGlobalSlot(master0, ::fx::SlotKind::Master, masterSlot(0), 0);
    CHECK(rig.engine->fx().slot(masterSlot(0)).pending() == -1);

    REQUIRE(rig.bus.redo());
    rig.drainAll();
    rig.verifyGlobalSlot(master0, ::fx::SlotKind::Master, masterSlot(0), 0);
    CHECK(rig.engine->fx().slot(masterSlot(0)).pending() >= 0);

    tick();
    REQUIRE(domain::insertDevice(rig.bus, 0, master0, EffectType::Compressor));
    rig.drainAll();
    rig.verifyGlobalSlot(master0, ::fx::SlotKind::Master, masterSlot(0), 0);
    rig.verifyGlobalSlot({ChainTarget::Master, 0, 1}, ::fx::SlotKind::Master, masterSlot(1), 0);

    tick();
    REQUIRE(domain::removeDevice(rig.bus, 0, master0));
    rig.drainAll();
    rig.verifyGlobalSlot(master0, ::fx::SlotKind::Master, masterSlot(0), 0);
    rig.verifyGlobalSlot({ChainTarget::Master, 0, 1}, ::fx::SlotKind::Master, masterSlot(1), 0);

    // Zero dropped bridge messages across the entire live edit + Undo/Redo sequence.
    CHECK(rig.sync.stats().failed == 0);
}
