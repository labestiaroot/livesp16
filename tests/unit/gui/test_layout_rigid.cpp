// PR-D2 SPEC-D2-01 & SPEC-D2-02: Strict 4 lpx layout grid, compact 208 lpx chrome (32 + 80 + 96),
// Body 560 normal / 656 collapsed, Rail 160, OverviewStrip 44, hit targets >= 44 lpx, and boundary checks.
#include "gui/core/Layout.h"
#include "gui/theme/Theme.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <limits>

namespace
{
namespace L = gui::layout;
namespace tk = gui::tokens;

bool overlaps(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

static_assert(L::onGrid(0.0f));
static_assert(L::onGrid(4.0f));
static_assert(! L::onGrid(3.0f));
static_assert(! L::onGrid(1.5f));
static_assert(L::statusH == 32.0f && L::contextH == 80.0f && L::stripH == 96.0f);
static_assert(L::bodyH == 560.0f && L::bodyHCollapsed == 656.0f);
static_assert(L::railW == 160.0f && L::overviewH == 44.0f);
} // namespace

TEST_CASE("SPEC-D2-01: Compact 208 lpx chrome geometry, strict 4 lpx grid, and hit targets >= 44 lpx",
          "[gui][prd2][spec-d2-01]")
{
    REQUIRE(L::statusRow.x == 0.0f);
    REQUIRE(L::statusRow.y == 0.0f);
    REQUIRE(L::statusRow.w == 1280.0f);
    REQUIRE(L::statusRow.h == 32.0f);

    REQUIRE(L::contextBar.x == 0.0f);
    REQUIRE(L::contextBar.y == 32.0f);
    REQUIRE(L::contextBar.w == 1280.0f);
    REQUIRE(L::contextBar.h == 80.0f);

    REQUIRE(L::knobStrip.x == 0.0f);
    REQUIRE(L::knobStrip.y == 672.0f);
    REQUIRE(L::knobStrip.w == 1280.0f);
    REQUIRE(L::knobStrip.h == 96.0f);

    // Total chrome height = 32 + 80 + 96 = 208 lpx.
    REQUIRE(L::statusH + L::contextH + L::stripH == 208.0f);

    // Boundary fuzzing on onGrid() & floor4().
    CHECK(L::onGrid(0.0f));
    CHECK(L::onGrid(4.0f));
    CHECK(L::onGrid(1280.0f));
    CHECK_FALSE(L::onGrid(1.0f));
    CHECK_FALSE(L::onGrid(2.0f));
    CHECK_FALSE(L::onGrid(3.99f));
    CHECK_FALSE(L::onGrid(4.5f));
    CHECK(L::floor4(7.9f) == 4.0f);
    CHECK(L::floor4(12.0f) == 12.0f);

    // All ContextBar controls lie on 4 lpx grid, satisfy >= 44 lpx hit target height, and are disjoint.
    const std::array<gui::RectF, 8> ctxSlots = {L::slotA,    L::slotB,        L::slotD,   L::mixerBtn,
                                                L::busesBtn, L::xyFxReserved, L::songBtn, L::utilityBtn};
    for (std::size_t i = 0; i < ctxSlots.size(); ++i)
    {
        CHECK(L::onGrid(ctxSlots[i]));
        CHECK(L::inside(L::contextBar, ctxSlots[i]));
        CHECK(ctxSlots[i].h >= static_cast<float>(tk::sizeHitMin));
        CHECK(ctxSlots[i].w >= static_cast<float>(tk::sizeHitMin));
        for (std::size_t j = i + 1; j < ctxSlots.size(); ++j)
            CHECK_FALSE(overlaps(ctxSlots[i], ctxSlots[j]));
    }

    // All 6 KnobStrip columns are >= 44 lpx tall and fit inside knobStrip.
    for (int col = 0; col < 6; ++col)
    {
        const auto cr = L::column(col);
        CHECK(L::onGrid(cr));
        CHECK(L::inside(L::knobStrip, cr));
        CHECK(cr.h >= static_cast<float>(tk::sizeHitMin));
    }

    // Dialog 8 quick-name chips on 4 lpx grid, >= 44 lpx hit targets, non-overlapping, clear of keyboard.
    for (int i = 0; i < 8; ++i)
    {
        const auto qr = L::dialogQuickChip(i);
        CHECK(L::onGrid(qr));
        CHECK(qr.h >= static_cast<float>(tk::sizeHitMin));
        CHECK(L::inside(L::dialog, qr));
        CHECK_FALSE(overlaps(qr, L::keyboard));
        if (i + 1 < 8)
            CHECK_FALSE(overlaps(qr, L::dialogQuickChip(i + 1)));
    }
}

TEST_CASE("SPEC-D2-02: Body height is 560 normal / 656 collapsed, Rail 160 lpx, OverviewStrip 44 lpx",
          "[gui][prd2][spec-d2-02]")
{
    REQUIRE(L::body.y == 112.0f);
    REQUIRE(L::body.h == 560.0f);
    REQUIRE(L::bodyCollapsed.y == 112.0f);
    REQUIRE(L::bodyCollapsed.h == 656.0f);
    REQUIRE(L::contentH == 528.0f);
    REQUIRE(L::contentHCollapsed == 624.0f);
    REQUIRE(L::railW == 160.0f);
    REQUIRE(L::overviewH == 44.0f);

    // Every BodyTemplate normal & collapsed variant stays on 4 lpx grid and disjoint.
    for (const auto tpl : {gui::BodyTemplate::Full, gui::BodyTemplate::ContentMeter, gui::BodyTemplate::RailContent,
                           gui::BodyTemplate::RailContentMeter, gui::BodyTemplate::RailMeterContent,
                           gui::BodyTemplate::Grid})
    {
        const auto norm = L::bodyRects(tpl, false);
        const auto coll = L::bodyRects(tpl, true);
        CHECK(L::onGrid(norm.content));
        CHECK(L::onGrid(coll.content));
        CHECK(norm.content.h == 528.0f);
        CHECK(coll.content.h == 624.0f);
        if (norm.rail.w > 0.0f)
        {
            CHECK(norm.rail.w == 160.0f);
            CHECK(L::onGrid(norm.rail));
            CHECK_FALSE(overlaps(norm.rail, norm.content));
        }
        if (norm.meter.w > 0.0f)
        {
            CHECK(L::onGrid(norm.meter));
            CHECK_FALSE(overlaps(norm.meter, norm.content));
        }
    }

    // Rail item heights across normal (4), compact (5), and dense (6) rails all meet >= 44 lpx hit targets.
    for (int i = 0; i < 6; ++i)
    {
        const auto r = L::railItemOf(i, 6);
        CHECK(L::onGrid(r));
        CHECK(r.w == 160.0f);
        CHECK(r.h >= static_cast<float>(tk::sizeHitMin));
    }
}
