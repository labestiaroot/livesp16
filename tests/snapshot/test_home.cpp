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
