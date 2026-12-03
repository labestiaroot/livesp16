// Pure C++20 Freescale/NXP i.MX6 IPUv3 /dev/fb1 (DISP3 FG) hardware overlay protocol, geometry helpers,
// triple-buffer page ring, and injectable state machine. Zero <linux/fb.h> or <linux/mxcfb.h> dependencies so host
// unit tests and armel builds include it cleanly.
#pragma once

#include "platform/imx6/io/ScreenMath.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace platform::imx6::io
{
// Exact Linux 3.0.101 mxcfb ABI structs & ioctl request codes (without kernel headers).
struct MxcFbGblAlpha
{
    std::int32_t enable = 0;
    std::int32_t alpha = 0;
};
static_assert(sizeof(MxcFbGblAlpha) == 8);

inline constexpr unsigned long kMxcFbSetGblAlpha = 0x40084621UL; // _IOW('F', 0x21, MxcFbGblAlpha)

struct MxcFbColorKey
{
    std::uint32_t enable = 0;
    std::uint32_t colorKey = 0;
};
static_assert(sizeof(MxcFbColorKey) == 8);

inline constexpr unsigned long kMxcFbSetClrKey = 0x40084622UL; // _IOW('F', 0x22, MxcFbColorKey)

struct MxcFbPos
{
    std::uint16_t x = 0;
    std::uint16_t y = 0;
};
static_assert(sizeof(MxcFbPos) == 4);

inline constexpr unsigned long kMxcFbSetOverlayPos = 0xC0044624UL; // _IOWR('F', 0x24, MxcFbPos)

inline constexpr unsigned long kFbIoBlank = 0x4611UL;
inline constexpr int kFbBlankUnblank = 0;
inline constexpr int kFbBlankPowerdown = 4;

// Observed SP-16 display & /dev/fb1 (DISP3 FG) hardware constants (DRIFT-03-09).
inline constexpr int kFb0Width = 800;
inline constexpr int kFb0Height = 480;
inline constexpr int kDefaultOverlayW = 240;
inline constexpr int kDefaultOverlayH = 320;
inline constexpr int kOverlayMaxPages = 3;
inline constexpr std::uint32_t kDefaultOverlayVirtualH = 960u;
inline constexpr std::uint32_t kDefaultOverlaySmemLen = 460800u;
inline constexpr std::uint32_t kOverlayColorKeyRgb888 = 0x00FF00FFu;
inline constexpr std::uint16_t kOverlayColorKeyRgb565 = 0xF81Fu;

[[nodiscard]] constexpr MxcFbPos clampOverlayPos(int x, int y, int overlayW, int overlayH,
                                                  int screenW = kFb0Width, int screenH = kFb0Height) noexcept
{
    const int safeOverlayW = overlayW > 0 ? overlayW : 0;
    const int safeOverlayH = overlayH > 0 ? overlayH : 0;
    const int maxX = std::max(0, screenW - safeOverlayW);
    const int maxY = std::max(0, screenH - safeOverlayH);
    const int u16Max = static_cast<int>(std::numeric_limits<std::uint16_t>::max());
    const int clampedX = std::clamp(x, 0, std::min(maxX, u16Max));
    const int clampedY = std::clamp(y, 0, std::min(maxY, u16Max));
    return {static_cast<std::uint16_t>(clampedX), static_cast<std::uint16_t>(clampedY)};
}

[[nodiscard]] constexpr int clampAlpha(int alpha) noexcept
{
    return std::clamp(alpha, 0, 255);
}

[[nodiscard]] constexpr int computeOverlayPages(std::uint32_t yres, std::uint32_t yresVirtual,
                                                std::uint32_t lineLength, std::uint32_t smemLen) noexcept
{
    if (yres == 0u || lineLength == 0u)
        return 1;
    const std::uint64_t onePageBytes = static_cast<std::uint64_t>(lineLength) * static_cast<std::uint64_t>(yres);
    const std::uint64_t smem = static_cast<std::uint64_t>(smemLen);
    for (int pages = kOverlayMaxPages; pages >= 2; --pages)
    {
        const auto p32 = static_cast<std::uint32_t>(pages);
        const auto p64 = static_cast<std::uint64_t>(pages);
        if (yres <= std::numeric_limits<std::uint32_t>::max() / p32 &&
            onePageBytes <= std::numeric_limits<std::uint64_t>::max() / p64 &&
            yresVirtual >= p32 * yres &&
            smem >= onePageBytes * p64)
        {
            return pages;
        }
    }
    return 1;
}

// Triple-buffer (or 1..3 page) ring rotation: 0 -> 1 -> 2 -> 0.
class OverlayPageRing
{
public:
    constexpr OverlayPageRing() noexcept = default;
    constexpr OverlayPageRing(int pageCount, std::uint32_t yres, std::uint32_t stridePixels) noexcept
        : pageCount_(std::clamp(pageCount, 1, kOverlayMaxPages)),
          yres_(yres),
          stridePixels_(stridePixels)
    {}

    [[nodiscard]] constexpr int pageCount() const noexcept { return pageCount_; }
    [[nodiscard]] constexpr int frontPage() const noexcept { return frontPage_; }
    [[nodiscard]] constexpr int writePage() const noexcept
    {
        return pageCount_ <= 1 ? 0 : ((frontPage_ + 1) % pageCount_);
    }

    [[nodiscard]] constexpr std::size_t pagePixelOffset(int page) const noexcept
    {
        if (page <= 0)
            return 0u;
        return static_cast<std::size_t>(page) * static_cast<std::size_t>(yres_) *
               static_cast<std::size_t>(stridePixels_);
    }

    [[nodiscard]] constexpr std::uint32_t panYOffset(int page) const noexcept
    {
        if (page <= 0)
            return 0u;
        return static_cast<std::uint32_t>(page) * yres_;
    }

    constexpr int advance() noexcept
    {
        frontPage_ = writePage();
        return frontPage_;
    }

    constexpr void reset() noexcept { frontPage_ = 0; }

private:
    int pageCount_ = 1;
    std::uint32_t yres_ = 0;
    std::uint32_t stridePixels_ = 0;
    int frontPage_ = 0;
};

struct OverlayGeometry
{
    int width = 0;
    int height = 0;
    std::uint32_t virtualHeight = 0;
    int stridePixels = 0;
    std::uint32_t smemLen = 0;
    int pageCount = 1;
    int screenWidth = kFb0Width;
    int screenHeight = kFb0Height;
};

struct OverlayOps
{
    bool (*setPosition)(void* ctx, MxcFbPos pos) noexcept = nullptr;
    bool (*setColorKey)(void* ctx, MxcFbColorKey key) noexcept = nullptr;
    bool (*setGlobalAlpha)(void* ctx, MxcFbGblAlpha alpha) noexcept = nullptr;
    bool (*blank)(void* ctx, int blankMode) noexcept = nullptr;
    bool (*panDisplay)(void* ctx, std::uint32_t xoffset, std::uint32_t yoffset) noexcept = nullptr;
    bool (*waitVsync)(void* ctx) noexcept = nullptr;
    void* ctx = nullptr;
};

// State machine driving /dev/fb1 (DISP3 FG) through injectable OverlayOps for host tests and Linux ioctls.
class OverlayController
{
public:
    void configure(const OverlayGeometry& geom, OverlayOps ops) noexcept
    {
        geom_ = geom;
        if (geom_.width <= 0 || geom_.height <= 0 || geom_.stridePixels <= 0)
        {
            reset();
            return;
        }
        const int pages = std::clamp(geom_.pageCount, 1, kOverlayMaxPages);
        geom_.pageCount = pages;
        ring_ = OverlayPageRing(pages, static_cast<std::uint32_t>(geom_.height),
                                static_cast<std::uint32_t>(geom_.stridePixels));
        ops_ = ops;
        open_ = true;
        visible_ = false;
        pos_ = clampOverlayPos(pos_.x, pos_.y, geom_.width, geom_.height, geom_.screenWidth, geom_.screenHeight);
    }

    void reset() noexcept
    {
        open_ = false;
        visible_ = false;
        pos_ = {};
        alpha_ = {};
        colorKey_ = {0u, kOverlayColorKeyRgb888};
        geom_ = {};
        ring_ = {};
        ops_ = {};
    }

    [[nodiscard]] bool isOpen() const noexcept { return open_; }
    [[nodiscard]] bool isVisible() const noexcept { return visible_; }
    [[nodiscard]] int width() const noexcept { return geom_.width; }
    [[nodiscard]] int height() const noexcept { return geom_.height; }
    [[nodiscard]] int stridePixels() const noexcept { return geom_.stridePixels; }
    [[nodiscard]] int pageCount() const noexcept { return ring_.pageCount(); }
    [[nodiscard]] MxcFbPos position() const noexcept { return pos_; }
    [[nodiscard]] MxcFbGblAlpha alpha() const noexcept { return alpha_; }
    [[nodiscard]] MxcFbColorKey colorKey() const noexcept { return colorKey_; }
    [[nodiscard]] const OverlayPageRing& ring() const noexcept { return ring_; }

    bool setPosition(int x, int y) noexcept
    {
        pos_ = clampOverlayPos(x, y, geom_.width, geom_.height, geom_.screenWidth, geom_.screenHeight);
        if (! open_)
            return false;
        return ops_.setPosition ? ops_.setPosition(ops_.ctx, pos_) : true;
    }

    bool setGlobalAlpha(int alpha, bool enable) noexcept
    {
        alpha_ = {enable ? 1 : 0, clampAlpha(alpha)};
        if (! open_)
            return false;
        return ops_.setGlobalAlpha ? ops_.setGlobalAlpha(ops_.ctx, alpha_) : true;
    }

    bool setColorKey(std::uint32_t rgb888, bool enable) noexcept
    {
        colorKey_ = {enable ? 1u : 0u, rgb888};
        if (! open_)
            return false;
        return ops_.setColorKey ? ops_.setColorKey(ops_.ctx, colorKey_) : true;
    }

    void blitXrgb(std::uint16_t* dstRgb565, int dstStridePixels, const std::uint32_t* xrgbPixels,
                  int srcW, int srcH, int srcStridePixels) const noexcept
    {
        if (dstRgb565 == nullptr || xrgbPixels == nullptr || dstStridePixels <= 0 || srcStridePixels <= 0)
            return;
        const int copyW = (geom_.width > 0) ? std::min(srcW, geom_.width) : srcW;
        const int copyH = (geom_.height > 0) ? std::min(srcH, geom_.height) : srcH;
        if (copyW <= 0 || copyH <= 0)
            return;
        for (int y = 0; y < copyH; ++y)
        {
            toRgb565(xrgbPixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(srcStridePixels),
                     dstRgb565 + static_cast<std::size_t>(y) * static_cast<std::size_t>(dstStridePixels),
                     copyW);
        }
    }

    bool show() noexcept
    {
        if (! open_)
            return false;
        if (! applyAttributes())
            return false;
        if (ops_.panDisplay && ! ops_.panDisplay(ops_.ctx, 0u, ring_.panYOffset(ring_.frontPage())))
            return false;
        if (ops_.waitVsync)
            (void) ops_.waitVsync(ops_.ctx);
        if (ops_.blank && ! ops_.blank(ops_.ctx, kFbBlankUnblank))
            return false;
        visible_ = true;
        return true;
    }

    bool hide() noexcept
    {
        if (! open_)
            return false;
        const bool ok = ops_.blank ? ops_.blank(ops_.ctx, kFbBlankPowerdown) : true;
        visible_ = false;
        return ok;
    }

    bool presentXrgb(std::uint16_t* mappedBase, std::size_t mappedBytes, const std::uint32_t* xrgbPixels,
                     int srcW, int srcH, int srcStridePixels) noexcept
    {
        if (! open_ || mappedBase == nullptr || xrgbPixels == nullptr || srcW <= 0 || srcH <= 0 ||
            srcStridePixels <= 0)
            return false;

        const int writePage = ring_.writePage();
        const std::size_t pxOffset = ring_.pagePixelOffset(writePage);
        const std::size_t pagePixels =
            static_cast<std::size_t>(geom_.height) * static_cast<std::size_t>(geom_.stridePixels);
        if ((pxOffset + pagePixels) * sizeof(std::uint16_t) > mappedBytes)
            return false;

        std::uint16_t* const dstPage = mappedBase + pxOffset;
        if (srcW < geom_.width || srcH < geom_.height)
            std::fill_n(dstPage, pagePixels, std::uint16_t {0});
        blitXrgb(dstPage, geom_.stridePixels, xrgbPixels, srcW, srcH, srcStridePixels);

        if (! visible_ && ! applyAttributes())
            return false;
        if (ops_.panDisplay && ! ops_.panDisplay(ops_.ctx, 0u, ring_.panYOffset(writePage)))
            return false;
        if (ops_.waitVsync)
            (void) ops_.waitVsync(ops_.ctx);
        ring_.advance();

        if (! visible_)
        {
            if (ops_.blank && ! ops_.blank(ops_.ctx, kFbBlankUnblank))
                return false;
            visible_ = true;
        }
        return true;
    }

    // Executes full RED-02 overlay teardown: powerdown blank, disable alpha/color-key, pan (0,0).
    void restoreRed02() noexcept
    {
        if (! open_)
            return;
        if (ops_.blank)
            (void) ops_.blank(ops_.ctx, kFbBlankPowerdown);
        visible_ = false;
        alpha_ = {0, 0};
        if (ops_.setGlobalAlpha)
            (void) ops_.setGlobalAlpha(ops_.ctx, alpha_);
        colorKey_ = {0u, 0u};
        if (ops_.setColorKey)
            (void) ops_.setColorKey(ops_.ctx, colorKey_);
        pos_ = {0, 0};
        if (ops_.panDisplay)
            (void) ops_.panDisplay(ops_.ctx, 0u, 0u);
        if (ops_.waitVsync)
            (void) ops_.waitVsync(ops_.ctx);
        ring_.reset();
    }

private:
    bool applyAttributes() noexcept
    {
        if (ops_.setPosition && ! ops_.setPosition(ops_.ctx, pos_))
            return false;
        if (ops_.setColorKey && ! ops_.setColorKey(ops_.ctx, colorKey_))
            return false;
        if (ops_.setGlobalAlpha && ! ops_.setGlobalAlpha(ops_.ctx, alpha_))
            return false;
        return true;
    }

    bool open_ = false;
    bool visible_ = false;
    MxcFbPos pos_ {};
    MxcFbGblAlpha alpha_ {};
    MxcFbColorKey colorKey_ {0u, kOverlayColorKeyRgb888};
    OverlayGeometry geom_ {};
    OverlayPageRing ring_ {};
    OverlayOps ops_ {};
};
} // namespace platform::imx6::io
