// PR-B3D Pass 2 QA (Domain): ModEdits 4-slot LFO targets, clamping, legacy slot-0 mirroring,
// setXyFxTargetRack clamping/undo/redo, and EngineSync forwarding.
#include "domain/EngineSync.h"
#include "domain/ModEdits.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using engine::Engine;
using params::ParamId;

namespace
{
void runBlocks(Engine& e, int blocks)
{
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out{};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in{l.data(), r.data()};
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

struct Rig
{
    std::unique_ptr<Engine> engine = []
    {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig{});
        return e;
    }();
    engine::bridge::EngineBridge bridge{*engine};
    domain::EngineSync sync{bridge, engine->fx()};
    edit::CommandBus bus;
    Rig()
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
    }
    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
    }
};
} // namespace

TEST_CASE("b3d.domain.modedits setLfoTarget/setLfoTargetDepth/clearLfoTarget all 4 slots", "[domain][b3d][modedits]")
{
    edit::CommandBus bus;
    bus.replaceProject(model::newProject());

    REQUIRE(domain::setLfoTarget(bus, 0, 2, 0, "track.volume", 100, 1, 0));
    REQUIRE(domain::setLfoTarget(bus, 0, 2, 1, "track.pan", -75, 2, 0));
    REQUIRE(domain::setLfoTarget(bus, 0, 2, 2, "fx3.p1", 50, 0, 0));
    REQUIRE(domain::setLfoTarget(bus, 0, 2, 3, "clap.fx:1:77", -100, 1, 77u));

    const auto& l = bus.project().scenes[0].tracks[2].lfo;
    CHECK(l.targets[0].destination == "track.volume");
    CHECK(l.targets[0].depth == 100);
    CHECK(l.targets[0].fxUnit == 1);
    CHECK(l.targets[1].destination == "track.pan");
    CHECK(l.targets[1].depth == -75);
    CHECK(l.targets[1].fxUnit == 2);
    CHECK(l.targets[2].destination == "fx3.p1");
    CHECK(l.targets[2].depth == 50);
    CHECK(l.targets[3].destination == "clap.fx:1:77");
    CHECK(l.targets[3].depth == -100);
    CHECK(l.targets[3].clapParamId == 77u);

    // Repeating identical edit is a no-op returning false.
    CHECK_FALSE(domain::setLfoTarget(bus, 0, 2, 1, "track.pan", -75, 2, 0));

    // Clamping: slot 99->3, -5->0, depth 150->100/-150->-100, fxUnit 10->2/-3->0.
    REQUIRE(domain::setLfoTarget(bus, 0, 2, 99, "send.amountB", 150, 10, 0));
    CHECK(l.targets[3].destination == "send.amountB");
    CHECK(l.targets[3].depth == 100);
    CHECK(l.targets[3].fxUnit == static_cast<std::uint8_t>(base::kTrackChainMax - 1));

    REQUIRE(domain::setLfoTarget(bus, 0, 2, -5, "track.pan", -150, -3, 0));
    CHECK(l.targets[0].destination == "track.pan");
    CHECK(l.targets[0].depth == -100);
    CHECK(l.targets[0].fxUnit == 0);

    // Slot-0 legacy mirror: catalogue mirrors dest & |depth|.
    REQUIRE(domain::setLfoTarget(bus, 0, 2, 0, "track.volume", -80, 0, 0));
    CHECK(l.destination == "track.volume");
    CHECK(l.depth == 80);

    // Non-catalogue clears legacy dest mirror & mirrors |depth|.
    REQUIRE(domain::setLfoTarget(bus, 0, 2, 0, "clap.fx:0:12", 55, 0, 12u));
    CHECK(l.destination.empty());
    CHECK(l.depth == 55);
    CHECK(l.targets[0].destination == "clap.fx:0:12");

    // Slots 1..3 leave legacy mirror untouched.
    const auto mirrorDestBefore = l.destination;
    const auto mirrorDepthBefore = l.depth;
    REQUIRE(domain::setLfoTarget(bus, 0, 2, 1, "track.volume", 33, 0, 0));
    CHECK(l.destination == mirrorDestBefore);
    CHECK(l.depth == mirrorDepthBefore);
    CHECK(l.targets[1].destination == "track.volume");

    // setLfoTargetDepth updates depth and slot-0 mirror; slot 2 leaves legacy mirror untouched.
    REQUIRE(domain::setLfoTargetDepth(bus, 0, 2, 0, -42));
    CHECK(l.targets[0].depth == -42);
    CHECK(l.depth == 42);
    REQUIRE(domain::setLfoTargetDepth(bus, 0, 2, 2, 200));
    CHECK(l.targets[2].depth == 100);
    CHECK(l.depth == 42);
    CHECK_FALSE(domain::setLfoTargetDepth(bus, 0, 2, 2, 100));

    // clearLfoTarget on slot 1 leaves mirror intact; repeat returns false.
    REQUIRE(domain::clearLfoTarget(bus, 0, 2, 1));
    CHECK(l.targets[1] == model::LfoTarget{});
    CHECK_FALSE(domain::clearLfoTarget(bus, 0, 2, 1));

    // clearLfoTarget on slot 0 clears legacy destination mirror; undo/redo restores it.
    REQUIRE(domain::setLfoTarget(bus, 0, 2, 0, "track.pan", 40, 0, 0));
    REQUIRE(l.destination == "track.pan");
    REQUIRE(domain::clearLfoTarget(bus, 0, 2, 0));
    CHECK(l.targets[0] == model::LfoTarget{});
    CHECK(l.destination.empty());
    REQUIRE(bus.undo());
    CHECK(l.targets[0].destination == "track.pan");
    CHECK(l.targets[0].depth == 40);
    CHECK(l.destination == "track.pan");
    CHECK(l.depth == 40);
    REQUIRE(bus.redo());
    CHECK(l.targets[0] == model::LfoTarget{});
    CHECK(l.destination.empty());

    // Full undo/redo sweep restores initial default and final state.
    const auto finalState = l;
    while (bus.canUndo())
        REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].tracks[2].lfo == model::Lfo{});
    while (bus.canRedo())
        REQUIRE(bus.redo());
    CHECK(bus.project().scenes[0].tracks[2].lfo == finalState);
}

TEST_CASE("b3d.domain.xyfx setXyFxTargetRack with EngineSync", "[domain][b3d][xyfx]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);

    CHECK(r.bus.project().xyFx.targetRack == -1);
    CHECK(r.engine->xyFx().targetRack() == -1);
    CHECK_FALSE(domain::setXyFxTargetRack(r.bus, -1));
    CHECK_FALSE(domain::setXyFxTargetRack(r.bus, -100));

    REQUIRE(domain::setXyFxTargetRack(r.bus, 999));
    CHECK(r.bus.project().xyFx.targetRack == 15);
    r.settle();
    CHECK(r.engine->xyFx().targetRack() == 15);

    REQUIRE(domain::setXyFxTargetRack(r.bus, -5));
    CHECK(r.bus.project().xyFx.targetRack == -1);
    r.settle();
    CHECK(r.engine->xyFx().targetRack() == -1);

    REQUIRE(domain::setXyFxTargetRack(r.bus, 0));
    CHECK(r.bus.project().xyFx.targetRack == 0);
    r.settle();
    CHECK(r.engine->xyFx().targetRack() == 0);

    REQUIRE(domain::setXyFxTargetRack(r.bus, 15));
    CHECK(r.bus.project().xyFx.targetRack == 15);
    r.settle();
    CHECK(r.engine->xyFx().targetRack() == 15);

    CHECK_FALSE(domain::setXyFxTargetRack(r.bus, 16));
    REQUIRE(domain::setXyFxTargetRack(r.bus, 7));
    r.settle();
    CHECK(r.engine->xyFx().targetRack() == 7);

    REQUIRE(r.bus.undo()); // back to 15
    r.settle();
    CHECK(r.bus.project().xyFx.targetRack == 15);
    CHECK(r.engine->xyFx().targetRack() == 15);

    REQUIRE(r.bus.redo()); // forward to 7
    r.settle();
    CHECK(r.bus.project().xyFx.targetRack == 7);
    CHECK(r.engine->xyFx().targetRack() == 7);

    // Multi-target LFO edits (catalogue + clap.fx) sync via EngineSync -> SceneImage -> Engine::lfos().
    REQUIRE(domain::setLfoTarget(r.bus, 0, 2, 0, "track.volume", 80, 0, 0));
    REQUIRE(domain::setLfoTarget(r.bus, 0, 2, 1, "clap.fx:1:77", -50, 1, 77u));
    r.settle();
    const auto& lp = r.engine->lfos().params(0, 2);
    CHECK(lp.targets[0].dest == ParamId::TrackVolume);
    CHECK(lp.targets[0].depth == 80);
    CHECK(lp.targets[1].kind == engine::mod::LfoTargetKind::ClapFx);
    CHECK(lp.targets[1].fxUnit == 1);
    CHECK(lp.targets[1].clapParamId == 77u);
    CHECK(lp.targets[1].depth == -50);
}
