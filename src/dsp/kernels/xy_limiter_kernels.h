// XY FX's safety limiter (engine/fx/XyFx.h): a zero-latency stereo peak limiter on the wet signal, so a runaway
// effect (a resonant filter sweep, a self-oscillating feedback) cannot blow out the bus.
//
// Cost on the SP-16's Cortex-A9 (NEON, 64 frames): one peak scan plus, only while limiting, one ramped
// multiply-clamp pass — about two NEON operations a sample, no delay line, no per-sample gain recurrence, no
// logarithm. At unity under the ceiling it returns after the peak scan. Off skips the scan too.
#pragma once

#include "base/simd/F32x4.h"

#include <cmath>
#include <limits>

namespace dsp::xy_limiter
{
inline constexpr float kCeilingDb = -0.3f;          // fixed ceiling, in dBFS
inline constexpr float kCeiling = 0.96605086f;      // float(pow(10, -0.3/20))
inline constexpr double kReleaseSeconds = 0.050;    // 50 ms back to unity

inline float targetFor(float peak) noexcept
{
    if (! std::isfinite(peak))
        return 0.0f;
    return peak > kCeiling ? kCeiling / peak : 1.0f;
}

inline float releaseBlock(float g, float rel) noexcept
{
    const float next = 1.0f + (g - 1.0f) * rel;
    return next == g ? 1.0f : next;
}

namespace scalar
{
inline void applyRamp(float* l, float* r, int n, float g0, float step) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const float g = g0 + step * static_cast<float>(i);
        const float a = l[i] * g, b = r[i] * g;
        l[i] = ! std::isfinite(a) ? 0.0f : (a < -kCeiling ? -kCeiling : (a > kCeiling ? kCeiling : a));
        r[i] = ! std::isfinite(b) ? 0.0f : (b < -kCeiling ? -kCeiling : (b > kCeiling ? kCeiling : b));
    }
}
} // namespace scalar

namespace vec
{
constexpr int vectorEnd(int n) noexcept
{
    return n > 0 ? n - n % 4 : 0;
}

inline void applyRamp(float* l, float* r, int n, float g0, float step) noexcept
{
    using base::simd::F32x4;
    using base::simd::I32x4;
    const int nv = vectorEnd(n);
    const F32x4 g0v = F32x4::splat(g0), stv = F32x4::splat(step);
    const F32x4 lo = F32x4::splat(-kCeiling), hi = F32x4::splat(kCeiling);
    const F32x4 zero = F32x4::zero();
    const F32x4 maxFin = F32x4::splat(std::numeric_limits<float>::max());
    const I32x4 four = I32x4::splat(4);
    I32x4 idx = I32x4::set(0, 1, 2, 3);
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 gv = g0v + stv * toFloat(idx);
        const F32x4 av = F32x4::load(l + i) * gv;
        const F32x4 bv = F32x4::load(r + i) * gv;
        select(lessEqual(abs(av), maxFin), clamp(av, lo, hi), zero).store(l + i);
        select(lessEqual(abs(bv), maxFin), clamp(bv, lo, hi), zero).store(r + i);
        idx = idx + four;
    }
    for (int i = nv; i < n; ++i)
    {
        const float g = g0 + step * static_cast<float>(i);
        const float a = l[i] * g, b = r[i] * g;
        l[i] = ! std::isfinite(a) ? 0.0f : (a < -kCeiling ? -kCeiling : (a > kCeiling ? kCeiling : a));
        r[i] = ! std::isfinite(b) ? 0.0f : (b < -kCeiling ? -kCeiling : (b > kCeiling ? kCeiling : b));
    }
}
} // namespace vec
} // namespace dsp::xy_limiter
