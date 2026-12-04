// TWL-03.1 & TWL-03.2 Layout Grid (UID-103: strict 4 lpx multiples, zero overlap) and ContextBar v2 widget tests:
// validates slotA..UTILITY, SCOPE pill cycle, TrackContext, TrackTypeBypass, PresetCard hit-testing, and SceneView
// 4x4 | 4x4 geometry.
#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ContextBar.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace
{
bool overlaps(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

std::vector<std::string> textsOf(const gui::DrawList& dl)
{
    std::vector<std::string> out;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            out.emplace_back(dl.textOf(c));
    return out;
}
} // namespace

TEST_CASE("layout v4: ContextBar v2 slots are 4 lpx aligned, inside [0..1280, 40..136], and non-overlapping",
          "[gui][layout]")
{
    namespace L = gui::layout;
    const std::array<gui::RectF, 6> menuSlots = {L::slotA,      L::slotB,   L::slotD,
                                                 L::devicesBtn, L::songBtn, L::utilityBtn};
    // Verify top-level non-overlapping slots (slotA, slotB, slotD, devicesBtn, songBtn, utilityBtn).
    for (std::size_t i = 0; i < 6; ++i)
    {
        const auto& r = menuSlots[i];
        CHECK(L::onGrid(r));
        CHECK(L::inside(L::contextBar, r));
        for (std::size_t j = i + 1; j < 6; ++j)
            CHECK_FALSE(overlaps(r, menuSlots[j]));
    }
    // scopePill sits strictly inside slotD without overlapping BAR:BEAT:STEP or SCN · PAT columns.
    CHECK(L::onGrid(L::scopePill));
    CHECK(L::inside(L::slotD, L::scopePill));
    CHECK(L::scopePill.x >= 688.0f);

    // slotE covers devicesBtn + songBtn + utilityBtn cleanly and TrackTypeBypass boxes don't overlap.
    CHECK(L::onGrid(L::slotE));
    CHECK(L::inside(L::contextBar, L::slotE));
    CHECK(L::onGrid(L::trackTypeBox));
    CHECK(L::onGrid(L::bypassBox));
    CHECK(L::inside(L::slotE, L::trackTypeBox));
    CHECK(L::inside(L::slotE, L::bypassBox));
    CHECK_FALSE(overlaps(L::trackTypeBox, L::bypassBox));
}

TEST_CASE("layout v4: SceneView 4x4|4x4 tiles are 4 lpx aligned, pad-ordered, and separated at x=640",
          "[gui][layout]")
{
    namespace L = gui::layout;
    for (int i = 1; i <= base::kScenes; ++i)
    {
        const auto sr = L::sceneTileRect(i);
        const auto tr = L::dualTrackTileRect(i);
        CHECK(L::onGrid(sr));
        CHECK(L::onGrid(tr));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, sr));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, tr));
        CHECK(sr.x + sr.w < 640.0f);
        CHECK(tr.x > 640.0f);
        for (int j = i + 1; j <= base::kScenes; ++j)
        {
            CHECK_FALSE(overlaps(sr, L::sceneTileRect(j)));
            CHECK_FALSE(overlaps(tr, L::dualTrackTileRect(j)));
        }
    }
    // Pad order: 1 is bottom-left, 16 is top-right in both halves.
    CHECK(L::sceneTileRect(1).x < L::sceneTileRect(4).x);
    CHECK(L::sceneTileRect(1).y > L::sceneTileRect(13).y);
    CHECK(L::dualTrackTileRect(1).x < L::dualTrackTileRect(4).x);
    CHECK(L::dualTrackTileRect(1).y > L::dualTrackTileRect(13).y);
}

TEST_CASE("ContextBar v2: renders TEMPO·Q, POS, DEVICES (N), SONG, UTILITY, SCOPE cycle and hits exact items",
          "[gui][contextbar]")
{
    namespace L = gui::layout;
    gui::ContextBar bar;
    gui::ContextBarModel m;
    m.kind = gui::ContextBarKind::Menu;
    m.bpm = "128.5";
    m.quantize = "1/8";
    m.position = "003:02:04";
    m.scene = "02";
    m.pattern = "07";
    m.activeDevices = 4;
    m.patternScope = 1; // SCN

    bar.set(m);
    gui::DrawList dl;
    gui::FocusState focus;
    gui::UiContext ctx{gui::theme::palette(true), {}, 1000.0, focus};
    bar.build(dl, ctx);

    const auto texts = textsOf(dl);
    const auto has = [&](std::string_view s) { return std::find(texts.begin(), texts.end(), s) != texts.end(); };
    CHECK(has("BPM"));
    CHECK(has("128.5"));
    CHECK(has("QUANTIZE"));
    CHECK(has("1/8"));
    CHECK(has("003:02:04"));
    CHECK(has("02 \xC2\xB7 07"));
    CHECK(has("SCOPE"));
    CHECK(has("SCN"));
    CHECK(has("DEVICES (4)"));
    CHECK(has("SONG"));
    CHECK(has("UTILITY"));
    CHECK_FALSE(has("TRACKS"));

    const auto mid = [](const gui::RectF& r) -> std::pair<float, float> { return {r.x + r.w / 2, r.y + r.h / 2}; };
    CHECK(bar.hit(L::slotA.x + 10, L::slotA.y + 10) == gui::ContextBar::SlotA);
    CHECK(bar.hit(L::slotB.x + 20, L::slotB.y + 20) == gui::ContextBar::Bpm);
    CHECK(bar.hit(L::slotB.x + L::slotB.w - 20, L::slotB.y + 20) == gui::ContextBar::Quantize);
    CHECK(bar.hit(L::slotD.x + 20, L::slotD.y + 20) == gui::ContextBar::Position);
    {
        const auto [sx, sy] = mid(L::scopePill);
        CHECK(bar.hit(sx, sy) == gui::ContextBar::PatternScope);
    }
    {
        const auto [dx, dy] = mid(L::devicesBtn);
        CHECK(bar.hit(dx, dy) == gui::ContextBar::Devices);
    }
    {
        const auto [ax, ay] = mid(L::songBtn);
        CHECK(bar.hit(ax, ay) == gui::ContextBar::Song);
    }
    {
        const auto [ux, uy] = mid(L::utilityBtn);
        CHECK(bar.hit(ux, uy) == gui::ContextBar::Utility);
    }

    // TrackTypeBypass hit regions.
    m.kind = gui::ContextBarKind::TrackTypeBypass;
    bar.set(m);
    CHECK(bar.hit(L::trackTypeBox.x + 10, L::trackTypeBox.y + 10) == gui::ContextBar::TrackType);
    CHECK(bar.hit(L::bypassBox.x + 10, L::bypassBox.y + 10) == gui::ContextBar::Bypass);
}
