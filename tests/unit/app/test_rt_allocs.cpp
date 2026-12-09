// PR-D2 SPEC-D2-26: Zero heap allocations during steady-state render loops (APP_RT_CHECKS / ScopedRealtimeThread)
// across primary PR-D2 screens (home, mixer, device.matrix, device.fx, track.menu, track.playback,
// project.renderAudio, utility).
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "gui/render/DrawList.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <string_view>

TEST_CASE("SPEC-D2-26: Steady-state Shell::frame() render loops incur 0 heap allocations across PR-D2 screens",
          "[app][prd2][spec-d2-26][rt]")
{
    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::StudioEq;
        p->scenes[0].tracks[0].insertFx[1].type = model::EffectType::Plugin;
        p->scenes[0].tracks[0].insertFx[1].plugin.id = "org.test.fx";
        p->scenes[0].tracks[0].insertFx[1].plugin.name = "TestPlug";
        p->scenes[0].bus.deviceChain[0].type = model::EffectType::Chorus;
        p->scenes[0].bus.deviceChain[1].type = model::EffectType::Plugin;
        p->scenes[0].bus.deviceChain[1].plugin.id = "org.test.rackfx";
        p->scenes[0].bus.deviceChain[1].plugin.name = "RackPlug";
        p->sendFx.type = model::EffectType::MultiDelay;
        p->masterFx.type = model::EffectType::MasterLimiter;
        bus.replaceProject(std::move(p));
    }
    engine.sync().installProject(bus.project());

    app::GuiHost gui(bus, &engine, "");
    gui::DrawList dl;
    dl.reserve(4096, 65536);

    double now = 1000.0;
    const std::array<std::string_view, 8> screens = {
        "home",       "mixer",          "device.matrix",       "device.fx",
        "track.menu", "track.playback", "project.renderAudio", "utility",
    };

    for (const auto id : screens)
    {
        CAPTURE(id);
        REQUIRE(gui.shell().open(id));
        // Warm up body & transition (2 settle frames).
        for (int w = 0; w < 3; ++w)
        {
            now += 400.0;
            dl.clear();
            gui.shell().frame(dl, now);
        }

        // Steady-state frame ticks must perform 0 heap allocations.
        base::rt::setAbortOnViolation(false);
        const auto before = base::rt::violationCount();
        {
            base::rt::ScopedRealtimeThread rt;
            for (int f = 0; f < 5; ++f)
            {
                now += 20.0;
                dl.clear();
                gui.shell().frame(dl, now);
            }
        }
        const auto after = base::rt::violationCount();
        base::rt::setAbortOnViolation(true);
        CHECK(after == before);
        CHECK_FALSE(dl.commands().empty());
    }
}
