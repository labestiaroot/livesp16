// The engine bridge (engine/bridge, plan §4.4 / §5.1 step 1): typed messages applied at the block start in post order,
// the parameter dispatch, object swaps with the ≥ 2-block retire grace, sample references, live notes through the
// MPSC queue, the per-block budget, and the destructor's clean-up. The drain runs inside the real-time contract.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/ParamApply.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/ChainPlan.h"
#include "engine/seq/PatternData.h"
#include "model/Pattern.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using engine::Engine;
using engine::bridge::EngineBridge;
using params::ParamId;

namespace
{
std::unique_ptr<Engine> makeEngine()
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    return e;
}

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

int gDestroyed = 0;
void countDestroy(const void* p) noexcept
{
    ++gDestroyed;
    delete static_cast<const engine::seq::ChainPlan*>(p);
}
} // namespace

TEST_CASE("bridge.param: dispatch to the stages", "[engine][bridge]")
{
    auto e = makeEngine();
    using engine::bridge::applyParam;
    CHECK(applyParam(*e, ParamId::TrackVolume, trackScope(2, 3), 77.0f));
    CHECK(e->mixer().strip(2, 3).volume == 77);
    CHECK(applyParam(*e, ParamId::TrackPan, trackScope(2, 3), -100.0f));
    CHECK(e->mixer().strip(2, 3).pan == -64);
    CHECK(applyParam(*e, ParamId::TrackChoke, trackScope(0, 5), 3.0f));
    CHECK(e->router().settings(0, 5).chokeGroup == 3);
    CHECK(applyParam(*e, ParamId::EnvVelocity, trackScope(0, 1), 40.0f));
    CHECK(e->envelope(0, 1).velocity == 40);
    CHECK(e->sources().envelopes().params(1).velocity == 40); // scene 1 is current
    CHECK(applyParam(*e, ParamId::EnvVelocity, trackScope(4, 1), 20.0f));
    CHECK(e->envelope(4, 1).velocity == 20);
    CHECK(e->sources().envelopes().params(1).velocity == 40); // scene 5 is not
    CHECK(applyParam(*e, ParamId::PlaybackPitch, trackScope(0, 2), 3.5f));
    CHECK(e->playback(0, 2).pitchCents == 350.0f);
    CHECK(applyParam(*e, ParamId::LfoDepth, trackScope(1, 6), 99.0f));
    CHECK(e->lfos().params(1, 6).depth == 99);
    CHECK(applyParam(*e, ParamId::SeqRetriggerCount, trackScope(1, 6), 4.0f));
    CHECK(applyParam(*e, ParamId::SeqRetriggerSpeed, trackScope(1, 6), 3.0f));
    CHECK(e->perf().trackRetrig(1, 6).count == 4);
    CHECK(e->perf().trackRetrig(1, 6).speedIndex == 3);
    CHECK(applyParam(*e, ParamId::SceneBpm, base::Scope::ofScene(base::SceneIndex {7}), 140.0f));
    CHECK(e->switcher().sceneBpm(7) == 140.0f);
    CHECK(applyParam(*e, ParamId::ProjectSwing, base::Scope::project(), 60.0f));
    CHECK(e->sequencer().swing() > 0.0f);
    CHECK(applyParam(*e, ParamId::TrackThruBypass, trackScope(0, 4), 1.0f));
    CHECK(e->outputs().thruBypassMask() == (1u << 4));
    CHECK(engine::bridge::applyLfoDestination(*e, trackScope(1, 6), static_cast<int>(ParamId::TrackPan)));
    CHECK(e->lfos().params(1, 6).destination == ParamId::TrackPan);

    // Wrong scope, or no engine effect.
    CHECK_FALSE(applyParam(*e, ParamId::TrackVolume, base::Scope::project(), 1.0f));
    CHECK_FALSE(applyParam(*e, ParamId::TrackColour, trackScope(0, 0), 3.0f));
    CHECK_FALSE(applyParam(*e, ParamId::SceneBpm, base::Scope::project(), 100.0f));
}

TEST_CASE("bridge.msgs: applied at the next block, in post order, within the budget", "[engine][bridge]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    CHECK(b.setParam(ParamId::TrackVolume, trackScope(0, 0), 10.0f));
    CHECK(b.setParam(ParamId::TrackVolume, trackScope(0, 0), 20.0f));
    CHECK(b.setParam(ParamId::TrackColour, trackScope(0, 0), 1.0f));
    CHECK(e->mixer().strip(0, 0).volume == 100); // not before the block
    runBlocks(*e, 1);
    CHECK(e->mixer().strip(0, 0).volume == 20);
    CHECK(b.applied() == 3);
    CHECK(b.ignored() == 1);

    for (int i = 0; i < EngineBridge::kMaxPerBlock + 100; ++i)
        REQUIRE(b.setParam(ParamId::TrackVolume, trackScope(0, 1), static_cast<float>(i & 127)));
    runBlocks(*e, 1);
    CHECK(b.applied() == 3 + EngineBridge::kMaxPerBlock);
    runBlocks(*e, 1);
    CHECK(b.applied() == 3 + EngineBridge::kMaxPerBlock + 100);
    CHECK(e->mixer().strip(0, 1).volume == ((EngineBridge::kMaxPerBlock + 99) & 127));

    CHECK(b.transport(engine::TransportCmd::Play));
    runBlocks(*e, 2);
    CHECK(e->transport().playing());
}

TEST_CASE("bridge.install: swaps retire the old object for two blocks", "[engine][bridge]")
{
    auto e = makeEngine();
    gDestroyed = 0;
    {
        EngineBridge b(*e);
        auto* p1 = new engine::seq::ChainPlan {};
        p1->length = 2;
        REQUIRE(b.installRaw(engine::bridge::InstallKind::Chain, 0, 0, p1, &countDestroy));
        runBlocks(*e, 1);
        CHECK(b.collect() == 0);
        auto* p2 = new engine::seq::ChainPlan {};
        REQUIRE(b.installRaw(engine::bridge::InstallKind::Chain, 0, 0, p2, &countDestroy));
        runBlocks(*e, 1); // p1 retired at this block
        CHECK(b.collect() == 0);
        CHECK(gDestroyed == 0);
        runBlocks(*e, 1);
        b.collect();
        CHECK(gDestroyed == 0); // one block after: still in grace
        runBlocks(*e, 1);
        CHECK(b.collect() == 1);
        CHECK(gDestroyed == 1);

        // A pattern through the typed install (destroyPattern).
        model::Pattern mp {};
        mp.length = 16;
        const auto* pd = engine::seq::buildPattern(mp);
        REQUIRE(b.installRaw(engine::bridge::InstallKind::Pattern, 3, 5, pd, &engine::seq::destroyPattern));
        runBlocks(*e, 1);
        CHECK(e->sequencer().installed(3, 5) == pd);

        // Queued but never drained: freed by the destructor.
        REQUIRE(b.installRaw(engine::bridge::InstallKind::Chain, 0, 0, new engine::seq::ChainPlan {}, &countDestroy));
    }
    CHECK(gDestroyed == 3); // p2 (held) + the queued one
    CHECK(e->sequencer().installed(3, 5) == nullptr);
}

TEST_CASE("bridge.sample: the engine adopts the reference", "[engine][bridge]")
{
    auto e = makeEngine();
    auto* buf = dsp::allocateSampleBuffer(1000, 1, base::kEngineRate);
    REQUIRE(buf != nullptr);
    {
        EngineBridge b(*e);
        REQUIRE(b.installSample(0, 2, buf));
        CHECK(buf->refs.load() == 1); // the message's reference
        runBlocks(*e, 1);
        CHECK(e->sample(0, 2) == buf);
        CHECK(e->sources().sample(2).hasSample());
        CHECK(buf->refs.load() >= 1);
        REQUIRE(b.installSample(0, 2, nullptr));
        runBlocks(*e, 3);
        CHECK(e->sample(0, 2) == nullptr);
        CHECK(buf->refs.load() == 0);

        REQUIRE(b.installSample(5, 1, buf)); // scene 6: the table holds it, the stage does not
        runBlocks(*e, 1);
        CHECK(e->sample(5, 1) == buf);
        CHECK(buf->refs.load() == 1);
    }
    e.reset(); // the engine releases what its table holds
    CHECK(buf->refs.load() == 0);
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("bridge.notes: live notes through the MPSC queue", "[engine][bridge]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    engine::notes::LiveNote n;
    n.pad = 3;
    n.track = 3;
    n.velocity = 100;
    const auto before = e->router().hits(3);
    REQUIRE(b.postNote(n));
    runBlocks(*e, 1);
    CHECK(e->router().hits(3) != before);
}

TEST_CASE("bridge.scene_pacing: 6 Scene installs spread <= 2/block while playing without blocking LiveNotes, 6/block stopped",
          "[engine][bridge][bug-01]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    auto proj = model::newProject();
    for (int s = 0; s < base::kScenes; ++s)
        proj->scenes[static_cast<std::size_t>(s)].tracks[0].volume = 20 + s;

    // 1. Transport playing: 6 InstallKind::Scene messages spread across 3 blocks (<= 2 per block).
    REQUIRE(b.transport(engine::TransportCmd::Play));
    runBlocks(*e, 1);
    REQUIRE(e->transport().playing());

    const auto appliedBefore = b.applied();
    for (int s = 0; s < 6; ++s)
    {
        auto img = engine::scene::buildSceneImage(*proj, s, e->fx());
        REQUIRE(b.install(engine::bridge::InstallKind::Scene, s, 0, std::move(img)));
    }
    engine::notes::LiveNote live;
    live.pad = 4;
    live.track = 4;
    live.velocity = 110;
    const auto hitsBefore = e->router().hits(4);
    REQUIRE(b.postNote(live));

    // Block 1: at most 2 scene installs applied, remaining 4 stay queued, LiveNote still dispatches immediately!
    runBlocks(*e, 1);
    CHECK(b.applied() == appliedBefore + 2);
    CHECK(b.queuedApprox() == 4);
    CHECK(b.deferred() >= 1);
    CHECK(e->router().hits(4) == hitsBefore + 1);

    // Block 2: 2 more applied (total 4), 2 remaining.
    runBlocks(*e, 1);
    CHECK(b.applied() == appliedBefore + 4);
    CHECK(b.queuedApprox() == 2);

    // Block 3: final 2 applied (total 6), queue empty.
    runBlocks(*e, 1);
    CHECK(b.applied() == appliedBefore + 6);
    CHECK(b.queuedApprox() == 0);
    for (int s = 0; s < 6; ++s)
        CHECK(e->mixer().strip(s, 0).volume == 20 + s);
    b.collect();

    // 2. Transport stopped: all 6 InstallKind::Scene messages drain in 1 block without the 2/block cap.
    REQUIRE(b.transport(engine::TransportCmd::HardStop));
    runBlocks(*e, 1);
    REQUIRE_FALSE(e->transport().playing());

    const auto appliedStoppedBefore = b.applied();
    for (int s = 6; s < 12; ++s)
    {
        auto img = engine::scene::buildSceneImage(*proj, s, e->fx());
        REQUIRE(b.install(engine::bridge::InstallKind::Scene, s, 0, std::move(img)));
    }
    runBlocks(*e, 1);
    CHECK(b.applied() == appliedStoppedBefore + 6);
    CHECK(b.queuedApprox() == 0);
    for (int s = 6; s < 12; ++s)
        CHECK(e->mixer().strip(s, 0).volume == 20 + s);
}

TEST_CASE("bridge.rt_controls: MetronomeVolume and OutputTrim execute inside ScopedRealtimeThread with zero RT allocs",
          "[engine][bridge][rt]")
{
    auto e = makeEngine();
    EngineBridge b(*e);
    const auto violationsBefore = base::rt::violationCount();

    REQUIRE(b.control(engine::bridge::ControlId::MetronomeVolume, 50.0f));
    REQUIRE(b.control(engine::bridge::ControlId::OutputTrim, 512.0f));
    runBlocks(*e, 1);

    {
        base::rt::ScopedRealtimeThread rt;
        e->mixer().setGlobal(engine::mix::GlobalParam::OutputTrim, 512.0f);
    }

    CHECK(base::rt::violationCount() == violationsBefore);
    CHECK(e->transport().metronomeVolume() == 50);
    CHECK(e->mixer().global(engine::mix::GlobalParam::OutputTrim) == 512);

    REQUIRE(b.control(engine::bridge::ControlId::MetronomeVolume, 127.0f));
    REQUIRE(b.control(engine::bridge::ControlId::OutputTrim, 0.0f));
    runBlocks(*e, 1);

    {
        base::rt::ScopedRealtimeThread rt;
        e->mixer().setGlobal(engine::mix::GlobalParam::OutputTrim, 0.0f);
    }

    CHECK(base::rt::violationCount() == violationsBefore);
    CHECK(e->transport().metronomeVolume() == 127);
    CHECK(e->mixer().global(engine::mix::GlobalParam::OutputTrim) == 0);
}
