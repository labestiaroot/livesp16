#include "dsp/stretch/StretchKernels.h"

#include "base/simd/F32x4.h"

#include <cmath>

namespace dsp::stretch::kernels
{
namespace
{
// atan(a) = a·P(a²) on [0, 1], least-squares fit on Chebyshev nodes (|error| < 5e-8 before float rounding).
constexpr float kA0 = 0.9999994367748251f, kA1 = -0.3333010635261202f, kA2 = 0.1994850483461732f,
                kA3 = -0.13915779661182806f, kA4 = 0.09656194575621337f, kA5 = -0.05606228148502346f,
                kA6 = 0.02194595844354606f, kA7 = -0.0040731207350607045f;
constexpr float kTiny = 1.0e-30f;

inline float atanPoly(float a) noexcept
{
    const float s = a * a;
    float t = kA7;
    t = kA6 + s * t;
    t = kA5 + s * t;
    t = kA4 + s * t;
    t = kA3 + s * t;
    t = kA2 + s * t;
    t = kA1 + s * t;
    t = kA0 + s * t;
    return a * t;
}
} // namespace

namespace scalar
{
void mulWindow(float* dst, const float* src, const float* win, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        dst[i] = src[i] * win[i];
}

void addWindowed(float* acc, const float* src, const float* win, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        acc[i] += src[i] * win[i];
}

float dot(const float* a, const float* b, int n) noexcept
{
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        s0 += a[i] * b[i];
        s1 += a[i + 1] * b[i + 1];
        s2 += a[i + 2] * b[i + 2];
        s3 += a[i + 3] * b[i + 3];
    }
    float s = (s0 + s2) + (s1 + s3);
    for (; i < n; ++i)
        s += a[i] * b[i];
    return s;
}

void butterflies(float* re, float* im, const float* wr, const float* wi, int half, int n) noexcept
{
    for (int b = 0; b < n; b += 2 * half)
    {
        float* ar = re + b;
        float* ai = im + b;
        float* br = ar + half;
        float* bi = ai + half;
        for (int j = 0; j < half; ++j)
        {
            const float tr = br[j] * wr[j] - bi[j] * wi[j];
            const float ti = br[j] * wi[j] + bi[j] * wr[j];
            br[j] = ar[j] - tr;
            bi[j] = ai[j] - ti;
            ar[j] = ar[j] + tr;
            ai[j] = ai[j] + ti;
        }
    }
}

void magSq(float* out, const float* re, const float* im, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        out[i] = re[i] * re[i] + im[i] * im[i];
}

void atan2(float* out, const float* y, const float* x, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const float ax = std::fabs(x[i]), ay = std::fabs(y[i]); // sign bit cleared (−0 → +0), as the vector abs
        const float big = ax > ay ? ax : ay;
        const float mx = big > kTiny ? big : kTiny;
        const float mn = ay < ax ? ay : ax;
        const float a = mn * reciprocal(mx);
        float r = atanPoly(a);
        r = ay > ax ? kPi * 0.5f - r : r;
        r = x[i] < 0.0f ? kPi - r : r;
        out[i] = y[i] < 0.0f ? r * -1.0f : r;
    }
}

void rotate(float* re, float* im, const float* cr, const float* ci, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const float r = re[i] * cr[i] - im[i] * ci[i];
        const float m = re[i] * ci[i] + im[i] * cr[i];
        re[i] = r;
        im[i] = m;
    }
}
} // namespace scalar

namespace vector
{
using base::simd::F32x4;
using base::simd::I32x4;

void mulWindow(float* dst, const float* src, const float* win, int n) noexcept
{
    int i = 0;
    for (; i + 4 <= n; i += 4)
        (F32x4::load(src + i) * F32x4::load(win + i)).store(dst + i);
    scalar::mulWindow(dst + i, src + i, win + i, n - i);
}

void addWindowed(float* acc, const float* src, const float* win, int n) noexcept
{
    int i = 0;
    for (; i + 4 <= n; i += 4)
        (F32x4::load(acc + i) + F32x4::load(src + i) * F32x4::load(win + i)).store(acc + i);
    scalar::addWindowed(acc + i, src + i, win + i, n - i);
}

float dot(const float* a, const float* b, int n) noexcept
{
    F32x4 acc = F32x4::zero();
    int i = 0;
    for (; i + 4 <= n; i += 4)
        acc = acc + F32x4::load(a + i) * F32x4::load(b + i);
    float t[4];
    acc.store(t);
    float s = (t[0] + t[2]) + (t[1] + t[3]);
    for (; i < n; ++i)
        s += a[i] * b[i];
    return s;
}

void butterflies(float* re, float* im, const float* wr, const float* wi, int half, int n) noexcept
{
    if ((half & 3) != 0)
    {
        scalar::butterflies(re, im, wr, wi, half, n);
        return;
    }
    for (int b = 0; b < n; b += 2 * half)
    {
        float* ar = re + b;
        float* ai = im + b;
        float* br = ar + half;
        float* bi = ai + half;
        for (int j = 0; j < half; j += 4)
        {
            const F32x4 xr = F32x4::load(br + j), xi = F32x4::load(bi + j);
            const F32x4 cr = F32x4::load(wr + j), ci = F32x4::load(wi + j);
            const F32x4 tr = xr * cr - xi * ci;
            const F32x4 ti = xr * ci + xi * cr;
            const F32x4 yr = F32x4::load(ar + j), yi = F32x4::load(ai + j);
            (yr - tr).store(br + j);
            (yi - ti).store(bi + j);
            (yr + tr).store(ar + j);
            (yi + ti).store(ai + j);
        }
    }
}

void magSq(float* out, const float* re, const float* im, int n) noexcept
{
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const F32x4 r = F32x4::load(re + i), m = F32x4::load(im + i);
        (r * r + m * m).store(out + i);
    }
    scalar::magSq(out + i, re + i, im + i, n - i);
}

void atan2(float* out, const float* y, const float* x, int n) noexcept
{
    namespace s = base::simd;
    const F32x4 halfPi = F32x4::splat(kPi * 0.5f), pi = F32x4::splat(kPi), tiny = F32x4::splat(kTiny);
    const F32x4 zero = F32x4::zero(), two = F32x4::splat(2.0f);
    const I32x4 magic = I32x4::splat(kRecipMagic);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const F32x4 vx = F32x4::load(x + i), vy = F32x4::load(y + i);
        const F32x4 ax = s::abs(vx), ay = s::abs(vy);
        const F32x4 mx = s::max(s::max(ax, ay), tiny);
        const F32x4 mn = s::min(ax, ay);
        F32x4 e = s::fromBits(magic - s::bitsOf(mx));
        e = e * (two - mx * e);
        e = e * (two - mx * e);
        e = e * (two - mx * e);
        const F32x4 a = mn * e;
        const F32x4 q = a * a;
        F32x4 t = F32x4::splat(kA7);
        t = F32x4::splat(kA6) + q * t;
        t = F32x4::splat(kA5) + q * t;
        t = F32x4::splat(kA4) + q * t;
        t = F32x4::splat(kA3) + q * t;
        t = F32x4::splat(kA2) + q * t;
        t = F32x4::splat(kA1) + q * t;
        t = F32x4::splat(kA0) + q * t;
        F32x4 r = a * t;
        r = s::select(s::greaterThan(ay, ax), halfPi - r, r);
        r = s::select(s::lessThan(vx, zero), pi - r, r);
        r = s::select(s::lessThan(vy, zero), r * -1.0f, r);
        r.store(out + i);
    }
    scalar::atan2(out + i, y + i, x + i, n - i);
}

void rotate(float* re, float* im, const float* cr, const float* ci, int n) noexcept
{
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const F32x4 r = F32x4::load(re + i), m = F32x4::load(im + i);
        const F32x4 c = F32x4::load(cr + i), s = F32x4::load(ci + i);
        (r * c - m * s).store(re + i);
        (r * s + m * c).store(im + i);
    }
    scalar::rotate(re + i, im + i, cr + i, ci + i, n - i);
}
} // namespace vector
} // namespace dsp::stretch::kernels
