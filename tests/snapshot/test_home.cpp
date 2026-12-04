// HOME Two-Layer SceneView (4x4 | 4x4, ADR-TWL-04, TWL-03.2) + ContextBar v2 (TWL-03.1): renders deterministically at
// 1280x768 and 800x480, honors 4 lpx grid alignment with zero overlap, and highlights focusedScene in State 1.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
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
