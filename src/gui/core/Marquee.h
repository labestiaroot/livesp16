// Deterministic zero-allocation horizontal marquee for overflowing single-line labels (PR-B7B SCROLL NAMES).
#pragma once

#include "gui/core/Widget.h"
#include "gui/render/DrawList.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace gui::marquee
{
inline constexpr std::uint64_t kHoldMs = 800;
inline constexpr float kSpeedLpxPerSec = 32.0f;

[[nodiscard]] inline float offsetX(float textWidth, float boxWidth, std::uint64_t timeMs, bool enabled,
                                   bool reduceMotion) noexcept
{
    if (! enabled || reduceMotion || boxWidth <= 0.0f || textWidth <= boxWidth)
        return 0.0f;
    const float overflow = textWidth - boxWidth;
    if (overflow <= 0.5f)
        return 0.0f;
    const std::uint64_t scrollMs =
        std::max<std::uint64_t>(1u, static_cast<std::uint64_t>(std::llround(overflow * 1000.0f / kSpeedLpxPerSec)));
    const std::uint64_t cycleMs = kHoldMs + scrollMs + kHoldMs;
    const std::uint64_t phase = timeMs % cycleMs;
    if (phase < kHoldMs)
        return 0.0f;
    if (phase < kHoldMs + scrollMs)
        return overflow * static_cast<float>(phase - kHoldMs) / static_cast<float>(scrollMs);
    return overflow;
}

[[nodiscard]] inline std::uint64_t toTimeMs(double nowMs) noexcept
{
    return nowMs > 0.0 && std::isfinite(nowMs) ? static_cast<std::uint64_t>(nowMs) : 0u;
}

inline bool drawMarqueeText(DrawList& dl, RectF box, std::string_view text, TextStyleId style, std::uint32_t argb,
                            const TextMeasure& measure, std::uint64_t timeMs, bool enabled, bool reduceMotion,
                            Align fitAlign = Align::Left) noexcept
{
    if (text.empty())
        return false;
    const float cy = box.y + box.h * 0.5f;
    const float textW = measure ? measure(style, text) : 0.0f;
    const bool overflows = measure && box.w > 0.0f && textW > box.w;
    if (! overflows)
    {
        const float ax =
            fitAlign == Align::Centre ? box.x + box.w * 0.5f : (fitAlign == Align::Right ? box.right() : box.x);
        dl.text(ax, cy, fitAlign, style, argb, text);
        return false;
    }
    if (! enabled || reduceMotion)
    {
        dl.pushClip(box);
        dl.text(box.x, cy, Align::Left, style, argb, text);
        dl.popClip();
        return false;
    }
    const float off = offsetX(textW, box.w, timeMs, enabled, reduceMotion);
    dl.pushClip(box);
    dl.text(box.x - off, cy, Align::Left, style, argb, text);
    dl.popClip();
    return true;
}
} // namespace gui::marquee
