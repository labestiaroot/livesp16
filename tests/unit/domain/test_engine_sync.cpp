// domain::EngineSync: the one model → engine forwarder. A project open installs every scene, pattern and project
// parameter; an edit through the CommandBus reaches the engine as a parameter message or a rebuilt image; undo takes
// the same path back.
#include "domain/EngineSync.h"
#include "domain/SceneOps.h"

#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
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
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in {l.data(), r.data()};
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

base::Scope trackScope(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

struct Rig
{
    std::unique_ptr<Engine> engine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    domain::EngineSync sync {bridge, engine->fx()};
    edit::CommandBus bus;
    std::vector<std::pair<int, int>> sampleCalls;
    Rig()
    {
        sync.setSampleHook([this](const model::Project&, int s, int t) { sampleCalls.emplace_back(s, t); });
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
    }
    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
    }
};
} // namespace

TEST_CASE("domain.sync: a project open installs every scene, pattern and project parameter", "[domain]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[3].tracks[5].volume = 42;
    p->scenes[3].patterns[2].cells[1][0].trig = model::Trig::Full;
    REQUIRE(params::set(*p, ParamId::ProjectTempo, base::Scope::project(), 133.0));
    r.bus.replaceProject(std::move(p)); // the hook hears Structure::Project
    for (int k = 0; k < 16 && r.bridge.applied() < r.sync.stats().params + r.sync.stats().scenes; ++k)
        r.settle();
    CHECK(r.sync.stats().failed == 0);
    CHECK(r.sync.stats().scenes == static_cast<std::uint64_t>(base::kScenes));
    CHECK(r.sync.stats().patterns == static_cast<std::uint64_t>(base::kScenes * base::kPatterns));
    CHECK(r.sampleCalls.size() == static_cast<std::size_t>(base::kScenes * base::kTracks));
    r.settle(8);
    CHECK(r.engine->mixer().strip(3, 5).volume == 42);
    CHECK(r.engine->transport().bpm() == Catch::Approx(133.0));
    CHECK(r.engine->sequencer().installed(3, 2) != nullptr);
}

TEST_CASE("domain.sync: an edit and its undo reach the engine as parameter messages", "[domain]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    const auto before = r.sync.stats();
    r.bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackVolume, trackScope(0, 7), 64.0));
    CHECK(r.sync.stats().params == before.params + 1);
    CHECK(r.sync.stats().scenes == before.scenes); // a parameter is a message, not an image
    r.settle();
    CHECK(r.engine->mixer().strip(0, 7).volume == 64);
    REQUIRE(r.bus.undo());
    r.settle();
    CHECK(r.engine->mixer().strip(0, 7).volume == 100);
}

TEST_CASE("domain.sync: a step edit rebuilds only its pattern", "[domain]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    const auto before = r.sync.stats();
    const auto* old = r.engine->sequencer().installed(1, 4);
    edit::StepAt at {base::SceneIndex {1}, base::PatternIndex {4}, base::TrackIndex {2}, 3};
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    r.bus.execute(std::make_unique<edit::SetStepCell>(at, cell));
    CHECK(r.sync.stats().patterns == before.patterns + 1);
    CHECK(r.sync.stats().scenes == before.scenes);
    r.settle();
    CHECK(r.engine->sequencer().installed(1, 4) != old);
    CHECK(r.engine->sequencer().installed(1, 4) != nullptr);
}

TEST_CASE("domain.sync: SetRackBus syncs via lightweight RackMsg with zero scene/pattern/motion/sample rebuilds",
          "[domain][bug-01]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(16);
    const auto before = r.sync.stats();
    const auto beforeSamples = r.sampleCalls.size();

    model::RackBus bus;
    bus.volume = 55;
    bus.pan = -20;
    bus.sendA = 40;
    bus.sendB = 10;
    bus.mute = true;
    bus.solo = false;
    bus.output = model::OutputAssign::Out34;

    REQUIRE(r.bus.execute(std::make_unique<edit::SetRackBus>(3, bus, edit::Coalesce::No)));
    CHECK(r.sync.stats().params == before.params + 1);
    CHECK(r.sync.stats().scenes == before.scenes);
    CHECK(r.sync.stats().patterns == before.patterns);
    CHECK(r.sync.stats().motions == before.motions);
    CHECK(r.sync.stats().samples == before.samples);
    CHECK(r.sampleCalls.size() == beforeSamples);

    r.settle();
    const auto& applied = r.engine->mixer().rackBus(3);
    CHECK(applied.volume == 55);
    CHECK(applied.pan == -20);
    CHECK(applied.send == 40);
    CHECK(applied.sendB == 10);
    CHECK(applied.mute);
    CHECK_FALSE(applied.solo);
    CHECK(applied.outAssign == static_cast<std::uint8_t>(model::OutputAssign::Out34));

    // Direct ChangeSet verification under EngineSync::apply for Structure::RackBus.
    edit::ChangeSet cs;
    cs.add(edit::StructuralChange {edit::Structure::RackBus, base::Scope::ofScene(base::SceneIndex {4}), {}});
    const auto beforeDirect = r.sync.stats();
    r.sync.apply(cs, r.bus.project());
    CHECK(r.sync.stats().params == beforeDirect.params + 1);
    CHECK(r.sync.stats().scenes == beforeDirect.scenes);
    CHECK(r.sync.stats().patterns == beforeDirect.patterns);
    CHECK(r.sync.stats().motions == beforeDirect.motions);
    CHECK(r.sync.stats().samples == beforeDirect.samples);
}

TEST_CASE("domain.sync: SetTrackPattern emits Structure::TrackPattern and installs only SceneImage",
          "[domain][bug-01]")
{
    Rig r;
    auto proj = model::newProject();
    proj->scenes[2].trackPatterns[5] = 3;
    r.bus.replaceProject(std::move(proj));
    for (int k = 0; k < 16 && r.bridge.applied() < r.sync.stats().params + r.sync.stats().scenes; ++k)
        r.settle();

    const auto before = r.sync.stats();
    const auto beforeSamples = r.sampleCalls.size();

    // Resetting track 5 (default track & empty patterns, only trackPatterns[5]==3 differs) emits SetTrackPattern only.
    auto cmd = domain::scenes::resetTrack(r.bus.project(), 2, 5, true);
    REQUIRE(cmd != nullptr);
    edit::ChangeSet cs;
    cmd->collectChanges(cs);
    REQUIRE(cs.structural().size() == 1);
    CHECK(cs.structural()[0].kind == edit::Structure::TrackPattern);
    CHECK(cs.structural()[0].scope == trackScope(2, 5));
    CHECK(cs.structural()[0].pattern == base::PatternIndex {0});

    REQUIRE(r.bus.execute(std::move(cmd)));
    CHECK(r.bus.project().scenes[2].trackPatterns[5] == 0);
    CHECK(r.sync.stats().scenes == before.scenes + 1);
    CHECK(r.sync.stats().patterns == before.patterns);
    CHECK(r.sync.stats().motions == before.motions);
    CHECK(r.sync.stats().samples == before.samples);
    CHECK(r.sampleCalls.size() == beforeSamples);
}
TEST_CASE("domain.sync: installProject resets DspBudgetGovernor state (HF1)", "[domain][governor][hf1]")
{
    Rig r;
    r.bus.replaceProject(model::newProject());
    r.settle(4);

    for (int i = 0; i < 16; ++i)
        r.engine->dspGovernor().observeLoad(0.95f);
    REQUIRE(r.engine->dspGovernor().dspHigh());

    r.sync.installProject(r.bus.project());
    r.settle(8);

    CHECK_FALSE(r.engine->dspGovernor().dspHigh());
    CHECK(r.engine->dspGovernor().load() == 0.0f);
    CHECK(r.engine->dspGovernor().softVoiceCap() == base::kGlobalVoices);
}
