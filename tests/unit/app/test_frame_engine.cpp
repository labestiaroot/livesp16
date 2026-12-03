// The Frame area with a running engine: scene.queue switches at once while stopped and at the pattern boundary while
// playing (the SCENE MANAGER shows the pending switch, the model's selection follows the engine), an opened project's
// saved selection reaches the engine, the ARRANGER shows the row the song plays, nudge / metronome reach the engine.
#include "app/EngineHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/rt/RealtimeContract.h"
#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <vector>

namespace
{
struct Rig
{
    app::EngineHost host {2, 0, 44100.0};
    edit::CommandBus bus;
    app::AppContext context;
    app::UiRouter router;
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(engine::Engine::kOutputs,
                                                                           std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    double now = 0;

    explicit Rig(std::unique_ptr<model::Project> p = nullptr)
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
        if (p)
            bus.replaceProject(std::move(p));
        else
            host.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        context.bus = &bus;
        context.engine = &host;
        app::registerFrameArea(router, context);
    }
    // `blocks` engine blocks, a UI frame (collect, flush, the router's frame hooks) every 16.
    void run(int blocks)
    {
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = engine::Engine::kInputs;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                host.engine().process(io);
            }
            if (k % 16 == 15)
                frame();
        }
        frame();
    }
    void frame()
    {
        host.collect();
        bus.flush();
        router.frame(now += 16);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0) { return router.command({id, a, b, 0}); }
    const model::ProjectSettings& settings() const { return bus.project().settings; }
};
} // namespace

TEST_CASE("Frame area + engine: scene / pattern switches and the selection")
{
    Rig r;
    r.run(8);
    REQUIRE(r.cmd("scene.queue", 3, 2)); // stopped: at once
    CHECK(r.settings().currentScene == 3);
    r.run(8);
    CHECK(r.host.feed().scene == 3);
    CHECK(r.host.feed().pattern == 2);
    CHECK(r.settings().currentScene == 3); // the follow hook keeps it

    r.host.bridge().transport(engine::TransportCmd::Play);
    r.run(8);
    REQUIRE(r.host.feed().playing);
    REQUIRE(r.cmd("scene.queue", 5, 1));
    r.run(4);
    const auto* v = static_cast<const gui::screens::SceneManagerView*>(r.router.view("sceneManager"));
    REQUIRE(v != nullptr);
    CHECK(v->queueHandled);
    CHECK(v->pendingScene == 5);
    CHECK(v->pendingPattern == 1);
    CHECK(r.settings().currentScene == 3); // queued: still the old one
    for (int i = 0; i < 200 && r.host.feed().scene != 5; ++i)
        r.run(16);
    CHECK(r.host.feed().scene == 5);
    r.run(16);
    CHECK(r.settings().currentScene == 5);
    CHECK(r.settings().currentPattern == 1);

    CHECK(r.cmd("transport.nudge", 1));
    CHECK(r.cmd("transport.nudge", 0));
    CHECK(r.cmd("transport.metronome", 1));
}

TEST_CASE("Frame area + engine: the saved selection and the arrangement")
{
    auto p = model::newProject();
    p->settings.currentScene = 7;
    p->settings.currentPattern = 4;
    p->arrangement.sections.push_back({2, 0, 1, {}, {}});
    p->arrangement.sections.push_back({1, 3, 2, {}, {}});
    Rig r(std::move(p)); // opened before the area registers (resume)
    r.run(8);
    CHECK(r.host.feed().scene == 7);
    CHECK(r.host.feed().pattern == 4);
    CHECK(r.settings().currentScene == 7);

    // Song mode: the arranger owns the switches (a manual one is refused), the selection follows the song.
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectPlayArrangement, base::Scope::project(), 1.0));
    REQUIRE(r.cmd("arranger.start", 1));
    CHECK_FALSE(r.cmd("arranger.start", 5));
    r.host.bridge().transport(engine::TransportCmd::Play);
    r.run(32);
    const auto* a = static_cast<const gui::screens::ArrangerView*>(r.router.view("arranger"));
    REQUIRE(a != nullptr);
    CHECK(a->playing == 1);
    CHECK(a->remaining == 2);
    CHECK(r.settings().currentScene == 1); // the song's switch reached the model
    CHECK(r.settings().currentPattern == 3);
}

TEST_CASE("EngineHost: the unit's codec group maps PHONES, FILTER SEND and the filter's return", "[app][engine]")
{
    const app::EngineHost desktop {12, 4, 44100.0};
    CHECK(desktop.outputPairs() == 4); // a 12-channel interface: MAIN … OUT 7/8, the rest silent
    CHECK(desktop.inputChannels() == 2);
    const app::EngineHost unit {12, 4, 44100.0, app::EngineHost::ChannelMap::UnitCodecs};
    CHECK(unit.outputPairs() == 6);
    CHECK(unit.inputChannels() == 4);
    const app::EngineHost partial {10, 2, 44100.0, app::EngineHost::ChannelMap::UnitCodecs}; // no loop PCM
    CHECK(partial.outputPairs() == 5);
    CHECK(partial.inputChannels() == 2);
}

TEST_CASE("EngineHost: startDspHelper lifecycle, idempotency, repeated start/stop and zero-block destruction",
          "[app][engine][forkjoin]")
{
    const auto map = base::threads::desktopThreadMap();

    // 1. Destruction immediately after startDspHelper with zero blocks rendered must never hang or crash.
    {
        app::EngineHost host {2, 0, 44100.0};
        CHECK_FALSE(host.dspHelperActive());
        REQUIRE(host.startDspHelper(map));
        CHECK(host.dspHelperActive());
        // Calling startDspHelper again while already active is idempotent.
        CHECK(host.startDspHelper(map));
        CHECK(host.dspHelperActive());
    }

    // 2. Repeated startDspHelper / stopDspHelper cycles with and without rendering blocks.
    {
        app::EngineHost host {2, 0, 44100.0};
        for (int cycle = 0; cycle < 4; ++cycle)
        {
            CHECK_FALSE(host.dspHelperActive());
            REQUIRE(host.startDspHelper(map));
            CHECK(host.dspHelperActive());
            CHECK(host.startDspHelper(map));

            if (cycle % 2 == 1)
            {
                std::vector<float> outL(engine::kBlockFrames, 1.0f);
                std::vector<float> outR(engine::kBlockFrames, 1.0f);
                std::array<float*, 2> outs {outL.data(), outR.data()};
                hal::AudioIO io {};
                io.outputs = outs;
                io.frames = engine::kBlockFrames;
                io.periodIndex = static_cast<std::uint64_t>(cycle);
                {
                    base::rt::ScopedRealtimeThread rt;
                    host.process(io);
                }
                for (float v : outL)
                    REQUIRE(v == 0.0f);
                for (float v : outR)
                    REQUIRE(v == 0.0f);
            }

            host.stopDspHelper();
            CHECK_FALSE(host.dspHelperActive());
            // Repeated stopDspHelper while already stopped must be safe.
            host.stopDspHelper();
            CHECK_FALSE(host.dspHelperActive());
        }
    }
}

TEST_CASE("EngineHost: OnDemand FX instance policy, AllTypes compatibility, and <2048-block re-acquisition",
          "[app][engine][fx][d7]")
{
    // Default EngineHost constructs in OnDemand mode with zero resident FX instances.
    {
        const app::EngineHost defHost {2, 0, 44100.0};
        CHECK(defHost.fxInstancesMode() == ::fx::Instances::OnDemand);
        CHECK(defHost.residentFxInstances() == 0);
    }

    // Explicit AllTypes trailing argument remains supported and pre-allocates every slot's types.
    {
        const app::EngineHost allHost {2, 0, 44100.0, app::EngineHost::ChannelMap::Desktop, ::fx::Instances::AllTypes};
        CHECK(allHost.fxInstancesMode() == ::fx::Instances::AllTypes);
        CHECK(allHost.residentFxInstances() > engine::fxbank::kFxSlots);
    }

    // EngineSync::installScene + EngineBridge::prefetchFxScene + collect() mount, retire to 0 on Off,
    // and immediately re-acquire the same unloaded FX type within < 2048 blocks without stalling.
    auto p = model::newProject();
    p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::InsertDelay;
    Rig r(std::move(p));
    REQUIRE(r.host.fxInstancesMode() == ::fx::Instances::OnDemand);

    const auto& slot0 = r.host.engine().fx().slot(0);
    int delayIdx = -1;
    for (int t = 0; t < slot0.typeCount(); ++t)
        if (slot0.descriptor(t)->id == "delay")
            delayIdx = t;
    REQUIRE(delayIdx >= 0);

    // Mount via initial installProject -> installScene -> prefetchFxScene + drain + collect.
    r.run(2);
    CHECK(r.host.residentFxInstances() == 1);
    CHECK(slot0.current() == delayIdx);
    CHECK(slot0.hasInstance(delayIdx));
    CHECK(slot0.missing() == -1);
    CHECK(r.host.bridge().prefetchFxScene(r.host.engine().fxScene(0)) == 0); // already resident

    // Return slot 0 to Off via EngineSync::installScene: stop fade completes, instance retires and is freed.
    auto pOff = std::make_unique<model::Project>(r.bus.project());
    pOff->scenes[0].tracks[0].insertFx[0].type = model::EffectType::Off;
    r.host.sync().installScene(*pOff, 0);
    r.run(16);
    CHECK(slot0.current() == -1);
    CHECK_FALSE(slot0.hasInstance(delayIdx));
    CHECK(r.host.residentFxInstances() == 0);

    // Re-select that exact same unloaded FX type well before kFxResendBlocks (2048): must re-acquire immediately.
    REQUIRE(r.host.bridge().engineBlock() < 2048);
    engine::fxbank::FxSlotState sceneWithDelay = r.host.engine().fxScene(0);
    sceneWithDelay.slot[0].type = static_cast<std::int8_t>(delayIdx);
    CHECK(r.host.bridge().prefetchFxScene(sceneWithDelay) == 1);

    auto pBack = std::make_unique<model::Project>(*pOff);
    pBack->scenes[0].tracks[0].insertFx[0].type = model::EffectType::InsertDelay;
    r.host.sync().installScene(*pBack, 0);
    r.run(2);

    CHECK(r.host.bridge().engineBlock() < 2048);
    CHECK(slot0.current() == delayIdx);
    CHECK(slot0.hasInstance(delayIdx));
    CHECK(slot0.missing() == -1);
    CHECK(r.host.residentFxInstances() == 1);
}
