// XY FX screen (PR-B2): the screen opens via the shell, produces a non-null body, and renders a non-blank frame.
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <unordered_set>

namespace
{
bool hasNonBlankPixels(const snapshot::Image& img)
{
    if (img.px.empty() || img.w <= 0 || img.h <= 0)
        return false;
    const std::uint32_t first = img.px.front() & 0x00ffffffu;
    std::unordered_set<std::uint32_t> colors;
    colors.reserve(8);
    for (const auto p : img.px)
    {
        const std::uint32_t rgb = p & 0x00ffffffu;
        colors.insert(rgb);
        if (colors.size() > 1)
            return true;
    }
    // A single-colour framebuffer is considered blank for this regression.
    return first != 0x000000u && colors.size() == 1;
}
} // namespace

TEST_CASE("xyfx: opens and renders a non-blank frame", "[snapshot][xyfx]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("xyfx"));
    const auto& dl = fx.settle();
    REQUIRE(fx.shell->body() != nullptr);
    CHECK(! dl.commands().empty());

    const auto img = snapshot::render(dl);
    REQUIRE(img.w == 1280);
    REQUIRE(img.h == 768);
    REQUIRE(static_cast<int>(img.px.size()) == img.w * img.h);
    CHECK(hasNonBlankPixels(img));
}
