// app/UtilitySync: the touch strip's USER sets (targets, BOTTOM / TOP VALUE), STRIP ACTS ON, METRONOME VOLUME and
// RESTART FX LFOS ON PLAY reach the engine; only the differences are posted, undo included (RIB-004, SET-*).
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UtilitySync.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

TEST_CASE("UtilitySync: ribbon user sets and the engine-side preferences")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    app::UtilitySync sync(engine.bridge(), settings, &bus);
    const auto step = [&] {
        sync.frame();
        engine.engine().processBlock();
    };
    step();
    const auto& ribbon = engine.engine().ribbon();
    CHECK(ribbon.item(0, 0).target == engine::mod::kNoDest);

    namespace sys = domain::system;
    REQUIRE(sys::assignRibbonItem(bus, 1, 0, "playback.pitch"));
    REQUIRE(sys::assignRibbonItem(bus, 1, 1, "no.such.key")); // unknown targets stay empty in the engine
    settings.set("ribbon.userTop", 8, 0.75f);                 // USER2 place 1, through the settings layer
    sys::setRibbonRange(bus, 1, 0, false, 0.25);
    const auto before = sync.posts();
    step();
    CHECK(sync.posts() - before == 3);
    CHECK(ribbon.item(1, 0).target == params::find("playback.pitch")->id);
    CHECK(ribbon.item(1, 0).bottom01 == 0.25f);
    CHECK(ribbon.item(1, 0).top01 == 0.75f);
    CHECK(ribbon.item(1, 1).target == engine::mod::kNoDest);

    bus.undo(); // the bottom
    step();
    CHECK(ribbon.item(1, 0).bottom01 == 0.0f);

    settings.set("ribbon.applyTo", 0, 2);
    settings.set("transport.metronomeVolume", 0, 64);
    step();
    const auto idle = sync.posts();
    step();
    CHECK(sync.posts() == idle);
    CHECK(sync.wanted().applyTo == 2);
    CHECK(sync.wanted().metronomeVolume == 64);

    // REPEAT ZONES & REPEAT PRIORITY forward to EngineBridge (RibbonRepeatZones, RibbonRepeatPriority).
    CHECK(ribbon.repeatZones() == model::ribbon::RepeatZones::Four);
    CHECK(ribbon.repeatPriority() == model::ribbon::RepeatPriority::HeldFirst);
    settings.set("ribbon.repeatZones", 0, 2);    // Eight
    settings.set("ribbon.repeatPriority", 0, 1); // ModeOnly
    const auto beforeRepeat = sync.posts();
    step();
    CHECK(sync.posts() - beforeRepeat == 2);
    CHECK(sync.wanted().repeatZones == 2);
    CHECK(sync.wanted().repeatPriority == 1);
    CHECK(ribbon.repeatZones() == model::ribbon::RepeatZones::Eight);
    CHECK(ribbon.repeatPriority() == model::ribbon::RepeatPriority::ModeOnly);
    const auto afterRepeat = sync.posts();
    step();
    CHECK(sync.posts() == afterRepeat);
}


TEST_CASE("UtilitySync: transport.metronomeMonitor reaches MetronomePhonesOnly", "[app][utility][hf2]")
{
    // Initial sync with value 2 -> MetronomePhonesOnly true.
    {
        app::EngineHost engine(2, 0, 44100.0);
        app::SettingsValues settings;
        edit::CommandBus bus;
        settings.attachProject(&bus);
        settings.set("transport.metronomeMonitor", 0, 2);
        app::UtilitySync sync(engine.bridge(), settings, &bus);
        sync.frame();
        engine.engine().processBlock();
        CHECK(sync.wanted().metronomeMonitor == 2);
        CHECK(engine.engine().metronomePhonesOnly());
    }
    // Initial sync with default 0 -> false.
    {
        app::EngineHost engine(2, 0, 44100.0);
        app::SettingsValues settings;
        edit::CommandBus bus;
        settings.attachProject(&bus);
        app::UtilitySync sync(engine.bridge(), settings, &bus);
        sync.frame();
        engine.engine().processBlock();
        CHECK(sync.wanted().metronomeMonitor == 0);
        CHECK_FALSE(engine.engine().metronomePhonesOnly());
    }
    // Live change 0 -> 2 -> 0.
    {
        app::EngineHost engine(2, 0, 44100.0);
        app::SettingsValues settings;
        edit::CommandBus bus;
        settings.attachProject(&bus);
        app::UtilitySync sync(engine.bridge(), settings, &bus);
        const auto step = [&] {
            sync.frame();
            engine.engine().processBlock();
        };
        step();
        CHECK_FALSE(engine.engine().metronomePhonesOnly());

        settings.set("transport.metronomeMonitor", 0, 2);
        const auto before = sync.posts();
        step();
        CHECK(sync.posts() - before == 1);
        CHECK(sync.wanted().metronomeMonitor == 2);
        CHECK(engine.engine().metronomePhonesOnly());

        settings.set("transport.metronomeMonitor", 0, 0);
        const auto before2 = sync.posts();
        step();
        CHECK(sync.posts() - before2 == 1);
        CHECK(sync.wanted().metronomeMonitor == 0);
        CHECK_FALSE(engine.engine().metronomePhonesOnly());
    }
}

TEST_CASE("UtilitySync: transport.metronomeMonitor posts MetronomeMonitor for modes 0/1/2 and browse.previewMonitor persists",
          "[app][utility][pr2][monitor]")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    app::UtilitySync sync(engine.bridge(), settings, &bus);
    const auto step = [&] {
        sync.frame();
        engine.engine().processBlock();
    };

    // Browse persists/restores browse.previewMonitor via SettingsValues backend key.
    CHECK(settings.get("browse.previewMonitor", 0) == 0.0f);
    settings.set("browse.previewMonitor", 0, 1.0f);
    CHECK(settings.get("browse.previewMonitor", 0) == 1.0f);

    step();
    CHECK(engine.engine().metronomeMonitor() == 0);

    settings.set("transport.metronomeMonitor", 0, 1);
    const auto before1 = sync.posts();
    step();
    CHECK(sync.posts() - before1 == 1);
    CHECK(sync.wanted().metronomeMonitor == 1);
    CHECK(engine.engine().metronomeMonitor() == 1);

    settings.set("transport.metronomeMonitor", 0, 2);
    const auto before2 = sync.posts();
    step();
    CHECK(sync.posts() - before2 == 1);
    CHECK(sync.wanted().metronomeMonitor == 2);
    CHECK(engine.engine().metronomeMonitor() == 2);

    settings.set("transport.metronomeMonitor", 0, 0);
    const auto before0 = sync.posts();
    step();
    CHECK(sync.posts() - before0 == 1);
    CHECK(sync.wanted().metronomeMonitor == 0);
    CHECK(engine.engine().metronomeMonitor() == 0);
}
