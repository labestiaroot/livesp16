// Unit tests for /dev/fb0 multi-buffer negotiation + RED-02 page flipping (FbFlip.h) and /dev/fb1 i.MX6
// IPUv3 overlay ABI + triple-buffered OverlayController state machine (MxcFbProtocol.h).
#include "platform/imx6/io/FbFlip.h"
#include "platform/imx6/io/MxcFbProtocol.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <limits>
#include <vector>

namespace
{
using namespace platform::imx6::io;

// Compile-time ABI verification against Linux 3.0.101 Freescale mxcfb ioctls.
static_assert(sizeof(MxcFbGblAlpha) == 8);
static_assert(sizeof(MxcFbColorKey) == 8);
static_assert(sizeof(MxcFbPos) == 4);
static_assert(kMxcFbSetGblAlpha == 0x40084621UL);
static_assert(kMxcFbSetClrKey == 0x40084622UL);
static_assert(kMxcFbSetOverlayPos == 0xC0044624UL);
static_assert(kFbIoBlank == 0x4611UL);
static_assert(kFbBlankUnblank == 0);
static_assert(kFbBlankPowerdown == 4);
static_assert(kOverlayColorKeyRgb888 == 0x00FF00FFu);
static_assert(kOverlayColorKeyRgb565 == 0xF81Fu);

enum class OpKind
{
    SetPosition,
    SetColorKey,
    SetGlobalAlpha,
    Blank,
    PanDisplay,
    WaitVsync
};

struct OpEvent
{
    OpKind kind = OpKind::WaitVsync;
    MxcFbPos pos {};
    MxcFbColorKey key {};
    MxcFbGblAlpha alpha {};
    int blankMode = 0;
    std::uint32_t xoffset = 0;
    std::uint32_t yoffset = 0;
};

struct MockOverlayState
{
    std::vector<OpEvent> events;
    bool failSetPosition = false;
    bool failSetColorKey = false;
    bool failSetGlobalAlpha = false;
    bool failBlank = false;
    bool failPanDisplay = false;
    bool failWaitVsync = false;

    int count(OpKind k) const noexcept
    {
        int n = 0;
        for (const auto& e : events)
            if (e.kind == k)
                ++n;
        return n;
    }
};

OverlayOps makeMockOps(MockOverlayState& state) noexcept
{
    OverlayOps ops {};
    ops.ctx = &state;
    ops.setPosition = [](void* ctx, MxcFbPos pos) noexcept -> bool
    {
        auto* s = static_cast<MockOverlayState*>(ctx);
        s->events.push_back({OpKind::SetPosition, pos, {}, {}, 0, 0u, 0u});
        return ! s->failSetPosition;
    };
    ops.setColorKey = [](void* ctx, MxcFbColorKey key) noexcept -> bool
    {
        auto* s = static_cast<MockOverlayState*>(ctx);
        s->events.push_back({OpKind::SetColorKey, {}, key, {}, 0, 0u, 0u});
        return ! s->failSetColorKey;
    };
    ops.setGlobalAlpha = [](void* ctx, MxcFbGblAlpha alpha) noexcept -> bool
    {
        auto* s = static_cast<MockOverlayState*>(ctx);
        s->events.push_back({OpKind::SetGlobalAlpha, {}, {}, alpha, 0, 0u, 0u});
        return ! s->failSetGlobalAlpha;
    };
    ops.blank = [](void* ctx, int mode) noexcept -> bool
    {
        auto* s = static_cast<MockOverlayState*>(ctx);
        s->events.push_back({OpKind::Blank, {}, {}, {}, mode, 0u, 0u});
        return ! s->failBlank;
    };
    ops.panDisplay = [](void* ctx, std::uint32_t xoff, std::uint32_t yoff) noexcept -> bool
    {
        auto* s = static_cast<MockOverlayState*>(ctx);
        s->events.push_back({OpKind::PanDisplay, {}, {}, {}, 0, xoff, yoff});
        return ! s->failPanDisplay;
    };
    ops.waitVsync = [](void* ctx) noexcept -> bool
    {
        auto* s = static_cast<MockOverlayState*>(ctx);
        s->events.push_back({OpKind::WaitVsync, {}, {}, {}, 0, 0u, 0u});
        return ! s->failWaitVsync;
    };
    return ops;
}
} // namespace

TEST_CASE("fb0 multi-buffer negotiation enables 2-page flipping when yres_virtual=960 and VRAM suffice",
          "[imx6][fb][flip]")
{
    FbScreenConfig kernelCfg {800u, 480u, 800u, 480u, 0u, 0u, 16u, 1600u, 800u * 2u * 480u * 2u};
    std::uint32_t requestedYresVirtual = 0u;
    int putCalls = 0;

    const auto res = negotiateMultiBuffer(
        [&](FbScreenConfig& out) noexcept
        {
            out = kernelCfg;
            return true;
        },
        [&](const FbScreenConfig& desired) noexcept
        {
            ++putCalls;
            requestedYresVirtual = desired.yresVirtual;
            kernelCfg.yresVirtual = desired.yresVirtual;
            return true;
        },
        [&](FbScreenConfig& out) noexcept
        {
            out.lineLength = kernelCfg.lineLength;
            out.smemLen = kernelCfg.smemLen;
            return true;
        });

    CHECK(putCalls == 1);
    CHECK(requestedYresVirtual == 960u);
    CHECK(res.pageCount == 2);
    CHECK(res.initialYresVirtual == 480u);
    CHECK(res.activeYresVirtual == 960u);
    CHECK(res.resizedVirtual);

    const auto restore = red02RestoreParams(res);
    CHECK(restore.xoffset == 0u);
    CHECK(restore.yoffset == 0u);
    CHECK(restore.restoreYresVirtual == 480u);

    // When yres_virtual is already 960, no putVar is issued and RED-02 does not resize yres_virtual down.
    int secondPutCalls = 0;
    const auto alreadyResized = negotiateMultiBuffer(
        [&](FbScreenConfig& out) noexcept
        {
            out = kernelCfg;
            return true;
        },
        [&](const FbScreenConfig&) noexcept
        {
            ++secondPutCalls;
            return true;
        });
    CHECK(secondPutCalls == 0);
    CHECK(alreadyResized.pageCount == 2);
    CHECK_FALSE(alreadyResized.resizedVirtual);
    CHECK(red02RestoreParams(alreadyResized).restoreYresVirtual == 0u);
}

TEST_CASE("fb0 multi-buffer negotiation falls back gracefully to 1 page on driver clamp, error, or low VRAM",
          "[imx6][fb][flip]")
{
    SECTION("FBIOPUT_VSCREENINFO fails or driver clamps yres_virtual back to 480 (DRIFT-03-05)")
    {
        for (const bool putFails : {true, false})
        {
            FbScreenConfig kernelCfg {800u, 480u, 800u, 480u, 0u, 0u, 16u, 1600u, 800u * 2u * 480u * 2u};
            const auto res = negotiateMultiBuffer(
                [&](FbScreenConfig& out) noexcept
                {
                    out = kernelCfg;
                    return true;
                },
                [&](const FbScreenConfig&) noexcept
                {
                    // Driver either rejects putVar or clamps yresVirtual back to 480.
                    return ! putFails;
                });

            CHECK(res.pageCount == 1);
            CHECK(res.initialYresVirtual == 480u);
            CHECK(res.activeYresVirtual == 480u);
            CHECK_FALSE(res.resizedVirtual);
            const auto restore = red02RestoreParams(res);
            CHECK(restore.xoffset == 0u);
            CHECK(restore.yoffset == 0u);
            CHECK(restore.restoreYresVirtual == 0u);
        }
    }

    SECTION("yres_virtual reaches 960 but smem_len holds only 768000 bytes (1 page)")
    {
        FbScreenConfig kernelCfg {800u, 480u, 800u, 480u, 0u, 0u, 16u, 1600u, 768000u};
        const auto res = negotiateMultiBuffer(
            [&](FbScreenConfig& out) noexcept
            {
                out = kernelCfg;
                return true;
            },
            [&](const FbScreenConfig& desired) noexcept
            {
                kernelCfg.yresVirtual = desired.yresVirtual;
                return true;
            });

        CHECK(res.pageCount == 1);
        CHECK(res.initialYresVirtual == 480u);
        CHECK(res.activeYresVirtual == 960u);
        CHECK(res.resizedVirtual);
        CHECK(red02RestoreParams(res).restoreYresVirtual == 480u);
    }

    SECTION("getVar failure and overflow/zero geometry guards return 1 page safely")
    {
        const auto failRes = negotiateMultiBuffer(
            [](FbScreenConfig&) noexcept { return false; },
            [](const FbScreenConfig&) noexcept { return true; });
        CHECK(failRes.pageCount == 1);
        CHECK_FALSE(failRes.resizedVirtual);

        CHECK(maxSupportedPages({800u, 0u, 800u, 960u, 0u, 0u, 16u, 1600u, 1536000u}) == 1u);
        CHECK(maxSupportedPages({800u, 480u, 800u, 960u, 0u, 0u, 16u, 0u, 1536000u}) == 1u);
        CHECK(maxSupportedPages(
                  {800u, std::numeric_limits<std::uint32_t>::max() / 2u + 1u, 800u, 960u, 0u, 0u, 16u, 1600u, 1536000u}) ==
              1u);
    }
}

TEST_CASE("FbPageFlipper alternates front/back pages, pixel offsets, y-pans, and falls back to 1 page",
          "[imx6][fb][flip]")
{
    FbPageFlipper flipper(2, 480u, 800u, 0);
    REQUIRE(flipper.pageCount() == 2);
    CHECK(flipper.frontPage() == 0);
    CHECK(flipper.backPage() == 1);
    CHECK(flipper.pagePixelOffset(0) == 0u);
    CHECK(flipper.pagePixelOffset(1) == 480u * 800u);
    CHECK(flipper.panYOffset(0) == 0u);
    CHECK(flipper.panYOffset(1) == 480u);

    // Flip 0 -> 1 -> 0 -> 1
    CHECK(flipper.advanceFront() == 1);
    CHECK(flipper.frontPage() == 1);
    CHECK(flipper.backPage() == 0);
    CHECK(flipper.panYOffset(flipper.backPage()) == 0u);

    CHECK(flipper.advanceFront() == 0);
    CHECK(flipper.frontPage() == 0);
    CHECK(flipper.backPage() == 1);
    CHECK(flipper.panYOffset(flipper.backPage()) == 480u);

    CHECK(flipper.advanceFront() == 1);
    CHECK(flipper.backPage() == 0);

    // Initial front page 1 constructor
    FbPageFlipper startOne(2, 480u, 800u, 1);
    CHECK(startOne.frontPage() == 1);
    CHECK(startOne.backPage() == 0);

    // Fallback to single page forces pageCount == 1 and front/back == 0
    flipper.fallbackToSinglePage();
    CHECK(flipper.pageCount() == 1);
    CHECK(flipper.frontPage() == 0);
    CHECK(flipper.backPage() == 0);
    CHECK(flipper.panYOffset(flipper.backPage()) == 0u);
    CHECK(flipper.advanceFront() == 0);
}

TEST_CASE("mxcfb ABI constants, clamp helpers, computeOverlayPages, and OverlayPageRing rotation",
          "[imx6][fb][overlay]")
{
    REQUIRE(sizeof(MxcFbGblAlpha) == 8);
    REQUIRE(sizeof(MxcFbColorKey) == 8);
    REQUIRE(sizeof(MxcFbPos) == 4);
    REQUIRE(kMxcFbSetGblAlpha == 0x40084621UL);
    REQUIRE(kMxcFbSetClrKey == 0x40084622UL);
    REQUIRE(kMxcFbSetOverlayPos == 0xC0044624UL);
    REQUIRE(kFbIoBlank == 0x4611UL);
    REQUIRE(kFbBlankUnblank == 0);
    REQUIRE(kFbBlankPowerdown == 4);
    REQUIRE(kOverlayColorKeyRgb888 == 0x00FF00FFu);
    REQUIRE(kOverlayColorKeyRgb565 == 0xF81Fu);

    const auto neg = clampOverlayPos(-10, -25, 240, 320);
    CHECK(neg.x == 0);
    CHECK(neg.y == 0);

    const auto over = clampOverlayPos(700, 300, 240, 320);
    CHECK(over.x == 560);
    CHECK(over.y == 160);

    const auto inside = clampOverlayPos(120, 40, 240, 320);
    CHECK(inside.x == 120);
    CHECK(inside.y == 40);

    const auto oversized = clampOverlayPos(50, 50, 900, 600);
    CHECK(oversized.x == 0);
    CHECK(oversized.y == 0);

    CHECK(clampAlpha(-50) == 0);
    CHECK(clampAlpha(0) == 0);
    CHECK(clampAlpha(128) == 128);
    CHECK(clampAlpha(255) == 255);
    CHECK(clampAlpha(300) == 255);

    // /dev/fb1 (240x320, virtual 240x960, stride 480 bytes, smem_len 460800 -> 3 pages)
    CHECK(computeOverlayPages(320u, 960u, 480u, 460800u) == 3);
    CHECK(computeOverlayPages(320u, 1280u, 480u, 614400u) == 3); // clamped to kOverlayMaxPages (3)
    CHECK(computeOverlayPages(320u, 640u, 480u, 460800u) == 2);
    CHECK(computeOverlayPages(320u, 960u, 480u, 307200u) == 2);
    CHECK(computeOverlayPages(320u, 320u, 480u, 153600u) == 1);
    CHECK(computeOverlayPages(0u, 960u, 480u, 460800u) == 1);
    CHECK(computeOverlayPages(320u, 960u, 0u, 460800u) == 1);
    CHECK(computeOverlayPages(std::numeric_limits<std::uint32_t>::max(), 960u, 480u, 460800u) == 1);

    // Triple-buffer ring: 0 -> 1 -> 2 -> 0, yoffset: 0 -> 320 -> 640 -> 0
    OverlayPageRing ring(3, 320u, 240u);
    REQUIRE(ring.pageCount() == 3);
    CHECK(ring.frontPage() == 0);
    CHECK(ring.writePage() == 1);
    CHECK(ring.panYOffset(0) == 0u);
    CHECK(ring.panYOffset(1) == 320u);
    CHECK(ring.panYOffset(2) == 640u);
    CHECK(ring.pagePixelOffset(0) == 0u);
    CHECK(ring.pagePixelOffset(1) == 320u * 240u);
    CHECK(ring.pagePixelOffset(2) == 2u * 320u * 240u);

    CHECK(ring.advance() == 1);
    CHECK(ring.panYOffset(ring.frontPage()) == 320u);
    CHECK(ring.writePage() == 2);

    CHECK(ring.advance() == 2);
    CHECK(ring.panYOffset(ring.frontPage()) == 640u);
    CHECK(ring.writePage() == 0);

    CHECK(ring.advance() == 0);
    CHECK(ring.panYOffset(ring.frontPage()) == 0u);
    CHECK(ring.writePage() == 1);

    ring.reset();
    CHECK(ring.frontPage() == 0);
}

TEST_CASE("OverlayController presentXrgb converts XRGB8888 + color-key, rotates 3 pages, hides, and restores RED-02",
          "[imx6][fb][overlay]")
{
    MockOverlayState state;
    OverlayController ctrl;
    const OverlayGeometry geom {240, 320, 960u, 240, 460800u, 3, 800, 480};
    ctrl.configure(geom, makeMockOps(state));
    REQUIRE(ctrl.isOpen());
    REQUIRE_FALSE(ctrl.isVisible());
    REQUIRE(ctrl.pageCount() == 3);

    REQUIRE(ctrl.setPosition(700, 300));
    CHECK(ctrl.position().x == 560);
    CHECK(ctrl.position().y == 160);
    REQUIRE(ctrl.setColorKey(kOverlayColorKeyRgb888, true));
    REQUIRE(ctrl.setGlobalAlpha(192, true));
    state.events.clear();

    constexpr std::size_t kPagePixels = 240u * 320u;
    std::vector<std::uint16_t> fbMem(3u * kPagePixels, 0x1234u);
    std::vector<std::uint32_t> xrgb(kPagePixels, kOverlayColorKeyRgb888);
    xrgb[0] = kOverlayColorKeyRgb888; // magenta color-key -> 0xF81F
    xrgb[1] = 0x00FF0000u;            // red -> 0xF800
    xrgb[2] = 0x0000FF00u;            // green -> 0x07E0
    xrgb[3] = 0x000000FFu;            // blue -> 0x001F

    // Frame 1: writes page 1 (yoffset=320), applies attributes, pans, waits vsync, unblanks once.
    REQUIRE(ctrl.presentXrgb(fbMem.data(), fbMem.size() * sizeof(std::uint16_t), xrgb.data(), 240, 320, 240));
    CHECK(ctrl.isVisible());
    CHECK(ctrl.ring().frontPage() == 1);
    CHECK(fbMem[0] == 0x1234u); // page 0 untouched
    CHECK(fbMem[kPagePixels + 0] == kOverlayColorKeyRgb565);
    CHECK(fbMem[kPagePixels + 1] == 0xF800u);
    CHECK(fbMem[kPagePixels + 2] == 0x07E0u);
    CHECK(fbMem[kPagePixels + 3] == 0x001Fu);

    REQUIRE(state.events.size() == 6);
    CHECK(state.events[0].kind == OpKind::SetPosition);
    CHECK(state.events[0].pos.x == 560);
    CHECK(state.events[0].pos.y == 160);
    CHECK(state.events[1].kind == OpKind::SetColorKey);
    CHECK(state.events[1].key.enable == 1u);
    CHECK(state.events[1].key.colorKey == kOverlayColorKeyRgb888);
    CHECK(state.events[2].kind == OpKind::SetGlobalAlpha);
    CHECK(state.events[2].alpha.enable == 1);
    CHECK(state.events[2].alpha.alpha == 192);
    CHECK(state.events[3].kind == OpKind::PanDisplay);
    CHECK(state.events[3].yoffset == 320u);
    CHECK(state.events[4].kind == OpKind::WaitVsync);
    CHECK(state.events[5].kind == OpKind::Blank);
    CHECK(state.events[5].blankMode == kFbBlankUnblank);

    // Frame 2 (already visible): writes page 2 (yoffset=640), pans + vsync without re-unblanking.
    state.events.clear();
    REQUIRE(ctrl.presentXrgb(fbMem.data(), fbMem.size() * sizeof(std::uint16_t), xrgb.data(), 240, 320, 240));
    CHECK(ctrl.ring().frontPage() == 2);
    CHECK(fbMem[2u * kPagePixels + 0] == kOverlayColorKeyRgb565);
    CHECK(fbMem[2u * kPagePixels + 1] == 0xF800u);
    REQUIRE(state.events.size() == 2);
    CHECK(state.events[0].kind == OpKind::PanDisplay);
    CHECK(state.events[0].yoffset == 640u);
    CHECK(state.events[1].kind == OpKind::WaitVsync);

    // Frame 3 (partial 100x80 frame): writes page 0 (yoffset=0) and zero-fills uncovered pixels.
    state.events.clear();
    std::vector<std::uint32_t> smallXrgb(100u * 80u, 0x00FFFFFFu);
    smallXrgb[0] = kOverlayColorKeyRgb888;
    REQUIRE(ctrl.presentXrgb(fbMem.data(), fbMem.size() * sizeof(std::uint16_t), smallXrgb.data(), 100, 80, 100));
    CHECK(ctrl.ring().frontPage() == 0);
    CHECK(fbMem[0] == kOverlayColorKeyRgb565);
    CHECK(fbMem[1] == 0xFFFFu);
    CHECK(fbMem[100] == 0x0000u);        // cleared outside partial width
    CHECK(fbMem[80u * 240u] == 0x0000u); // cleared outside partial height
    REQUIRE(state.events.size() == 2);
    CHECK(state.events[0].kind == OpKind::PanDisplay);
    CHECK(state.events[0].yoffset == 0u);
    CHECK(state.events[1].kind == OpKind::WaitVsync);

    // hide() issues powerdown blank.
    state.events.clear();
    REQUIRE(ctrl.hide());
    CHECK_FALSE(ctrl.isVisible());
    REQUIRE(state.events.size() == 1);
    CHECK(state.events[0].kind == OpKind::Blank);
    CHECK(state.events[0].blankMode == kFbBlankPowerdown);

    // show() re-applies attributes, pans, waits vsync, and unblanks.
    state.events.clear();
    REQUIRE(ctrl.show());
    CHECK(ctrl.isVisible());
    CHECK(state.count(OpKind::Blank) == 1);
    CHECK(state.events.back().kind == OpKind::Blank);
    CHECK(state.events.back().blankMode == kFbBlankUnblank);

    // restoreRed02() runs full teardown: powerdown blank, disable alpha (0,0), disable colorKey (0,0), pan (0,0).
    state.events.clear();
    ctrl.restoreRed02();
    CHECK_FALSE(ctrl.isVisible());
    CHECK(ctrl.alpha().enable == 0);
    CHECK(ctrl.alpha().alpha == 0);
    CHECK(ctrl.colorKey().enable == 0u);
    CHECK(ctrl.colorKey().colorKey == 0u);
    CHECK(ctrl.position().x == 0);
    CHECK(ctrl.position().y == 0);
    CHECK(ctrl.ring().frontPage() == 0);
    REQUIRE(state.events.size() == 5);
    CHECK(state.events[0].kind == OpKind::Blank);
    CHECK(state.events[0].blankMode == kFbBlankPowerdown);
    CHECK(state.events[1].kind == OpKind::SetGlobalAlpha);
    CHECK(state.events[1].alpha.enable == 0);
    CHECK(state.events[1].alpha.alpha == 0);
    CHECK(state.events[2].kind == OpKind::SetColorKey);
    CHECK(state.events[2].key.enable == 0u);
    CHECK(state.events[2].key.colorKey == 0u);
    CHECK(state.events[3].kind == OpKind::PanDisplay);
    CHECK(state.events[3].xoffset == 0u);
    CHECK(state.events[3].yoffset == 0u);
    CHECK(state.events[4].kind == OpKind::WaitVsync);

    // Bounds & invalid geometry guards.
    CHECK_FALSE(ctrl.presentXrgb(fbMem.data(), 100u, xrgb.data(), 240, 320, 240));
    CHECK_FALSE(ctrl.presentXrgb(nullptr, fbMem.size() * sizeof(std::uint16_t), xrgb.data(), 240, 320, 240));
    CHECK_FALSE(ctrl.presentXrgb(fbMem.data(), fbMem.size() * sizeof(std::uint16_t), xrgb.data(), 0, 320, 240));

    ctrl.configure({0, 320, 960u, 240, 460800u, 3, 800, 480}, makeMockOps(state));
    CHECK_FALSE(ctrl.isOpen());
    CHECK_FALSE(ctrl.show());
    CHECK_FALSE(ctrl.hide());
}

TEST_CASE("D1.9 fb0: maxSupportedPages returns 1 on stock 800x480 and 2 ONLY when yres_virtual>=2*yres and smem_len "
          "are ALREADY pre-allocated (zero FBIOPUT_VSCREENINFO resize)",
          "[imx6][fb][flip][d1.9]")
{
    constexpr std::uint32_t kOnePageBytes = 1600u * 480u;       // 768,000 bytes (800x480 RGB565)
    constexpr std::uint32_t kTwoPageBytes = 2u * kOnePageBytes; // 1,536,000 bytes

    // Stock SP-16 boot-time fb0 (yres_virtual == 480): MUST report 1 page even when smem_len >= 2 pages so
    // Imx6Display never invokes FBIOPUT_VSCREENINFO to grow yres_virtual and relocate DMA smem_start.
    const FbScreenConfig stockSingleVram {800u, 480u, 800u, 480u, 0u, 0u, 16u, 1600u, kOnePageBytes};
    const FbScreenConfig stockLargeVram {800u, 480u, 800u, 480u, 0u, 0u, 16u, 1600u, kTwoPageBytes};
    CHECK(maxSupportedPages(stockSingleVram) == 1u);
    CHECK(maxSupportedPages(stockLargeVram) == 1u);

    // Partial virtual height (e.g. 959) or 1 byte short of 2 pages in smem_len -> MUST report 1 page.
    CHECK(maxSupportedPages({800u, 480u, 800u, 959u, 0u, 0u, 16u, 1600u, kTwoPageBytes}) == 1u);
    CHECK(maxSupportedPages({800u, 480u, 800u, 960u, 0u, 0u, 16u, 1600u, kTwoPageBytes - 1u}) == 1u);

    // Pre-allocated 2-page geometry (yres_virtual >= 960 AND smem_len >= 2 * line_length * yres) -> returns 2.
    const FbScreenConfig preallocatedTwo {800u, 480u, 800u, 960u, 0u, 0u, 16u, 1600u, kTwoPageBytes};
    CHECK(maxSupportedPages(preallocatedTwo) == 2u);
    CHECK(maxSupportedPages({800u, 480u, 800u, 1440u, 0u, 0u, 16u, 1600u, kTwoPageBytes + kOnePageBytes}) == 2u);

    // With pre-allocated 2-page geometry, negotiateMultiBuffer performs ZERO putVar (FBIOPUT_VSCREENINFO) calls.
    int putCalls = 0;
    const auto neg = negotiateMultiBuffer(
        [&](FbScreenConfig& out) noexcept
        {
            out = preallocatedTwo;
            return true;
        },
        [&](const FbScreenConfig&) noexcept
        {
            ++putCalls;
            return true;
        });
    CHECK(putCalls == 0);
    CHECK(neg.pageCount == 2);
    CHECK_FALSE(neg.resizedVirtual);
    CHECK(red02RestoreParams(neg).restoreYresVirtual == 0u);

    // Stock single-page FbPageFlipper stays pinned at page 0 (yoffset == 0) with zero panning/resizing.
    FbPageFlipper single(static_cast<int>(maxSupportedPages(stockSingleVram)), 480u, 800u, 0);
    CHECK(single.pageCount() == 1);
    CHECK(single.frontPage() == 0);
    CHECK(single.backPage() == 0);
    CHECK(single.panYOffset(single.backPage()) == 0u);
    CHECK(single.advanceFront() == 0);
}
