// The unit's screen arithmetic (pure; host-tested): the soft surface's XRGB8888 → RGB565 row conversion and the
// backlight's raw value for a level.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#if !defined(APP_SIMD_SCALAR) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
#include <arm_neon.h>
#define SCREENMATH_NEON 1
#else
#define SCREENMATH_NEON 0
#endif

namespace platform::imx6::io
{
inline void toRgb565Scalar(const std::uint32_t* from, std::uint16_t* to, int pixels) noexcept
{
    for (int i = 0; i < pixels; ++i)
    {
        const std::uint32_t p = from[i];
        to[i] = static_cast<std::uint16_t>(((p >> 8) & 0xf800u) | ((p >> 5) & 0x07e0u) | ((p >> 3) & 0x001fu));
    }
}

inline void toRgb565(const std::uint32_t* from, std::uint16_t* to, int pixels) noexcept
{
    if (pixels <= 0)
        return;
    int i = 0;
#if SCREENMATH_NEON
    const auto* const bytes = static_cast<const std::uint8_t*>(static_cast<const void*>(from));
    for (; i <= pixels - 16; i += 16) // lint-ok: NEON 16-pixel chunk
    {
        const uint8x16x4_t px = vld4q_u8(bytes + static_cast<std::size_t>(i) * 4u);
        const uint16x8_t rLo = vshll_n_u8(vget_low_u8(px.val[2]), 8);
        const uint16x8_t rgLo = vsriq_n_u16(rLo, vshll_n_u8(vget_low_u8(px.val[1]), 8), 5);
        const uint16x8_t rgbLo = vsriq_n_u16(rgLo, vshll_n_u8(vget_low_u8(px.val[0]), 8), 11);

        const uint16x8_t rHi = vshll_n_u8(vget_high_u8(px.val[2]), 8);
        const uint16x8_t rgHi = vsriq_n_u16(rHi, vshll_n_u8(vget_high_u8(px.val[1]), 8), 5);
        const uint16x8_t rgbHi = vsriq_n_u16(rgHi, vshll_n_u8(vget_high_u8(px.val[0]), 8), 11);

        vst1q_u16(to + i, rgbLo);
        vst1q_u16(to + i + 8, rgbHi);
    }
#endif
    if (i < pixels)
        toRgb565Scalar(from + i, to + i, pixels - i);
}

// The raw value for a level (0…1) on a device whose maximum is `max`: rounded, and ≥ 1 for any level above 0 so a
// dimmed screen never turns black.
inline int backlightValue(float level01, int max) noexcept
{
    if (max <= 0 || ! std::isfinite(level01))
        return 0;
    const float l = std::clamp(level01, 0.0f, 1.0f);
    if (l <= 0.0f)
        return 0;
    return std::clamp(static_cast<int>(std::lround(l * static_cast<float>(max))), 1, max);
}
} // namespace platform::imx6::io
