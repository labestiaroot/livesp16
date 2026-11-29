// v1 pixel parity of the software renderer (plan §12.1: the GUI's acceptance is pixel identity with v1): the reference
// DrawList (RenderFixtures.h, every op, radius, stroke, alpha, text style and symbol, fractional edges, shapes past the
// canvas edge) drawn by v2's soft backend with v1's atlas (tests/fixtures/atlas-v1) gives exactly v1's pixels at the
// panel size (800 × 480, scale 0.625) and the canvas size (1280 × 768, scale 1), with damage tracking off, on (a full
// frame) and as a partial redraw over the previous variant. The reference hashes are FNV-1a 64 of the 0x00RRGGBB pixels
// v1's soft renderer drew (feat/external-audio-interface e971b41). Every backend, NEON included
// (scripts/armel-check.sh), must reproduce them.
#include "unit/gui/RenderFixtures.h"

#include "gui/render/GlyphAtlas.h"
#include "gui/render/Renderer.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstring>
#include <vector>

namespace
{
std::uint64_t fnv(const std::vector<std::uint32_t>& px)
{
    std::uint64_t h = 0xcbf29ce484222325ull;
    const auto* p = reinterpret_cast<const unsigned char*>(px.data());
    std::size_t n = px.size() * 4;
    for (; n >= 8; n -= 8, p += 8)
    {
        std::uint64_t w;
        std::memcpy(&w, p, 8);
        h = (h ^ w) * 0x100000001b3ull;
    }
    for (; n > 0; --n, ++p)
        h = (h ^ *p) * 0x100000001b3ull;
    return h;
}

struct Reference
{
    int w, h, variant;
    std::uint64_t hash;
};
constexpr Reference kV1[] = {
    {800, 480, 0, 0xf2f2ca073e32f8e5ull},  {800, 480, 1, 0xf609ae5df2423083ull},
    {800, 480, 2, 0x2c63ce3b95c03ce3ull},  {1280, 768, 0, 0x0b4d366439701ae7ull},
    {1280, 768, 1, 0xc1ec6a73053ab92full}, {1280, 768, 2, 0x4816c36c77fbd281ull},
};
} // namespace

TEST_CASE("render parity: the soft backend draws v1's pixels of the reference list", "[render][parity]")
{
    const std::string v1Dir = rendertest::v1AtlasDir();
    for (const auto& ref : kV1)
        for (int mode = 0; mode < 3; ++mode) // 0 full redraw, 1 damage tracking (first frame), 2 partial over v0
        {
            INFO(ref.w << "x" << ref.h << " variant " << ref.variant << " mode " << mode);
            const auto& atlas = rendertest::atlas(gui::CanvasTransform::fit(ref.w, ref.h).scale, v1Dir);
            auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(ref.w, ref.h),
                                          &atlas);
            r->setDamageTracking(mode != 0);
            gui::FrameTiming t;
            if (mode == 2)
            {
                gui::DrawList first;
                rendertest::referenceList(first, 0);
                REQUIRE(r->render(first, t));
            }
            gui::DrawList dl;
            rendertest::referenceList(dl, ref.variant);
            REQUIRE(r->render(dl, t));
            if (mode == 2 && ref.variant != 0)
                CHECK((t.damagedPixels > 0 && t.damagedPixels < static_cast<long>(ref.w) * ref.h));
            std::vector<std::uint32_t> px;
            REQUIRE(r->readPixels(px));
            CHECK(fnv(px) == ref.hash);
        }
}

TEST_CASE("render parity: a second identical frame changes nothing", "[render][damage]")
{
    for (const auto& [w, h] : {std::pair{800, 480}, std::pair{1280, 768}})
    {
        const auto& atlas = rendertest::atlas(gui::CanvasTransform::fit(w, h).scale);
        auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(w, h), &atlas);
        gui::DrawList dl;
        rendertest::referenceList(dl);
        gui::FrameTiming t;
        REQUIRE(r->render(dl, t));
        CHECK(t.damagedPixels == static_cast<long>(w) * h);
        std::vector<std::uint32_t> a, b;
        REQUIRE(r->readPixels(a));
        REQUIRE(r->render(dl, t));
        CHECK(t.damagedPixels == 0);
        REQUIRE(r->readPixels(b));
        CHECK(a == b);
    }
}
