// Pure C++20 /dev/fb0 multi-buffer negotiation, double-buffered page-flipping state, and RED-02 restore helpers.
// Header-only with zero <linux/fb.h> dependency so host unit tests and armel builds include it cleanly.
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace platform::imx6::io
{
// Portable mirror of the fb_var_screeninfo + fb_fix_screeninfo geometry fields needed for page-flip decisions.
struct FbScreenConfig
{
    std::uint32_t xres = 0;
    std::uint32_t yres = 0;
    std::uint32_t xresVirtual = 0;
    std::uint32_t yresVirtual = 0;
    std::uint32_t xoffset = 0;
    std::uint32_t yoffset = 0;
    std::uint32_t bitsPerPixel = 0;
    std::uint32_t lineLength = 0;
    std::uint32_t smemLen = 0;
};

// Returns 2 when both virtual height and mapped VRAM hold two full pages without overflow; otherwise 1.
[[nodiscard]] constexpr std::uint32_t maxSupportedPages(const FbScreenConfig& cfg) noexcept
{
    if (cfg.yres == 0u || cfg.lineLength == 0u)
        return 1u;
    const std::uint64_t onePageBytes =
        static_cast<std::uint64_t>(cfg.lineLength) * static_cast<std::uint64_t>(cfg.yres);
    const std::uint64_t smem = static_cast<std::uint64_t>(cfg.smemLen);
    if (cfg.yres <= std::numeric_limits<std::uint32_t>::max() / 2u &&
        onePageBytes <= std::numeric_limits<std::uint64_t>::max() / 2u &&
        cfg.yresVirtual >= 2u * cfg.yres &&
        smem >= onePageBytes * 2u)
    {
        return 2u;
    }
    if (smem >= onePageBytes)
        return 1u;
    return 1u;
}

struct NegotiateResult
{
    int pageCount = 1;
    std::uint32_t initialYresVirtual = 0;
    std::uint32_t activeYresVirtual = 0;
    bool resizedVirtual = false;
};

struct Red02RestoreParams
{
    std::uint32_t xoffset = 0;
    std::uint32_t yoffset = 0;
    std::uint32_t restoreYresVirtual = 0;
};

[[nodiscard]] constexpr Red02RestoreParams red02RestoreParams(const NegotiateResult& neg) noexcept
{
    return {0u, 0u, neg.resizedVirtual ? neg.initialYresVirtual : 0u};
}

// Negotiates 2-page virtual height (yres_virtual = 2 * yres) when possible, re-reading var & fix geometry after
// attempting FBIOPUT_VSCREENINFO so kernel clamping or rejection (DRIFT-03-05) is handled safely.
template <typename GetVarFn, typename PutVarFn, typename GetFixFn>
[[nodiscard]] NegotiateResult negotiateMultiBuffer(GetVarFn&& getVar, PutVarFn&& putVar, GetFixFn&& getFix) noexcept
{
    NegotiateResult result;
    FbScreenConfig cfg {};
    if (! getVar(cfg))
        return result;
    (void) getFix(cfg);

    result.initialYresVirtual = cfg.yresVirtual;
    result.activeYresVirtual = cfg.yresVirtual;

    FbScreenConfig after = cfg;
    if (cfg.yres > 0u && cfg.yres <= std::numeric_limits<std::uint32_t>::max() / 2u &&
        cfg.yresVirtual < 2u * cfg.yres)
    {
        FbScreenConfig desired = cfg;
        desired.yresVirtual = 2u * cfg.yres;
        (void) putVar(desired);

        FbScreenConfig reread = cfg;
        if (getVar(reread))
        {
            (void) getFix(reread);
            after = reread;
        }
    }

    result.activeYresVirtual = after.yresVirtual;
    result.resizedVirtual = (after.yresVirtual != result.initialYresVirtual);
    result.pageCount = static_cast<int>(maxSupportedPages(after));
    return result;
}

// Overload for callers exposing a unified ReadFn(FbScreenConfig&) and PutFn(const FbScreenConfig&).
template <typename ReadFn, typename PutFn>
[[nodiscard]] NegotiateResult negotiateMultiBuffer(ReadFn&& getInfo, PutFn&& putInfo) noexcept
{
    return negotiateMultiBuffer(
        getInfo,
        putInfo,
        [](FbScreenConfig&) noexcept { return true; });
}

// Tracks front/back page index and computes pixel/y-pan offsets for 1-page or 2-page flip loops.
class FbPageFlipper
{
public:
    constexpr FbPageFlipper() noexcept = default;
    constexpr FbPageFlipper(int pageCount, std::uint32_t yres, std::uint32_t stridePixels,
                            int initialFrontPage = 0) noexcept
        : pageCount_(pageCount == 2 ? 2 : 1),
          yres_(yres),
          stridePixels_(stridePixels),
          frontPage_((pageCount_ == 2 && initialFrontPage == 1) ? 1 : 0)
    {}

    [[nodiscard]] constexpr int pageCount() const noexcept { return pageCount_; }
    [[nodiscard]] constexpr int frontPage() const noexcept { return frontPage_; }
    [[nodiscard]] constexpr int backPage() const noexcept { return pageCount_ == 2 ? (frontPage_ ^ 1) : 0; }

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

    constexpr int advanceFront() noexcept
    {
        frontPage_ = backPage();
        return frontPage_;
    }

    constexpr void fallbackToSinglePage() noexcept
    {
        pageCount_ = 1;
        frontPage_ = 0;
    }

private:
    int pageCount_ = 1;
    std::uint32_t yres_ = 0;
    std::uint32_t stridePixels_ = 0;
    int frontPage_ = 0;
};
} // namespace platform::imx6::io
