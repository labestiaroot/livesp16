// TRACK MENU (TrackView v2 with Live Device Chain Preview Strip, TWL-03.4): 4 lpx layout, 1-tap bypass dot, chip
// open, and deterministic 1280x768 & 800x480 rendering.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

TEST_CASE("snapshot.track_menu: Live Device Chain Preview Strip renders, bypasses on 1-tap, and opens FX", "[snapshot]")
{
    std::vector<std::string> sent;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::screens::FxSlotsView fxView;
    std::map<std::string, const void*, std::less<>> views;
    views["fx.slots"] = &fxView;

    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.measure = &snapshot::measure;
    cfg.commands = [&sent](const gui::UiCommand& c) {
        sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                       std::to_string(c.c));
        return true;
    };
    cfg.views = [&views](std::string_view n) -> const void* {
        const auto it = views.find(n);
        return it == views.end() ? nullptr : it->second;
    };

    gui::Shell shell(std::move(cfg));
    snapshot::homeTracks(shell.state());
    double now = 10000.0;
    gui::DrawList dl;
    const auto settle = [&] {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell.frame(dl, now);
        }
    };
    settle();

    REQUIRE(shell.open("track.menu"));
    settle();

    const auto collectTexts = [&] {
        std::vector<std::string> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    };
    const auto textsEmpty = collectTexts();
    const auto hasEmpty = [&](std::string_view t) {
        return std::find(textsEmpty.begin(), textsEmpty.end(), t) != textsEmpty.end();
    };
    CHECK(hasEmpty("TRACK TYPE"));
    CHECK(hasEmpty("BYPASS"));
    CHECK(hasEmpty("PLAYBACK"));
    CHECK(hasEmpty("AMP ENVELOPE"));
    CHECK(hasEmpty("LFO"));
    CHECK(hasEmpty("DEVICE CHAIN"));
    CHECK(hasEmpty("0 / 6"));
    CHECK(hasEmpty("ADD"));
    CHECK(hasEmpty("SEQUENCE"));
    CHECK(hasEmpty("MOTION"));
    const auto imgEmpty1280 = snapshot::render(dl, 1280, 768);
    const auto imgEmpty800 = snapshot::render(dl, 800, 480);
    REQUIRE(imgEmpty800.px.size() == 800u * 480u);
    CHECK(snapshot::compare(imgEmpty800, snapshot::render(dl, 800, 480), "track-menu-800").same());

    // Populate 2 devices (FX1 Delay active, FX2 Reverb bypassed).
    fxView.slots[0].effect = "delay";
    fxView.slots[0].name = "DELAY";
    fxView.slots[0].bypass = false;
    fxView.slots[1].effect = "reverb";
    fxView.slots[1].name = "REVERB";
    fxView.slots[1].bypass = true;
    ++fxView.changes;
    settle();

    const auto textsFull = collectTexts();
    const auto hasFull = [&](std::string_view t) {
        return std::find(textsFull.begin(), textsFull.end(), t) != textsFull.end();
    };
    CHECK(hasFull("2 / 6"));
    CHECK(hasFull("DELAY"));
    CHECK(hasFull("REVERB"));
    const auto imgPopulated1280 = snapshot::render(dl, 1280, 768);
    CHECK(snapshot::compare(imgEmpty1280, imgPopulated1280, "track-menu-diff").differing > 0);

    // 1-tap on bypass dot of chip 0 (660 + 84 - 18 = 726, 324 + 20 = 344) toggles bypass without leaving track.menu.
    const auto tap = [&](float cx, float cy) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        shell.dispatch(e, now);
        e.value = gui::touch::kUp;
        shell.dispatch(e, now);
        settle();
    };
    tap(726.0f, 344.0f);
    CHECK(shell.current().id == "track.menu");
    REQUIRE(sent.size() == 1);
    CHECK(sent[0] == "fx.toggleBypass 0 0 0");

    // Tap on chip 1 body (x = 752 + 42 = 794, y = 324 + 60 = 384) opens track.fx2.
    tap(794.0f, 384.0f);
    CHECK(shell.current().id == "track.fx2");
}
