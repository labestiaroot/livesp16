// The screens' command / view router: exact ids win over prefixes, the longest prefix wins, unknown ids and views
// answer false / null, frame hooks run in order.
#include "app/UiRouter.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <vector>

TEST_CASE("UiRouter: exact and prefix commands, views, frame hooks")
{
    app::UiRouter r;
    std::vector<std::string> seen;
    r.addCommand("arranger.", [&](const gui::UiCommand& c) {
        seen.push_back("prefix:" + std::string(c.id));
        return true;
    });
    r.addCommand("arranger.row.", [&](const gui::UiCommand& c) {
        seen.push_back("long:" + std::string(c.id));
        return c.a > 0;
    });
    r.addCommand("arranger.clear", [&](const gui::UiCommand&) {
        seen.push_back("exact");
        return true;
    });
    CHECK(r.command({"arranger.copy", 1}));
    CHECK(r.command({"arranger.clear"}));
    CHECK_FALSE(r.command({"arranger.row.edit", 0})); // the handler refuses
    CHECK(r.command({"arranger.row.edit", 2}));
    CHECK_FALSE(r.command({"scene.copy"}));
    CHECK(r.hasCommand("arranger.anything"));
    CHECK_FALSE(r.hasCommand("scene.copy"));
    CHECK(seen == std::vector<std::string> {"prefix:arranger.copy", "exact", "long:arranger.row.edit",
                                            "long:arranger.row.edit"});

    int value = 7;
    r.addView("demo", [&] { return static_cast<const void*>(&value); });
    CHECK(r.view("demo") == &value);
    CHECK(r.view("missing") == nullptr);

    std::vector<int> order;
    r.addFrame([&](double) { order.push_back(1); });
    r.addFrame([&](double) { order.push_back(2); });
    r.frame(0);
    CHECK(order == std::vector<int> {1, 2});
}

#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "edit/CommandBus.h"
#include "gui/screens/home/DeviceChainView.h"
#include "model/Project.h"

TEST_CASE("SPEC-D2-18 & SPEC-D2-19: device.matrix.* bounds validation, useDeviceTarget & fx.select round-trip",
          "[app][prd2][spec-d2-18][spec-d2-19]")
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

    // 1. Open device.matrix and verify DeviceMatrixView is served cleanly.
    REQUIRE(gui.shell().open("device.matrix"));
    frame();
    const auto* mv = static_cast<const gui::screens::DeviceMatrixView*>(gui.router().view("device.matrix"));
    REQUIRE(mv != nullptr);
    CHECK(mv->maxChains == base::kMaxActiveTrackChains);

    // 2. Adversarial out-of-range fuzzing on device.matrix.* commands: must fail safely without mutating project.
    CHECK_FALSE(gui.router().command({"device.matrix.select", -1, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.matrix.select", 99, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.matrix.select", 2, -1, 0}));
    CHECK_FALSE(gui.router().command({"device.matrix.select", 2, 16, 0}));
    CHECK_FALSE(gui.router().command({"device.matrix.select", 2, 0, 99}));
    CHECK_FALSE(gui.router().command({"device.matrix.open", 99, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.matrix.toggleBypass", -1, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.matrix.move", 2, 0, 99}));
    CHECK_FALSE(gui.router().command({"device.matrix.setOutput", 99, 0, 2}));
    CHECK_FALSE(gui.router().command({"device.matrix.setOutput", 0, -1, 2}));
    CHECK_FALSE(gui.router().command({"device.matrix.setOutput", 0, 0, 99}));

    // setRack clamps negative and >15 safely to [0..15].
    REQUIRE(gui.router().command({"device.matrix.setRack", -5, 0, 0}));
    CHECK(gui.shell().state().deviceMatrixRack == 0);
    REQUIRE(gui.router().command({"device.matrix.setRack", 99, 0, 0}));
    CHECK(gui.shell().state().deviceMatrixRack == base::kRacks - 1);
    REQUIRE(gui.router().command({"device.matrix.setRack", 2, 0, 0}));
    CHECK(gui.shell().state().deviceMatrixRack == 2);

    // 3. Valid device.matrix.select targets Track 1 Slot 0 on Rack 2, then fx.select round-trip from "device.matrix"
    //    inserts FX into Rack 2 Track 1 Slot 0 and returns cleanly to "device.matrix".
    REQUIRE(gui.router().command({"device.matrix.select", 2, 0, 0}));
    REQUIRE(gui.shell().open("fx.select"));
    frame();
    REQUIRE(gui.shell().popupDepth() == 1);
    // Select item 1 (first non-NONE insert FX) via Selector turn + push.
    gui.shell().dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, now += 20.0);
    gui.shell().dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 100}, now += 20.0);
    frame();
    CHECK(gui.shell().popupDepth() == 0);
    CHECK(gui.shell().current().id == "device.matrix");
    CHECK(bus.project().scenes[2].tracks[0].chainSlot(0).type != model::EffectType::Off);

    // 4. device.matrix.open navigates directly into "device.fx" on the exact targeted slot; fx.select round-trips back to "device.fx".
    REQUIRE(gui.router().command({"device.matrix.open", 2, 0, 0}));
    frame();
    CHECK(gui.shell().current().id == "device.fx");
    REQUIRE(gui.shell().open("fx.select"));
    frame();
    REQUIRE(gui.shell().popupDepth() == 1);
    gui.shell().back();
    frame();
    CHECK(gui.shell().popupDepth() == 0);
    CHECK(gui.shell().current().id == "device.fx");

    // 5. device.matrix.setOutput routes Rack 2 to Out 3-4 (value 2) and persists on model.
    REQUIRE(gui.router().command({"device.matrix.setOutput", 0, 2, 2}));
    CHECK(bus.project().scenes[2].bus.output == model::OutputAssign::Out34);
}
