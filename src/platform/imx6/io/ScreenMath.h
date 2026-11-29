// The unit's screen arithmetic (pure; host-tested): the soft surface's XRGB8888 → RGB565 row conversion and the
// backlight's raw value for a level.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace platform::imx6::io
{
inline void toRgb565(const std::uint32_t* from, std::uint16_t* to, int pixels) noexcept
{
    for (int i = 0; i < pixels; ++i)
    {
        const std::uint32_t p = from[i];
        to[i] = static_cast<std::uint16_t>(((p >> 8) & 0xf800u) | ((p >> 5) & 0x07e0u) | ((p >> 3) & 0x001fu));
    }
}

// The raw value for a level (0…1) on a device whose maximum is `max`: rounded, and ≥ 1 for any level above 0 so a
// dimmed screen never turns black.
inline int backlightValue(float level01, int max) noexcept
{
    if (max <= 0)
        return 0;
    const float l = std::clamp(level01, 0.0f, 1.0f);
    if (l <= 0.0f)
        return 0;
    return std::clamp(static_cast<int>(std::lround(l * static_cast<float>(max))), 1, max);
}
} // namespace platform::imx6::io
