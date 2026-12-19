// PR-R1 forensic: UtilitySync retry posts_ accounting, EffectsPart rack SSOT, UiRouter typed dispatch.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/UtilitySync.h"
#include "app/views/Areas.h"
#include "edit/CommandBus.h"
#include "gui/render/DrawList.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/home/DeviceChainView.h"
#include "model/Project.h"
#include "params/Ids.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <string>
#include <vector>

namespace
{
struct UtilityRig
{
    app::EngineHost engine {2, 0, 44100.0};
    app::SettingsValues settings {};
    edit::CommandBus bus {};
    app::UtilitySync sync {engine.bridge(), settings, &bus};

    UtilityRig()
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
    void saturate()
    {
        const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
        for (int i = 0; i < 8192; ++i)
        {
            if (!engine.bridge().setParam(params::ParamId::TrackColour, scope, 1.0f))
                return;
        }
        FAIL("Expected EngineBridge::msgs_ to saturate");
    }
    void drain()
    {
        for (int i = 0; i < 32; ++i)
            engine.engine().processBlock();
    }
};
} // namespace

TEST_CASE("pr_r1: UtilitySync retry does not over-count posts_", "[app][pr_r1]")
{
    UtilityRig rig;
    rig.saturate();
    rig.settings.set("transport.metronomeVolume", 0, 64.0f);

    const auto beforeFailed = rig.sync.posts();
    rig.sync.frame(); // bridge saturated -> applied_.reset(), no posts_ added
    CHECK(rig.sync.posts() == beforeFailed);

    rig.drain();
    const auto beforeRetry = rig.sync.posts();
    rig.step(); // retry succeeds
    CHECK(rig.sync.posts() > beforeRetry);

    const auto after = rig.sync.posts();
    rig.step(); // idle -> no new posts
    CHECK(rig.sync.posts() == after);
}

TEST_CASE("pr_r1: EffectsPart rack SSOT stays synchronized with UiState", "[app][pr_r1]")
{
    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    app::GuiHost gui(bus, &engine, "");
    double now = 1000.0;
    auto frame = [&] {
        gui::DrawList dl;
        gui.shell().frame(dl, now += 20.0);
    };
    frame();
    REQUIRE(gui.shell().open("device.matrix"));
    frame();
    auto matrixRack = [&] {
        const auto* mv = static_cast<const gui::screens::DeviceMatrixView*>(gui.router().view("device.matrix"));
        REQUIRE(mv != nullptr);
        return mv->selectedRack;
    };

    for (int r : {0, 1, 5, 15})
    {
        INFO("rack " << r);
        REQUIRE(gui.router().command({"device.matrix.setRack", r, 0, 0}));
        CHECK(gui.shell().state().deviceMatrixRack == r);
        CHECK(matrixRack() == r);
    }

    // scene delete on pinned rack clears the pin and view follows active scene
    const int pinned = 7;
    REQUIRE(gui.router().command({"rack.toggleMute", pinned}));
    REQUIRE(gui.router().command({"device.matrix.setRack", pinned, 0, 0}));
    CHECK(gui.shell().state().deviceMatrixRack == pinned);
    CHECK(matrixRack() == pinned);
    REQUIRE(gui.router().command({"scene.delete", pinned}));
    CHECK(gui.shell().state().deviceMatrixRack == -1);
    CHECK(matrixRack() == 0);
}

TEST_CASE("pr_r1: UiRouter typed RouteId dispatch for all valid enum values", "[app][pr_r1]")
{
    app::UiRouter r;
    std::array<int, params::kRouteCount> vals {};
    for (std::size_t i = 0; i < params::kRouteCount; ++i)
        r.addView(static_cast<params::RouteId>(i), [&vals, i]() -> const void* { return &vals[i]; });

    CHECK(r.views() == params::kRouteCount);
    for (std::size_t i = 0; i < params::kRouteCount; ++i)
    {
        const auto id = static_cast<params::RouteId>(i);
        INFO(i);
        CHECK(r.view(id) == &vals[i]);
        const auto name = std::string(params::toString(id));
        CHECK(r.view(name) == &vals[i]);
    }
}
