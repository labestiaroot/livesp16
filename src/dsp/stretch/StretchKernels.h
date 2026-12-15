// Per-sample / per-bin kernels of the time-stretch backends. Every kernel has a scalar reference (`scalar::`) and a
// vector version on base::simd (`vector::`, NEON / SSE2 / plain); the unqualified functions run the vector version.
// The two produce identical bits (tests/unit/dsp/test_stretch_kernels.cpp, also under qemu-arm): no fused
// multiply-adds, the scalar dot() sums in the vector's lane order (four lane sums, then (s0 + s2) + (s1 + s3), then
// the tail), and atan2() divides through the same division-free reciprocal on both paths (reciprocal() below; ARMv7
// NEON has no vector division).
//
// Real-time safe: no allocation, no libm, n >= 0 (a 4-wide body plus a scalar tail), any alignment.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace dsp::stretch::kernels
{
constexpr double kPiD = 3.14159265358979323846; // M_PI is not standard C++
constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

// Wraps a phase into [−π, π] (any finite input; two multiplies, no libm).
inline float princarg(float p) noexcept
{
    if (! std::isfinite(p))
        return 0.0f;
    const float k = p * (1.0f / kTwoPi);
    const float r = static_cast<float>(static_cast<int>(k + (k >= 0.0f ? 0.5f : -0.5f)));
    return p - r * kTwoPi;
}

// sin and cos of θ in [−π, π] (|error| < 4e-7): quadrant reduction + Taylor polynomials on [−π/4, π/4].
inline void sinCos(float theta, float& s, float& c) noexcept
{
    if (! std::isfinite(theta))
    {
        s = 0.0f;
        c = 1.0f;
        return;
    }
    const float qf = theta * (2.0f / kPi);
    const int q = static_cast<int>(qf + (qf >= 0.0f ? 0.5f : -0.5f));
    const float r = theta - static_cast<float>(q) * (kPi * 0.5f);
    const float r2 = r * r;
    const float sr = r * (1.0f + r2 * (-1.0f / 6.0f + r2 * (1.0f / 120.0f + r2 * (-1.0f / 5040.0f))));
    const float cr = 1.0f + r2 * (-0.5f + r2 * (1.0f / 24.0f + r2 * (-1.0f / 720.0f + r2 * (1.0f / 40320.0f))));
    switch (q & 3)
    {
        case 0: s = sr; c = cr; break;
        case 1: s = cr; c = -sr; break;
        case 2: s = -sr; c = -cr; break;
        default: s = -cr; c = sr; break;
    }
}

// 1 / x for a positive normal x, without a division: the exponent-flip estimate (magic constant) and three Newton
// steps e ← e·(2 − x·e) (relative error < 1.2e-7). The vector atan2 runs the same operations lane by lane.
constexpr std::int32_t kRecipMagic = 0x7EF311C3;
inline float reciprocal(float x) noexcept
{
    std::int32_t i;
    std::memcpy(&i, &x, sizeof i);
    i = kRecipMagic - i;
    float e;
    std::memcpy(&e, &i, sizeof e);
    e = e * (2.0f - x * e);
    e = e * (2.0f - x * e);
    e = e * (2.0f - x * e);
    return e;
}

#define APP_STRETCH_KERNELS                                                                                            \
    void mulWindow(float* dst, const float* src, const float* win, int n) noexcept;   /* dst = src · win */            \
    void addWindowed(float* acc, const float* src, const float* win, int n) noexcept; /* acc += src · win */           \
    float dot(const float* a, const float* b, int n) noexcept;                       /* Σ a·b (lane order) */         \
    /* One radix-2 stage of an in-place complex FFT (structure of arrays): for every block of 2·half points,        \
       t = x[j + half]·w[j]; x[j + half] = x[j] − t; x[j] += t. w (wr, wi) holds `half` twiddles; n = all points. */ \
    void butterflies(float* re, float* im, const float* wr, const float* wi, int half, int n) noexcept;             \
    void magSq(float* out, const float* re, const float* im, int n) noexcept;          /* re² + im² */               \
    void atan2(float* out, const float* y, const float* x, int n) noexcept; /* |error| < 1e-6 rad; (0, 0) → 0 */   \
    void rotate(float* re, float* im, const float* cr, const float* ci, int n) noexcept; /* (re, im) ·= (cr, ci) */

namespace scalar
{
APP_STRETCH_KERNELS
} // namespace scalar
namespace vector
{
APP_STRETCH_KERNELS
} // namespace vector
#undef APP_STRETCH_KERNELS

inline void mulWindow(float* d, const float* s, const float* w, int n) noexcept { vector::mulWindow(d, s, w, n); }
inline void addWindowed(float* a, const float* s, const float* w, int n) noexcept { vector::addWindowed(a, s, w, n); }
inline float dot(const float* a, const float* b, int n) noexcept { return vector::dot(a, b, n); }
inline void butterflies(float* re, float* im, const float* wr, const float* wi, int half, int n) noexcept
{
    vector::butterflies(re, im, wr, wi, half, n);
}
inline void magSq(float* o, const float* re, const float* im, int n) noexcept { vector::magSq(o, re, im, n); }
inline void atan2(float* o, const float* y, const float* x, int n) noexcept { vector::atan2(o, y, x, n); }
inline void rotate(float* re, float* im, const float* cr, const float* ci, int n) noexcept
{
    vector::rotate(re, im, cr, ci, n);
}
} // namespace dsp::stretch::kernels
