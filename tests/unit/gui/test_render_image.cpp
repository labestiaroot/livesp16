// DrawList images (DrawCmd::Op::Image, a CLAP plug-in's canvas): the soft rasteriser copies a 780 × 285 image 1:1 into
// the body at the unit's scale and samples the nearest pixel when scaled, with straight alpha and the command's
// opacity; damage follows the image's serial — the next serial damages only its dirty rectangles, any other change
// the whole image — and a partial redraw stays pixel-identical to a full one.
#include "gui/render/Damage.h"
#include "gui/render/Renderer.h"
#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <vector>

namespace
{
constexpr int kW = 780, kH = 285; // the canvas, 1:1 on the 800 × 480 panel
constexpr gui::RectF kBody {16, 152, 1248, 456};
constexpr std::uint32_t kBg = 0xFF0B0D10u;

std::uint32_t pattern(int x, int y, int seed = 0) noexcept
{
    return 0xFF000000u |
           static_cast<std::uint32_t>(((x * 7 + y * 13 + seed) & 0xFF) << 16 | (x & 0xFF) << 8 | (y & 0xFF));
}

struct Canvas
{
    std::vector<std::uint32_t> px = std::vector<std::uint32_t>(static_cast<std::size_t>(kW) * kH);
    std::vector<gui::ImageRect> dirty;
    gui::Image image {};
    Canvas()
    {
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
                at(x, y) = pattern(x, y);
        image = {px.data(), kW, kH, kW, 1, {}};
    }
    std::uint32_t& at(int x, int y) { return px[static_cast<std::size_t>(y) * kW + static_cast<std::size_t>(x)]; }
    // Repaints `r` and makes it the next serial's dirty rectangle.
    void paint(gui::ImageRect r, int seed)
    {
        for (int y = r.y; y < r.y + r.h; ++y)
            for (int x = r.x; x < r.x + r.w; ++x)
                at(x, y) = pattern(x, y, seed);
        dirty.assign(1, r);
        image.dirty = dirty;
        ++image.serial;
    }
};

void frame(gui::DrawList& dl, const gui::Image& img, std::uint32_t opacity = 0xFFFFFFFFu)
{
    dl.clear();
    dl.fill({0, 0, 1280, 768}, kBg);
    dl.fill({600, 300, 200, 40}, 0xFF262B33u, 6); // something else in the frame, under the image's edge
    dl.image(kBody, img, opacity);
    dl.text(640, 700, gui::Align::Centre, gui::TextStyleId::Label, 0xFFE8ECF2u, "UNDER THE CANVAS");
}

std::uint32_t pixel(const std::vector<std::uint32_t>& px, int w, int x, int y)
{
    return px[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] & 0xFFFFFFu;
}
} // namespace

TEST_CASE("render image: 1:1 at the unit's scale, the nearest pixel when scaled, straight alpha and opacity",
          "[render][image]")
{
    Canvas c;
    c.at(5, 5) = 0x80FF0000u; // half-transparent red over the background
    gui::DrawList dl;
    frame(dl, c.image);
    {
        auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(0.625f)),
                                      gui::makeMemoryPresenter(800, 480));
        gui::FrameTiming t;
        REQUIRE(r->render(dl, t));
        std::vector<std::uint32_t> px;
        REQUIRE(r->readPixels(px));
        // The body's corner {16, 152} lpx is panel pixel {10, 95}: every image pixel lands on one panel pixel.
        for (const auto& [x, y] :
             std::array<std::pair<int, int>, 6> {{{0, 0}, {1, 0}, {779, 0}, {0, 284}, {779, 284}, {400, 150}}})
            CHECK(pixel(px, 800, 10 + x, 95 + y) == (pattern(x, y) & 0xFFFFFFu));
        CHECK(pixel(px, 800, 9, 95) == (kBg & 0xFFFFFFu)); // nothing outside
        CHECK(pixel(px, 800, 790, 95) == (kBg & 0xFFFFFFu));
        CHECK(pixel(px, 800, 10, 94) == (kBg & 0xFFFFFFu));
        CHECK(pixel(px, 800, 10, 380) == (kBg & 0xFFFFFFu));
        const auto blended = pixel(px, 800, 15, 100);
        CHECK((blended >> 16) > 0x70);
        CHECK((blended >> 16) < 0x90);
        CHECK((blended & 0xFF) < 0x10);
    }
    {
        // Scale 1 (a 1280 × 768 window): 1.6 surface pixels per image pixel, each the image pixel under its centre.
        auto r =
            gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(1.0f)), gui::makeMemoryPresenter(1280, 768));
        gui::FrameTiming t;
        REQUIRE(r->render(dl, t));
        std::vector<std::uint32_t> px;
        REQUIRE(r->readPixels(px));
        for (const auto& [sx, sy] :
             std::array<std::pair<int, int>, 5> {{{0, 0}, {1, 1}, {2, 3}, {1247, 455}, {700, 200}}})
        {
            const int x = static_cast<int>((static_cast<float>(sx) + 0.5f) / 1.6f);
            const int y = static_cast<int>((static_cast<float>(sy) + 0.5f) / 1.6f);
            INFO(sx << "," << sy);
            CHECK(pixel(px, 1280, 16 + sx, 152 + sy) == (pattern(x, y) & 0xFFFFFFu));
        }
        CHECK(pixel(px, 1280, 15, 152) == (kBg & 0xFFFFFFu));
        CHECK(pixel(px, 1280, 16 + 1248, 152) == (kBg & 0xFFFFFFu));
    }
    {
        // Opacity: the command's alpha scales the image's.
        frame(dl, c.image, 0x80FFFFFFu);
        auto r = gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(0.625f)),
                                      gui::makeMemoryPresenter(800, 480));
        gui::FrameTiming t;
        REQUIRE(r->render(dl, t));
        std::vector<std::uint32_t> px;
        REQUIRE(r->readPixels(px));
        const auto p = pixel(px, 800, 10 + 400, 95 + 150), want = pattern(400, 150) & 0xFFFFFFu;
        CHECK(p != want);
        CHECK(std::abs(static_cast<int>(p & 0xFF) - static_cast<int>(((want & 0xFF) + (kBg & 0xFF)) / 2)) <= 2);
    }
}

TEST_CASE("render image: the next serial damages its dirty rectangles only; partial redraws match full ones",
          "[render][image][damage]")
{
    const auto& atlas = rendertest::atlas(0.625f);
    auto damaged = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    auto full = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas), gui::makeMemoryPresenter(800, 480), &atlas);
    full->setDamageTracking(false);
    Canvas c;
    gui::DrawList dl;
    const auto step = [&]
    {
        frame(dl, c.image);
        gui::FrameTiming a, b;
        REQUIRE(damaged->render(dl, a));
        REQUIRE(full->render(dl, b));
        std::vector<std::uint32_t> pa, pb;
        REQUIRE(damaged->readPixels(pa));
        REQUIRE(full->readPixels(pb));
        CHECK(rendertest::rgbOnly(pa) == rendertest::rgbOnly(pb));
        return a.damagedPixels;
    };
    step();
    CHECK(step() == 0); // the same serial: nothing to draw

    c.paint({100, 40, 20, 30}, 1); // one bar of the plug-in's picture
    const long bar = step();
    CHECK(bar > 0);
    CHECK(bar < 30L * 40); // the bar's 20 × 30 panel pixels and a margin, not the canvas

    c.paint({700, 200, 80, 85}, 2); // at the canvas' corner
    CHECK(step() < 100L * 100);

    c.paint({0, 0, 10, 10}, 3);
    c.paint({300, 100, 10, 10}, 4); // two serials at once: the first change was never shown
    CHECK(step() >= static_cast<long>(kW) * kH);

    c.paint({50, 50, 10, 10}, 5);
    c.dirty.clear(); // no rectangles: everything
    c.image.dirty = c.dirty;
    CHECK(step() >= static_cast<long>(kW) * kH);

    // The frame diff alone: the mapped rectangle, in canvas lpx.
    gui::FrameDiff diff(&atlas);
    gui::DamageTracker tracker;
    frame(dl, c.image);
    diff.diff(dl, tracker);
    (void) tracker.take(); // the first frame: everything
    c.paint({100, 40, 20, 30}, 6);
    frame(dl, c.image);
    diff.diff(dl, tracker);
    REQUIRE(tracker.rects().size() == 1);
    const auto r = tracker.rects()[0];
    CHECK(r.x == Catch::Approx(16 + 100 * 1.6));
    CHECK(r.y == Catch::Approx(152 + 40 * 1.6));
    CHECK(r.w == Catch::Approx(20 * 1.6));
    CHECK(r.h == Catch::Approx(30 * 1.6));
}
