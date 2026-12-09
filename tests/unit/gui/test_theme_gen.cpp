// PR-D2 SPEC-D2-06: Generated ThemeTokens contract enforces dark-only TORAIZ PRO STUDIO palette
// (no light theme tokens) and exact PR-D2 compact chrome & rigid radii constants.
#include "gui/ThemeTokens.h"
#include "gui/theme/Theme.h"

#include <catch_amalgamated.hpp>

#include <cstdint>

namespace
{
namespace tk = gui::tokens;

int luminance(std::uint32_t argb) noexcept
{
    const int r = static_cast<int>((argb >> 16) & 0xFFu);
    const int g = static_cast<int>((argb >> 8) & 0xFFu);
    const int b = static_cast<int>(argb & 0xFFu);
    return (r * 299 + g * 587 + b * 114) / 1000;
}
} // namespace

TEST_CASE("SPEC-D2-06: Generated theme tokens are dark-only (no light theme), rigid radii, compact sizes",
          "[gui][prd2][spec-d2-06]")
{
    // Both palette(false) and palette(true) resolve to the dark TORAIZ PRO STUDIO palette.
    const auto& pFalse = gui::theme::palette(false);
    const auto& pTrue = gui::theme::palette(true);
    REQUIRE(pFalse.bg == pTrue.bg);
    REQUIRE(pFalse.surface1 == pTrue.surface1);
    REQUIRE(pFalse.text1 == pTrue.text1);
    REQUIRE(pFalse.accent == pTrue.accent);

    // Dark background / high-contrast foreground invariant (never inverted light theme).
    CHECK(luminance(pFalse.bg) < 32);
    CHECK(luminance(pFalse.surface1) < 48);
    CHECK(luminance(pFalse.text1) > 200);

    // Rigid Pioneer radii tokens & compact chrome size tokens generated from resources/design/tokens.json.
    CHECK(tk::radiusS <= 2);
    CHECK(tk::radiusM <= 2);
    CHECK(tk::sizeStatusRow == 32);
    CHECK(tk::sizeContextBar == 80);
    CHECK(tk::sizeKnobStrip == 96);
    CHECK(tk::sizeRail == 160);
    CHECK(tk::sizeHitMin == 44);
}
