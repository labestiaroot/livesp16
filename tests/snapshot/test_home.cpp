// HOME Two-Layer SceneView (4x4 | 4x4, ADR-TWL-04, TWL-03.2) + ContextBar v2 (TWL-03.1): renders deterministically at
// 1280x768 and 800x480, honors 4 lpx grid alignment with zero overlap, and highlights focusedScene in State 1.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

TEST_CASE("snapshot.home: SceneView 4x4|4x4 and ContextBar v2 render deterministically at 1280x768 and 800x480",
          "[snapshot]")
{
    namespace L = gui::layout;
    // ContextBar v2 & SceneView geometry is strictly aligned to 4 lpx and non-overlapping.
    for (const auto& r : {L::slotA, L::slotB, L::slotD, L::scopePill, L::slotE, L::devicesBtn, L::songBtn, L::utilityBtn})
        CHECK(L::onGrid(r));
    CHECK(L::slotE.x + L::slotE.w == L::utilityBtn.x + L::utilityBtn.w);
    CHECK(L::devicesBtn.x + L::devicesBtn.w < L::songBtn.x);
    CHECK(L::songBtn.x + L::songBtn.w < L::utilityBtn.x);
    for (int n = 1; n <= base::kScenes; ++n)
    {
        const auto sr = L::sceneTileRect(n);
        const auto tr = L::dualTrackTileRect(n);
        CHECK(L::onGrid(sr));
        CHECK(L::onGrid(tr));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, sr));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, tr));
        CHECK(sr.x + sr.w < 640.0f);
        CHECK(tr.x > 640.0f);
    }

    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    const auto& dl0 = fx.settle();
    std::vector<std::string> texts;
    for (const auto& c : dl0.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(dl0.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };

    // ContextBar v2 elements present; legacy TRACKS button absent.
    CHECK(has("DEVICES (0)"));
    CHECK(has("SONG"));
    CHECK(has("UTILITY"));
    CHECK(has("SCOPE"));
    CHECK(has("GLB"));
    CHECK_FALSE(has("TRACKS"));

    // SceneView 4x4 | 4x4 left Scenes and right Tracks present.
    CHECK(has("SCN 01"));
    CHECK(has("R01"));
    CHECK(has("Kick_01"));
    CHECK(has("MIDI CH.10"));
    CHECK(has("P01"));

    // Deterministic 1280x768 and 800x480 renders.
    const auto img1280a = snapshot::render(dl0, 1280, 768);
    const auto img1280b = snapshot::render(dl0, 1280, 768);
    REQUIRE(img1280a.px.size() == 1280u * 768u);
    CHECK(snapshot::compare(img1280a, img1280b, "home-1280").same());

    const auto img800a = snapshot::render(dl0, 800, 480);
    const auto img800b = snapshot::render(dl0, 800, 480);
    REQUIRE(img800a.px.size() == 800u * 480u);
    CHECK(snapshot::compare(img800a, img800b, "home-800").same());

    // State 1 focus changes rendered pixels in the left 4x4 Scene matrix.
    fx.shell->state().focusedScene = 2;
    const auto& dl1 = fx.settle();
    const auto imgFocused = snapshot::render(dl1, 1280, 768);
    const auto diff = snapshot::compare(img1280a, imgFocused, "home-focus");
    CHECK(diff.differing > 0);
    CHECK(diff.y0 >= 152);
    CHECK(diff.x1 < 640);
}

TEST_CASE("snapshot.home: SceneView SHIFT contextual bar State 0 (SCENE) vs State 1 (R_N > T_M) preserves non-SHIFT frame",
          "[snapshot]")
{
    std::vector<std::string> sent;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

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

    gui::Shell shell(std::move(cfg));
    snapshot::homeTracks(shell.state());
    shell.state().scene = 3;
    shell.state().selectedTrack = 6;
    shell.state().focusedScene = -1;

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
    const auto texts = [&] {
        std::vector<std::string> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    };
    const auto has = [&](std::string_view t) {
        const auto list = texts();
        return std::find(list.begin(), list.end(), t) != list.end();
    };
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
    const auto actionX = [](int slot) { return 244.0f + 256.0f * static_cast<float>(slot) + 120.0f; };

    // Non-SHIFT baseline has no SHIFT ACTION bar.
    settle();
    CHECK_FALSE(has("SHIFT ACTION"));
    const auto baseline = snapshot::render(dl, 1280, 768);

    // State 0 (Global, focusedScene == -1): displays "SCENE 03" and dispatches scene.* / modals.
    shell.state().shift = true;
    settle();
    CHECK(has("SHIFT ACTION"));
    CHECK(has("SCENE 03"));
    CHECK(has("COPY"));
    CHECK(has("PASTE"));
    CHECK(has("COPY TO"));
    CHECK(has("DELETE"));
    const auto shift0 = snapshot::render(dl, 1280, 768);
    CHECK(snapshot::compare(baseline, shift0, "home-shift-diff").differing > 0);
    const auto shift0_800 = snapshot::render(dl, 800, 480);
    CHECK(snapshot::compare(shift0_800, snapshot::render(dl, 800, 480), "home-shift-800").same());

    tap(actionX(0), 596.0f);
    tap(actionX(1), 596.0f);
    REQUIRE(sent.size() == 2);
    CHECK(sent[0] == "scene.copy 2 0 0");
    CHECK(sent[1] == "scene.paste 2 0 0");

    tap(actionX(2), 596.0f);
    REQUIRE(shell.popupDepth() == 1);
    CHECK(has("COPY SCENE TO"));
    shell.back();
    settle();
    CHECK(shell.popupDepth() == 0);

    tap(actionX(3), 596.0f);
    REQUIRE(shell.popupDepth() == 1);
    CHECK(has("DELETE SCENE"));
    shell.back();
    settle();
    CHECK(shell.popupDepth() == 0);

    // State 1 (focusedScene = 4, selectedTrack = 6): displays "R05 > T06" and dispatches track.* / modals.
    sent.clear();
    shell.state().focusedScene = 4;
    settle();
    CHECK(has("SHIFT ACTION"));
    CHECK(has("R05 \xE2\x80\xBA T06"));

    tap(actionX(0), 596.0f);
    tap(actionX(1), 596.0f);
    REQUIRE(sent.size() == 2);
    CHECK(sent[0] == "track.copy 4 5 1");
    CHECK(sent[1] == "track.paste 4 5 1");

    tap(actionX(2), 596.0f);
    REQUIRE(shell.popupDepth() == 1);
    CHECK(has("COPY TRACK TO"));
    shell.back();
    settle();

    tap(actionX(3), 596.0f);
    REQUIRE(shell.popupDepth() == 1);
    CHECK(has("DELETE TRACK"));
    shell.back();
    settle();

    // Releasing SHIFT restores the non-SHIFT frame pixel-for-pixel (reset focusedScene to -1).
    shell.state().shift = false;
    shell.state().focusedScene = -1;
    settle();
    CHECK_FALSE(has("SHIFT ACTION"));
    CHECK(snapshot::compare(baseline, snapshot::render(dl, 1280, 768), "home-nonshift-restored").same());
}

TEST_CASE("snapshot.home: Bug 2 Selector turn and SelectorPush in SceneView State 0 (Global) vs State 1 (Focused)",
          "[snapshot][bug2]")
{
    std::vector<std::string> sent;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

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

    gui::Shell shell(std::move(cfg));
    snapshot::homeTracks(shell.state());
    shell.state().scene = 1;
    shell.state().selectedTrack = 1;
    shell.state().focusedScene = -1;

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
    const auto turnSelector = [&](int delta) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = hal::Control::Selector;
        e.value = static_cast<std::int16_t>(delta);
        shell.dispatch(e, now);
        now += 10.0;
    };
    const auto pushSelector = [&] {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Press;
        e.control = hal::Control::SelectorPush;
        e.value = 127;
        shell.dispatch(e, now);
        now += 10.0;
    };

    settle();
    const auto baseline = snapshot::render(dl, 1280, 768);

    // State 0 (Global, focusedScene == -1): Selector turn cycles scene.selectGlobal with 0 <-> 15 wrap,
    // visually highlights the cursored tile in the left 4x4 matrix, and does NOT enter State 1 or track.menu.
    turnSelector(1);
    CHECK(shell.current().id == "home");
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.size() == 1);
    CHECK(sent.back() == "scene.selectGlobal 1 0 0");
    settle();
    const auto imgCursor1 = snapshot::render(dl, 1280, 768);
    const auto diff1 = snapshot::compare(baseline, imgCursor1, "home-global-cursor-1");
    CHECK(diff1.differing > 0);
    CHECK(diff1.y0 >= 152);
    CHECK(diff1.x1 < 640);

    turnSelector(-2); // wraps 1 -> 0 -> 15
    CHECK(shell.current().id == "home");
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.size() == 2);
    CHECK(sent.back() == "scene.selectGlobal 15 0 0");
    settle();
    const auto imgCursor15 = snapshot::render(dl, 1280, 768);
    const auto diff15 = snapshot::compare(baseline, imgCursor15, "home-global-cursor-15");
    CHECK(diff15.differing > 0);
    CHECK(diff15.y0 >= 151); // 2 lpx stroke centered at contentTop+0.8 (152.8) reaches y=151
    CHECK(diff15.x1 < 640);
    CHECK(snapshot::compare(imgCursor1, imgCursor15, "home-global-cursor-1-vs-15").differing > 0);

    turnSelector(1); // wraps 15 -> 0
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.size() == 3);
    CHECK(sent.back() == "scene.selectGlobal 0 0 0");

    turnSelector(3); // cursor at Scene 4 (index 3)
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.size() == 4);
    CHECK(sent.back() == "scene.selectGlobal 3 0 0");

    // SelectorPush in State 0 enters State 1 (focusedScene == target, scene.focus) without opening track.menu.
    pushSelector();
    CHECK(shell.current().id == "home");
    CHECK(shell.state().focusedScene == 3);
    REQUIRE(sent.size() == 5);
    CHECK(sent.back() == "scene.focus 3 0 0");
    settle();

    // State 1 (focusedScene >= 0): Selector cycles selectedTrack 1..16 with wrap.
    turnSelector(-1);
    CHECK(shell.state().selectedTrack == 16);
    CHECK(shell.state().focusedScene == 3);
    turnSelector(1);
    CHECK(shell.state().selectedTrack == 1);
    turnSelector(4);
    CHECK(shell.state().selectedTrack == 5);
    CHECK(shell.current().id == "home");

    // State 1 + SHIFT: Selector cycles focusedScene 0..15 with wrap.
    shell.state().shift = true;
    turnSelector(-4); // wraps 3 -> 15
    CHECK(shell.state().focusedScene == 15);
    CHECK(sent.back() == "scene.focus 15 0 0");
    CHECK(shell.state().selectedTrack == 5);
    turnSelector(1); // wraps 15 -> 0
    CHECK(shell.state().focusedScene == 0);
    CHECK(sent.back() == "scene.focus 0 0 0");
    turnSelector(2);
    CHECK(shell.state().focusedScene == 2);
    CHECK(sent.back() == "scene.focus 2 0 0");
    shell.state().shift = false;

    // SelectorPush in State 1 opens track.menu; SHIFT + SelectorPush opens track.browse (Sample track).
    pushSelector();
    CHECK(shell.current().id == "track.menu");
    CHECK(shell.state().focusedScene == 2);
    CHECK(shell.state().selectedTrack == 5);

    shell.back();
    settle();
    REQUIRE(shell.current().id == "home");
    REQUIRE(shell.state().focusedScene == 2);

    shell.state().shift = true;
    pushSelector();
    shell.state().shift = false;
    CHECK(shell.current().id == "track.browse");
}
