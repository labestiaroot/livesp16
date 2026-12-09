// PR-D2 SPEC-D2-05 & SPEC-D2-07: Pioneer Industrial Rigid ThemeStyle (cornerRadius <= 2 lpx),
// zero-allocation Palette/style getters (>= 21 colours, no light palette), sanitizeStyle fail-closed clamping,
// and FolderTabs onGrid/hitTest/active tab seamless merge (no bottom divider beneath active tab).
#include "base/rt/RealtimeContract.h"
#include "gui/core/UiState.h"
#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/FolderTabs.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstring>

namespace
{
namespace tk = gui::tokens;

bool samePalette(const tk::Palette& a, const tk::Palette& b) noexcept
{
    return std::memcmp(&a, &b, sizeof(tk::Palette)) == 0;
}
} // namespace

TEST_CASE("SPEC-D2-05: ThemeStyle enforces cornerRadius <= 2 lpx and FolderTabs merges active tab seamlessly",
          "[gui][prd2][spec-d2-05]")
{
    const auto& def = gui::theme::defaultStyle();
    REQUIRE(def.cornerRadius <= 2.0f);
    REQUIRE(def.cornerRadius >= 0.0f);
    REQUIRE(def.outlineWidth == 1.5f);
    REQUIRE(def.focusOutlineWidth == 2.0f);
    REQUIRE(def.tabAccentHeight == 3.0f);

    // Fail-closed sanitization clamps adversarial future theme values.
    {
        const auto hi = gui::theme::sanitizeStyle({16.0f, 9.0f, 10.0f, 12.0f});
        CHECK(hi.cornerRadius <= 2.0f);
        CHECK(hi.outlineWidth == 2.0f);
        CHECK(hi.focusOutlineWidth == 2.5f);
        CHECK(hi.tabAccentHeight == 3.0f);

        const auto lo = gui::theme::sanitizeStyle({-4.0f, -1.0f, 0.0f, 0.0f});
        CHECK(lo.cornerRadius == 0.0f);
        CHECK(lo.outlineWidth == 1.0f);
        CHECK(lo.focusOutlineWidth == 1.5f);
        CHECK(lo.tabAccentHeight == 2.0f);
    }

    // FolderTabs: strict 4 lpx grid, hitTest across tabs/gaps/disabled, and seamless active tab bottom fusion.
    const std::array<gui::FolderTabItem, 3> items {{{"RACKS"}, {"TRACKS"}, {"LOCKED", 0, false}}};
    gui::FolderTabsModel model {
        .container = {16.0f, 128.0f, 1248.0f, 528.0f},
        .tabHeight = 44.0f,
        .tabWidth = 160.0f,
        .tabStripW = 488.0f,
        .tabGap = 4.0f,
        .tabs = items,
        .active = 1,
        .pressed = -1,
    };
    REQUIRE(gui::FolderTabs::isOnGrid(model));
    const auto t0 = gui::FolderTabs::tabRect(model, 0);
    const auto t1 = gui::FolderTabs::tabRect(model, 1);
    const auto t2 = gui::FolderTabs::tabRect(model, 2);
    const auto body = gui::FolderTabs::bodyRect(model);
    CHECK(gui::layout::onGrid(t0));
    CHECK(gui::layout::onGrid(t1));
    CHECK(gui::layout::onGrid(body));
    CHECK(body.y == 172.0f);
    CHECK(body.h == 484.0f);

    // Hit-testing: active & enabled tabs hit, gap & outside & disabled tab return -1.
    CHECK(gui::FolderTabs::hitTest(model, t0.x + 10.0f, t0.y + 10.0f) == 0);
    CHECK(gui::FolderTabs::hitTest(model, t1.x + 10.0f, t1.y + 10.0f) == 1);
    CHECK(gui::FolderTabs::hitTest(model, t2.x + 10.0f, t2.y + 10.0f) == -1); // disabled
    CHECK(gui::FolderTabs::hitTest(model, t0.right() + 2.0f, t0.y + 10.0f) == -1); // 4 lpx gap
    CHECK(gui::FolderTabs::hitTest(model, body.x + 40.0f, body.y + 40.0f) == -1);  // inside body, not tab

    // Render and verify:
    //   1. All DrawCmd radii are <= 2 lpx.
    //   2. Active tab (t1) has a 3 lpx accent cap at its top edge AND a body-fill seam covering its bottom join
    //      (zero border-strong bottom divider drawn across t1's interior join).
    gui::DrawList dl;
    gui::FocusState focus;
    gui::UiContext ctx {gui::theme::palette(), {}, 1000.0, focus, def};
    gui::FolderTabs::draw(dl, ctx, model);

    bool sawAccentCap = false;
    bool sawActiveSeam = false;
    bool sawDividerAcrossActive = false;
    const auto& pal = gui::theme::palette();
    for (const auto& cmd : dl.commands())
    {
        CHECK(cmd.radius <= 2.0f);
        if (cmd.op == gui::DrawCmd::Op::Fill)
        {
            // 3 lpx accent cap at top of active tab t1.
            if (cmd.argb == pal.accent && cmd.rect.x >= t1.x && cmd.rect.x + cmd.rect.w <= t1.right() + 0.5f &&
                cmd.rect.y == t1.y && cmd.rect.h >= 2.0f && cmd.rect.h <= 3.0f)
                sawAccentCap = true;
            // Continuous surface1 fusion fill extending from active tab top seamlessly past body.y (erasing top seam).
            if (cmd.argb == pal.surface1 && cmd.rect.x >= t1.x && cmd.rect.x + cmd.rect.w <= t1.right() + 0.5f &&
                cmd.rect.y == t1.y && cmd.rect.bottom() > body.y)
                sawActiveSeam = true;
            // Check no thin horizontal divider in borderStrong/border spanning strictly across active tab bottom AFTER seam.
            if ((cmd.argb == pal.borderStrong || cmd.argb == pal.border) && cmd.rect.h <= 2.5f &&
                cmd.rect.y >= body.y - 1.0f && cmd.rect.y <= body.y + 2.0f &&
                cmd.rect.x < t1.x + 4.0f && cmd.rect.x + cmd.rect.w > t1.right() - 4.0f)
                sawDividerAcrossActive = true;
        }
    }
    CHECK(sawAccentCap);
    CHECK(sawActiveSeam);
    CHECK_FALSE(sawDividerAcrossActive);
}

TEST_CASE("SPEC-D2-07: Palette holds >= 21 colours, ignores legacy light flag, and performs 0 heap allocations",
          "[gui][prd2][spec-d2-07]")
{
    static_assert(sizeof(tk::Palette) / sizeof(std::uint32_t) >= 21u, "Palette must contain >= 21 ARGB words");
    REQUIRE(sizeof(tk::Palette) / sizeof(std::uint32_t) == 21u);

    // PR-D2 D-19: palette(false) returns the exact same TORAIZ PRO STUDIO dark palette as palette(true).
    REQUIRE(samePalette(gui::theme::palette(false), gui::theme::palette(true)));
    REQUIRE(samePalette(gui::theme::palette(true), tk::dark));

    // Zero heap allocations in palette, style, trackColour, ledColour, faded, and textStyle getters.
    base::rt::setAbortOnViolation(false);
    const auto before = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        volatile std::uint32_t sink = 0;
        for (int i = 0; i < 64; ++i)
        {
            const auto& p = gui::theme::palette((i & 1) != 0);
            const auto& s = gui::theme::defaultStyle();
            const auto f = gui::theme::faded(p, 0.35f);
            sink ^= p.bg ^ p.accent ^ f.surface1 ^ gui::theme::trackColour((i % 16) + 1, (i & 2) != 0) ^
                    gui::theme::ledColour(gui::theme::trackColour((i % 16) + 1)) ^
                    gui::theme::lockedTint(p.accent);
            sink ^= static_cast<std::uint32_t>(s.cornerRadius + gui::theme::textStyle(gui::TextStyleId::Label).size);
        }
        (void) sink;
    }
    const auto after = base::rt::violationCount();
    base::rt::setAbortOnViolation(true);
    CHECK(after == before);
}
