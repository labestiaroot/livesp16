// Four floats, one source for every architecture (plan §6.1): NEON on ARM (armv7 + aarch64), SSE2 on x86-64, plain
// scalar elsewhere or with APP_SIMD_SCALAR. Kernels are written once as templates over this type.
//
// Masks (M32x4: a lane is all ones or all zeros) come from the comparisons and drive select(); I32x4 carries the integer
// lanes of index arithmetic (ring positions, table lookups) with truncating conversions as the reference's vcvt.
//
// "No-fuse" rule: there is no fused multiply-add. mulAdd(a, b, c) is a multiply followed by a separate add on every
// architecture (never vmla/vfma), and the build passes -ffp-contract=off, so the scalar, NEON and SSE paths of a
// kernel produce identical bits. Golden tests depend on that.
#pragma once

#include "base/Compiler.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

#if ! defined(APP_SIMD_SCALAR) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
 #include <arm_neon.h>
 #define APP_SIMD_NEON 1
#elif ! defined(APP_SIMD_SCALAR) && defined(__SSE2__)
 #include <emmintrin.h>
 #define APP_SIMD_SSE2 1
#else
 #define APP_SIMD_PLAIN 1
#endif

namespace base::simd
{
struct F32x4
{
#if APP_SIMD_NEON
    float32x4_t v;
#elif APP_SIMD_SSE2
    __m128 v;
#else
    float v[4];
#endif

    static APP_ALWAYS_INLINE F32x4 load(const float* p) noexcept
    {
#if APP_SIMD_NEON
        return {vld1q_f32(p)};
#elif APP_SIMD_SSE2
        return {_mm_loadu_ps(p)};
#else
        return {{p[0], p[1], p[2], p[3]}};
#endif
    }
    static APP_ALWAYS_INLINE F32x4 loadS16(const std::int16_t* p) noexcept
    {
#if APP_SIMD_NEON
        const int16x4_t s16 = vld1_s16(p);
        const int32x4_t s32 = vmovl_s16(s16);
        return {vmulq_f32(vcvtq_f32_s32(s32), vdupq_n_f32(1.0f / 32768.0f))};
#elif APP_SIMD_SSE2
        const __m128i s16 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p));
        const __m128i s32 = _mm_srai_epi32(_mm_unpacklo_epi16(s16, s16), 16);
        return {_mm_mul_ps(_mm_cvtepi32_ps(s32), _mm_set1_ps(1.0f / 32768.0f))};
#else
        constexpr float kScale = 1.0f / 32768.0f;
        return {{static_cast<float>(p[0]) * kScale, static_cast<float>(p[1]) * kScale,
                 static_cast<float>(p[2]) * kScale, static_cast<float>(p[3]) * kScale}};
#endif
    }
    APP_ALWAYS_INLINE void store(float* p) const noexcept
    {
#if APP_SIMD_NEON
        vst1q_f32(p, v);
#elif APP_SIMD_SSE2
        _mm_storeu_ps(p, v);
#else
        for (int i = 0; i < 4; ++i)
            p[i] = v[i];
#endif
    }
    static APP_ALWAYS_INLINE F32x4 splat(float x) noexcept
    {
#if APP_SIMD_NEON
        return {vdupq_n_f32(x)};
#elif APP_SIMD_SSE2
        return {_mm_set1_ps(x)};
#else
        return {{x, x, x, x}};
#endif
    }
    static APP_ALWAYS_INLINE F32x4 zero() noexcept { return splat(0.0f); }

    // {a, b, c, d} in lane order (a gather's assembly).
    static APP_ALWAYS_INLINE F32x4 set(float a, float b, float c, float d) noexcept
    {
#if APP_SIMD_NEON
        const float t[4] = {a, b, c, d};
        return {vld1q_f32(t)};
#elif APP_SIMD_SSE2
        return {_mm_setr_ps(a, b, c, d)};
#else
        return {{a, b, c, d}};
#endif
    }

    APP_ALWAYS_INLINE float lane(int i) const noexcept
    {
        float t[4];
        store(t);
        return t[i];
    }
};

// Four lane masks (all ones = true).
struct M32x4
{
#if APP_SIMD_NEON
    uint32x4_t v;
#elif APP_SIMD_SSE2
    __m128i v;
#else
    unsigned v[4];
#endif
};

// Four 32-bit integers.
struct I32x4
{
#if APP_SIMD_NEON
    int32x4_t v;
#elif APP_SIMD_SSE2
    __m128i v;
#else
    int v[4];
#endif

    static APP_ALWAYS_INLINE I32x4 load(const int* p) noexcept
    {
#if APP_SIMD_NEON
        return {vld1q_s32(p)};
#elif APP_SIMD_SSE2
        return {_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))};
#else
        return {{p[0], p[1], p[2], p[3]}};
#endif
    }
    APP_ALWAYS_INLINE void store(int* p) const noexcept
    {
#if APP_SIMD_NEON
        vst1q_s32(p, v);
#elif APP_SIMD_SSE2
        _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v);
#else
        for (int i = 0; i < 4; ++i)
            p[i] = v[i];
#endif
    }
    static APP_ALWAYS_INLINE I32x4 splat(int x) noexcept
    {
#if APP_SIMD_NEON
        return {vdupq_n_s32(x)};
#elif APP_SIMD_SSE2
        return {_mm_set1_epi32(x)};
#else
        return {{x, x, x, x}};
#endif
    }
    static APP_ALWAYS_INLINE I32x4 set(int a, int b, int c, int d) noexcept
    {
#if APP_SIMD_NEON
        const int t[4] = {a, b, c, d};
        return {vld1q_s32(t)};
#elif APP_SIMD_SSE2
        return {_mm_setr_epi32(a, b, c, d)};
#else
        return {{a, b, c, d}};
#endif
    }
    APP_ALWAYS_INLINE int lane(int i) const noexcept
    {
        int t[4];
        store(t);
        return t[i];
    }
};

#if APP_SIMD_NEON
 #define APP_SIMD_BIN(name, neon, sse, op)                                                                           \
     APP_ALWAYS_INLINE F32x4 name(F32x4 a, F32x4 b) noexcept { return {neon(a.v, b.v)}; }
#elif APP_SIMD_SSE2
 #define APP_SIMD_BIN(name, neon, sse, op)                                                                           \
     APP_ALWAYS_INLINE F32x4 name(F32x4 a, F32x4 b) noexcept { return {sse(a.v, b.v)}; }
#else
 #define APP_SIMD_BIN(name, neon, sse, op)                                                                           \
     APP_ALWAYS_INLINE F32x4 name(F32x4 a, F32x4 b) noexcept                                                       \
     {                                                                                                               \
         F32x4 r;                                                                                                    \
         for (int i = 0; i < 4; ++i)                                                                                 \
             r.v[i] = op(a.v[i], b.v[i]);                                                                            \
         return r;                                                                                                   \
     }
#endif

namespace detail
{
constexpr float add(float a, float b) noexcept { return a + b; }
constexpr float sub(float a, float b) noexcept { return a - b; }
constexpr float mul(float a, float b) noexcept { return a * b; }
// min/max with the SSE/NEON semantics for ordinary values (NaN handling is not relied upon anywhere).
constexpr float min(float a, float b) noexcept { return a < b ? a : b; }
constexpr float max(float a, float b) noexcept { return a > b ? a : b; }
} // namespace detail

APP_SIMD_BIN(add, vaddq_f32, _mm_add_ps, detail::add)
APP_SIMD_BIN(sub, vsubq_f32, _mm_sub_ps, detail::sub)
APP_SIMD_BIN(mul, vmulq_f32, _mm_mul_ps, detail::mul)
APP_SIMD_BIN(min, vminq_f32, _mm_min_ps, detail::min)
APP_SIMD_BIN(max, vmaxq_f32, _mm_max_ps, detail::max)
#undef APP_SIMD_BIN

APP_ALWAYS_INLINE F32x4 operator+ (F32x4 a, F32x4 b) noexcept { return add(a, b); }
APP_ALWAYS_INLINE F32x4 operator- (F32x4 a, F32x4 b) noexcept { return sub(a, b); }
APP_ALWAYS_INLINE F32x4 operator* (F32x4 a, F32x4 b) noexcept { return mul(a, b); }

// a·b + c as two rounded operations (never fused).
APP_ALWAYS_INLINE F32x4 mulAdd(F32x4 a, F32x4 b, F32x4 c) noexcept { return add(mul(a, b), c); }

APP_ALWAYS_INLINE F32x4 clamp(F32x4 x, F32x4 lo, F32x4 hi) noexcept { return min(max(x, lo), hi); }

// Sum of the four lanes, in the fixed order ((l0 + l1) + (l2 + l3)) on every architecture.
APP_ALWAYS_INLINE float horizontalSum(F32x4 a) noexcept
{
    float t[4];
    a.store(t);
    return (t[0] + t[1]) + (t[2] + t[3]);
}

// |x| per lane (the sign bit cleared: exact on every architecture).
APP_ALWAYS_INLINE F32x4 abs(F32x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vabsq_f32(a.v)};
#elif APP_SIMD_SSE2
    return {_mm_andnot_ps(_mm_set1_ps(-0.0f), a.v)};
#else
    F32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = std::fabs(a.v[i]); // clears the sign bit (−0 → +0), as vabs / andnot
    return r;
#endif
}

// The largest lane (ordinary values; exact).
APP_ALWAYS_INLINE float horizontalMax(F32x4 a) noexcept
{
    float t[4];
    a.store(t);
    const float x = t[0] > t[1] ? t[0] : t[1], y = t[2] > t[3] ? t[2] : t[3];
    return x > y ? x : y;
}

// A 4×4 transpose in registers: rows a, b, c, d become columns (a = {a0 b0 c0 d0}, …). Moves only: exact.
APP_ALWAYS_INLINE void transpose4(F32x4& a, F32x4& b, F32x4& c, F32x4& d) noexcept
{
#if APP_SIMD_NEON
    const float32x4x2_t ab = vtrnq_f32(a.v, b.v), cd = vtrnq_f32(c.v, d.v);
    a.v = vcombine_f32(vget_low_f32(ab.val[0]), vget_low_f32(cd.val[0]));
    b.v = vcombine_f32(vget_low_f32(ab.val[1]), vget_low_f32(cd.val[1]));
    c.v = vcombine_f32(vget_high_f32(ab.val[0]), vget_high_f32(cd.val[0]));
    d.v = vcombine_f32(vget_high_f32(ab.val[1]), vget_high_f32(cd.val[1]));
#elif APP_SIMD_SSE2
    _MM_TRANSPOSE4_PS(a.v, b.v, c.v, d.v);
#else
    F32x4* r[4] = {&a, &b, &c, &d};
    for (int i = 0; i < 4; ++i)
        for (int j = i + 1; j < 4; ++j)
        {
            const float t = r[i]->v[j];
            r[i]->v[j] = r[j]->v[i];
            r[j]->v[i] = t;
        }
#endif
}

// {a1 a0 a3 a2}: swap the lanes of each pair (vrev64q_f32). Moves only: exact.
APP_ALWAYS_INLINE F32x4 swapPairs(F32x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vrev64q_f32(a.v)};
#elif APP_SIMD_SSE2
    return {_mm_shuffle_ps(a.v, a.v, _MM_SHUFFLE(2, 3, 0, 1))};
#else
    return {{a.v[1], a.v[0], a.v[3], a.v[2]}};
#endif
}

// {a2 a3 a0 a1}: swap the two halves (vextq_f32(a, a, 2)). Moves only: exact.
APP_ALWAYS_INLINE F32x4 swapHalves(F32x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vextq_f32(a.v, a.v, 2)};
#elif APP_SIMD_SSE2
    return {_mm_shuffle_ps(a.v, a.v, _MM_SHUFFLE(1, 0, 3, 2))};
#else
    return {{a.v[2], a.v[3], a.v[0], a.v[1]}};
#endif
}

// a * s (vmulq_n_f32): the same rounding as a * splat(s).
APP_ALWAYS_INLINE F32x4 operator* (F32x4 a, float s) noexcept { return mul(a, F32x4::splat(s)); }

// ---- comparisons (ordinary values: NaN handling is not relied upon anywhere) ----
#if APP_SIMD_NEON
 #define APP_SIMD_CMP(name, neon, sse, op)                                                                           \
     APP_ALWAYS_INLINE M32x4 name(F32x4 a, F32x4 b) noexcept { return {neon(a.v, b.v)}; }
#elif APP_SIMD_SSE2
 #define APP_SIMD_CMP(name, neon, sse, op)                                                                           \
     APP_ALWAYS_INLINE M32x4 name(F32x4 a, F32x4 b) noexcept { return {_mm_castps_si128(sse(a.v, b.v))}; }
#else
 #define APP_SIMD_CMP(name, neon, sse, op)                                                                           \
     APP_ALWAYS_INLINE M32x4 name(F32x4 a, F32x4 b) noexcept                                                       \
     {                                                                                                               \
         M32x4 r;                                                                                                    \
         for (int i = 0; i < 4; ++i)                                                                                 \
             r.v[i] = a.v[i] op b.v[i] ? ~0u : 0u;                                                                   \
         return r;                                                                                                   \
     }
#endif
APP_SIMD_CMP(lessThan, vcltq_f32, _mm_cmplt_ps, <)
APP_SIMD_CMP(lessEqual, vcleq_f32, _mm_cmple_ps, <=)
APP_SIMD_CMP(greaterThan, vcgtq_f32, _mm_cmpgt_ps, >)
APP_SIMD_CMP(greaterEqual, vcgeq_f32, _mm_cmpge_ps, >=)
#undef APP_SIMD_CMP

// m ? a : b per lane (vbslq with a full mask).
APP_ALWAYS_INLINE F32x4 select(M32x4 m, F32x4 a, F32x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vbslq_f32(m.v, a.v, b.v)};
#elif APP_SIMD_SSE2
    const __m128 mf = _mm_castsi128_ps(m.v);
    return {_mm_or_ps(_mm_and_ps(mf, a.v), _mm_andnot_ps(mf, b.v))};
#else
    F32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = m.v[i] != 0u ? a.v[i] : b.v[i];
    return r;
#endif
}
APP_ALWAYS_INLINE I32x4 select(M32x4 m, I32x4 a, I32x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vbslq_s32(m.v, a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_or_si128(_mm_and_si128(m.v, a.v), _mm_andnot_si128(m.v, b.v))};
#else
    I32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = m.v[i] != 0u ? a.v[i] : b.v[i];
    return r;
#endif
}
APP_ALWAYS_INLINE M32x4 operator| (M32x4 a, M32x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vorrq_u32(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_or_si128(a.v, b.v)};
#else
    M32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = a.v[i] | b.v[i];
    return r;
#endif
}
APP_ALWAYS_INLINE M32x4 operator& (M32x4 a, M32x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vandq_u32(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_and_si128(a.v, b.v)};
#else
    M32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = a.v[i] & b.v[i];
    return r;
#endif
}
// True when any lane of m is set.
APP_ALWAYS_INLINE bool any(M32x4 m) noexcept
{
#if APP_SIMD_NEON
    const uint32x2_t h = vorr_u32(vget_low_u32(m.v), vget_high_u32(m.v));
    return (vget_lane_u32(h, 0) | vget_lane_u32(h, 1)) != 0u;
#elif APP_SIMD_SSE2
    return _mm_movemask_epi8(m.v) != 0;
#else
    return (m.v[0] | m.v[1] | m.v[2] | m.v[3]) != 0u;
#endif
}

// True when all lanes of m are set.
APP_ALWAYS_INLINE bool all(M32x4 m) noexcept
{
#if APP_SIMD_NEON
    const uint32x2_t h = vand_u32(vget_low_u32(m.v), vget_high_u32(m.v));
    return (vget_lane_u32(h, 0) & vget_lane_u32(h, 1)) == ~0u;
#elif APP_SIMD_SSE2
    return _mm_movemask_epi8(m.v) == 0xFFFF;
#else
    return (m.v[0] & m.v[1] & m.v[2] & m.v[3]) == ~0u;
#endif
}

// ---- integer lanes ----
APP_ALWAYS_INLINE I32x4 operator+ (I32x4 a, I32x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vaddq_s32(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_add_epi32(a.v, b.v)};
#else
    I32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = a.v[i] + b.v[i];
    return r;
#endif
}
APP_ALWAYS_INLINE I32x4 operator- (I32x4 a, I32x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vsubq_s32(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_sub_epi32(a.v, b.v)};
#else
    I32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = a.v[i] - b.v[i];
    return r;
#endif
}
APP_ALWAYS_INLINE M32x4 equal(I32x4 a, I32x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vceqq_s32(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_cmpeq_epi32(a.v, b.v)};
#else
    M32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = a.v[i] == b.v[i] ? ~0u : 0u;
    return r;
#endif
}
APP_ALWAYS_INLINE M32x4 greaterThan(I32x4 a, I32x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vcgtq_s32(a.v, b.v)};
#elif APP_SIMD_SSE2
    return {_mm_cmpgt_epi32(a.v, b.v)};
#else
    M32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = a.v[i] > b.v[i] ? ~0u : 0u;
    return r;
#endif
}
APP_ALWAYS_INLINE M32x4 lessThan(I32x4 a, I32x4 b) noexcept { return greaterThan(b, a); }
APP_ALWAYS_INLINE M32x4 greaterEqual(I32x4 a, I32x4 b) noexcept
{
#if APP_SIMD_NEON
    return {vcgeq_s32(a.v, b.v)};
#else
    return greaterThan(a, b) | equal(a, b);
#endif
}

// Truncation toward zero (vcvtq_s32_f32, cvttps2dq); in-range values only (|x| < 2^31) — the ring and table
// positions these feed always are.
APP_ALWAYS_INLINE I32x4 truncToInt(F32x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vcvtq_s32_f32(a.v)};
#elif APP_SIMD_SSE2
    return {_mm_cvttps_epi32(a.v)};
#else
    I32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = static_cast<int>(a.v[i]);
    return r;
#endif
}
APP_ALWAYS_INLINE F32x4 toFloat(I32x4 a) noexcept // exact for |x| ≤ 2^24, else round to nearest even
{
#if APP_SIMD_NEON
    return {vcvtq_f32_s32(a.v)};
#elif APP_SIMD_SSE2
    return {_mm_cvtepi32_ps(a.v)};
#else
    F32x4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = static_cast<float>(a.v[i]);
    return r;
#endif
}

// The bits of each lane, unchanged (vreinterpretq, _mm_castps_si128; memcpy on the plain backend).
APP_ALWAYS_INLINE I32x4 bitsOf(F32x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_s32_f32(a.v)};
#elif APP_SIMD_SSE2
    return {_mm_castps_si128(a.v)};
#else
    I32x4 r;
    std::memcpy(r.v, a.v, sizeof r.v);
    return r;
#endif
}
APP_ALWAYS_INLINE F32x4 fromBits(I32x4 a) noexcept
{
#if APP_SIMD_NEON
    return {vreinterpretq_f32_s32(a.v)};
#elif APP_SIMD_SSE2
    return {_mm_castsi128_ps(a.v)};
#else
    F32x4 r;
    std::memcpy(r.v, a.v, sizeof r.v);
    return r;
#endif
}

// base[idx[k]] per lane (four scalar loads: Cortex-A9 NEON has no gather either).
APP_ALWAYS_INLINE F32x4 gather(const float* base, I32x4 idx) noexcept
{
    int i[4];
    idx.store(i);
    return F32x4::set(base[i[0]], base[i[1]], base[i[2]], base[i[3]]);
}

constexpr const char* backendName() noexcept
{
#if APP_SIMD_NEON
    return "neon";
#elif APP_SIMD_SSE2
    return "sse2";
#else
    return "scalar";
#endif
}

// Vectorized peakAbs (4-wide body + scalar tail; any non-finite sample returns +Inf).
inline float peakAbs(const float* x, int n) noexcept
{
    if (x == nullptr || n <= 0)
        return 0.0f;
    auto p4 = F32x4::zero();
    M32x4 nonFinite{};
    const auto expMask = I32x4::splat(0x7F800000);
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
    {
        const auto v = F32x4::load(x + i);
#if APP_SIMD_NEON
        const uint32x4_t bits = vreinterpretq_u32_f32(v.v);
        const uint32x4_t mask = vreinterpretq_u32_s32(expMask.v);
        nonFinite = nonFinite | M32x4{vceqq_u32(vandq_u32(bits, mask), mask)};
#elif APP_SIMD_SSE2
        const __m128i bits = _mm_castps_si128(v.v);
        nonFinite = nonFinite | M32x4{_mm_cmpeq_epi32(_mm_and_si128(bits, expMask.v), expMask.v)};
#else
        const auto bits = bitsOf(v);
        for (int k = 0; k < 4; ++k)
            if ((static_cast<std::uint32_t>(bits.v[k]) & 0x7F800000u) == 0x7F800000u)
                nonFinite.v[k] = ~0u;
#endif
        p4 = max(p4, abs(v));
    }
    if (any(nonFinite))
        return std::numeric_limits<float>::infinity();
    float p = horizontalMax(p4);
    for (int i = body; i < n; ++i)
    {
        const float v = x[i];
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        if ((bits & 0x7F800000u) == 0x7F800000u)
            return std::numeric_limits<float>::infinity();
        const float a = v < 0.0f ? -v : v;
        p = a > p ? a : p;
    }
    return p;
}

[[nodiscard]] inline bool isSilentBelow(float peak, float threshold) noexcept
{
    return std::isfinite(peak) && peak < threshold;
}

// Branchless SIMD silence check: NaN / +Inf / -Inf fail `abs(v) < threshold` in IEEE-754 (ADR-DSP-LIFECYCLE §3.2).
[[nodiscard]] inline bool isBlockSilentBelow(const float* samples, int n, float threshold) noexcept
{
    if (samples == nullptr || n <= 0)
        return true;
    if (! std::isfinite(threshold) || threshold <= 0.0f) [[unlikely]]
        return false;
    const auto tv = F32x4::splat(threshold);
    auto ok = lessThan(F32x4::zero(), tv); // all-ones since threshold > 0
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        ok = ok & lessThan(abs(F32x4::load(samples + i)), tv);
    if (! all(ok))
        return false;
    for (int i = body; i < n; ++i)
    {
        const float v = samples[i];
        if (! std::isfinite(v) || (v < 0.0f ? -v : v) >= threshold)
            return false;
    }
    return true;
}

[[nodiscard]] inline bool isPairSilentBelow(const float* l, const float* r, int n, float threshold) noexcept
{
    return isBlockSilentBelow(l, n, threshold) && isBlockSilentBelow(r, n, threshold);
}
} // namespace base::simd
