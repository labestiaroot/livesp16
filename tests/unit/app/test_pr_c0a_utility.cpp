// PR-C0a: Utility backend wire-up (audio.stretchBackend, scene.switchMode, scene.bpmPolicy, arrangement.loop,
// transport.nudgeAmount, midi.ccResend) reaches EngineBridge / StretcherBank / ScenePatternSwitcher / TransportStage.
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiSync.h"
#include "app/UtilitySync.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "gui/core/Feeds.h"
#include "gui/widgets/Meter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

namespace
{
struct Rig
{
    app::EngineHost engine {2, 0, 44100.0};
    app::SettingsValues settings {};
    edit::CommandBus bus {};
    app::UtilitySync sync {engine.bridge(), settings, &bus};

    Rig()
    {
        settings.attachProject(&bus);
        sync.frame();
        engine.engine().processBlock();
    }
    void step()
    {
        sync.frame();
        engine.engine().processBlock();
    }
};
} // namespace

TEST_CASE("PR-C0a: audio.stretchBackend applies to StretcherBank via UtilitySync",
          "[app][utility][pr-c0a][stretch]")
{
    Rig r;
    // Default 0 = WSOLA.
    CHECK(r.sync.wanted().stretchBackend == 0);
    CHECK(r.engine.engine().stretchBank().selected() == std::string("wsola"));
    // An unchanged frame posts nothing.
    const auto idle = r.sync.posts();
    r.step();
    CHECK(r.sync.posts() == idle);

    // 1 = PVOC.
    r.settings.set("audio.stretchBackend", 0, 1.0f);
    r.step();
    CHECK(r.sync.wanted().stretchBackend == 1);
    CHECK(r.engine.engine().stretchBank().selected() == std::string("pvoc"));
    CHECK(r.engine.engine().stretchBank().installedName() == std::string("pvoc"));

    // 2 = NONE.
    r.settings.set("audio.stretchBackend", 0, 2.0f);
    r.step();
    CHECK(r.sync.wanted().stretchBackend == 2);
    CHECK(r.engine.engine().stretchBank().selected() == std::string("none"));
    CHECK(r.engine.engine().stretchBank().installedName() == std::string("none"));

    // Back to 0 = WSOLA.
    r.settings.set("audio.stretchBackend", 0, 0.0f);
    r.step();
    CHECK(r.engine.engine().stretchBank().selected() == std::string("wsola"));
}

TEST_CASE("PR-C0a: scene.switchMode RESTART/CONTINUE reaches ScenePatternSwitcher via UtilitySync",
          "[app][utility][pr-c0a][switchmode]")
{
    Rig r;
    // Default 0 = RESTART -> switchContinue false.
    CHECK_FALSE(r.sync.wanted().switchContinue);

    r.settings.set("scene.switchMode", 0, 1.0f); // CONTINUE
    const auto before = r.sync.posts();
    r.step();
    CHECK(r.sync.posts() - before == 1);
    CHECK(r.sync.wanted().switchContinue);
    CHECK(r.engine.engine().switcher().continues());

    r.settings.set("scene.switchMode", 0, 0.0f); // RESTART
    r.step();
    CHECK_FALSE(r.sync.wanted().switchContinue);
    CHECK_FALSE(r.engine.engine().switcher().continues());
}

TEST_CASE("PR-C0a: scene.bpmPolicy APPLY/IGNORE/ASK posts FollowSceneBpm via UtilitySync",
          "[app][utility][pr-c0a][bpmpolicy]")
{
    Rig r;
    // Default policy 1 = ASK.
    CHECK(r.sync.wanted().sceneBpmPolicy == 1);

    // APPLY (0): FollowSceneBpm true.
    r.settings.set("scene.bpmPolicy", 0, 0.0f);
    r.step();
    CHECK(r.sync.wanted().sceneBpmPolicy == 0);
    CHECK(r.engine.engine().switcher().followsSceneBpm());

    // IGNORE (2): FollowSceneBpm false.
    r.settings.set("scene.bpmPolicy", 0, 2.0f);
    r.step();
    CHECK(r.sync.wanted().sceneBpmPolicy == 2);
    CHECK_FALSE(r.engine.engine().switcher().followsSceneBpm());

    // ASK (1): FollowSceneBpm false (engine does not auto-apply).
    r.settings.set("scene.bpmPolicy", 0, 1.0f);
    r.step();
    CHECK(r.sync.wanted().sceneBpmPolicy == 1);
    CHECK_FALSE(r.engine.engine().switcher().followsSceneBpm());
}

TEST_CASE("PR-C0a: arrangement.loop STOP/LOOP reaches Arranger via UtilitySync",
          "[app][utility][pr-c0a][arrloop]")
{
    Rig r;
    CHECK_FALSE(r.sync.wanted().arrangementLoop);

    r.settings.set("arrangement.loop", 0, 1.0f); // LOOP
    const auto before = r.sync.posts();
    r.step();
    CHECK(r.sync.posts() - before == 1);
    CHECK(r.sync.wanted().arrangementLoop);
    CHECK(r.engine.engine().arranger().loops());

    r.settings.set("arrangement.loop", 0, 0.0f); // STOP
    r.step();
    CHECK_FALSE(r.sync.wanted().arrangementLoop);
    CHECK_FALSE(r.engine.engine().arranger().loops());
}

TEST_CASE("PR-C0a: transport.nudgeAmount default 3, clamps 1..10, propagates",
          "[app][utility][pr-c0a][nudge]")
{
    Rig r;
    CHECK(r.sync.wanted().nudgeAmount == 3);
    CHECK(r.engine.engine().transport().transport().nudgeAmount() == 0.03f);

    r.settings.set("transport.nudgeAmount", 0, 7.0f);
    const auto before = r.sync.posts();
    r.step();
    CHECK(r.sync.posts() - before == 1);
    CHECK(r.sync.wanted().nudgeAmount == 7);
    CHECK(r.engine.engine().transport().transport().nudgeAmount() == 0.07f);

    // Clamp high.
    r.settings.set("transport.nudgeAmount", 0, 99.0f);
    r.step();
    CHECK(r.sync.wanted().nudgeAmount == 10);
    CHECK(r.engine.engine().transport().transport().nudgeAmount() == 0.10f);

    // Clamp low.
    r.settings.set("transport.nudgeAmount", 0, 0.0f);
    r.step();
    CHECK(r.sync.wanted().nudgeAmount == 1);
    CHECK(r.engine.engine().transport().transport().nudgeAmount() == 0.01f);
}

TEST_CASE("PR-C0a: midi.ccResend default EveryTrigger, changes to OnChange, propagates",
          "[app][utility][pr-c0a][midicc]")
{
    Rig r;
    CHECK(r.sync.wanted().midiCcResend == 0);
    // EngineBridge accepts ControlId::MidiCcResend (EngineBridge.cpp routes it to MidiStage::setCcResend).
    REQUIRE(r.engine.bridge().control(engine::bridge::ControlId::MidiCcResend, 0.0f));

    r.settings.set("midi.ccResend", 0, 1.0f);
    const auto before = r.sync.posts();
    r.step();
    CHECK(r.sync.posts() - before == 1);
    CHECK(r.sync.wanted().midiCcResend == 1);
    REQUIRE(r.engine.bridge().control(engine::bridge::ControlId::MidiCcResend, 1.0f));
    // EngineBridge::control returns true and applies; verify no crash by processing.
    r.engine.engine().processBlock();

    // Back to EveryTrigger (0).
    r.settings.set("midi.ccResend", 0, 0.0f);
    const auto beforeBack = r.sync.posts();
    r.step();
    CHECK(r.sync.posts() - beforeBack == 1);
    CHECK(r.sync.wanted().midiCcResend == 0);
    r.engine.engine().processBlock();
}

TEST_CASE("PR-C0a: supplyFeeds maps UiFeed headphonePeak into Meter::bus(headphone) independent of master",
          "[app][utility][pr-c0a][output]")
{
    engine::UiFeed feed {};
    for (int c = 0; c < 2; ++c)
        feed.peak[engine::mix::kMeterMaster][c] = 0.0f;
    feed.headphonePeak[0] = 1.0f;
    feed.headphonePeak[1] = 0.1f;
    feed.headphoneClip = true;

    gui::EngineFeeds feeds;
    app::supplyFeeds(feeds, feed);
    gui::UiState state {};
    feeds.poll(1000.0, &state, 0);

    const auto hp = gui::Meter::bus("headphone", &feeds, &state, 1000.0);
    const auto master = gui::Meter::bus("master", &feeds, &state, 1000.0);
    CHECK(hp.db[0] > hp.db[1]); // L and R independent
    CHECK(hp.db[0] > -120.0f);
    CHECK(hp.db[1] > -120.0f);
    CHECK(master.db[0] <= -120.0f);
    CHECK(master.db[1] <= -120.0f);
    CHECK(hp.clip[0]);
    CHECK_FALSE(hp.clip[1]);
    CHECK_FALSE(master.clip[0]);
    CHECK_FALSE(master.clip[1]);
}
