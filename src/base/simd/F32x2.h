// Two floats (the L/R lanes of a stereo recursive filter), one source for every architecture, with the same no-fuse
// rule as F32x4: separate multiply and add, so the NEON, SSE2 and scalar builds give identical bits.
#pragma once

#include "base/simd/F32x4.h"

namespace base::simd
{
struct F32x2
{
#if APP_SIMD_NEON
    float32x2_t v;
#elif APP_SIMD_SSE2
    __m128 v; // lanes 0 and 1 used; 2 and 3 hold zeros
#else
    float v[2];
#endif

    static APP_ALWAYS_INLINE F32x2 set(float a, float b) noexcept
    {
#if APP_SIMD_NEON
        return {vset_lane_f32(b, vdup_n_f32(a), 1)};
#elif APP_SIMD_SSE2
        return {_mm_setr_ps(a, b, 0.0f, 0.0f)};
#else
        return {{a, b}};
#endif
    }
    static APP_ALWAYS_INLINE F32x2 load(const float* p) noexcept { return set(p[0], p[1]); }
    static APP_ALWAYS_INLINE F32x2 splat(float x) noexcept { return set(x, x); }
    APP_ALWAYS_INLINE float lo() const noexcept
    {
#if APP_SIMD_NEON
        return vget_lane_f32(v, 0);
#elif APP_SIMD_SSE2
        return _mm_cvtss_f32(v);
#else
        return v[0];
#endif
    }
    APP_ALWAYS_INLINE float hi() const noexcept
    {
#if APP_SIMD_NEON
        return vget_lane_f32(v, 1);
#elif APP_SIMD_SSE2
        return _mm_cvtss_f32(_mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1)));
#else
        return v[1];
#endif
    }
    APP_ALWAYS_INLINE void store(float* p) const noexcept
    {
        p[0] = lo();
        p[1] = hi();
    }
};

#if APP_SIMD_NEON
 #define APP_SIMD_BIN2(name, neon, sse, op)                                                                          \
     APP_ALWAYS_INLINE F32x2 name(F32x2 a, F32x2 b) noexcept { return {neon(a.v, b.v)}; }
#elif APP_SIMD_SSE2
 #define APP_SIMD_BIN2(name, neon, sse, op)                                                                          \
     APP_ALWAYS_INLINE F32x2 name(F32x2 a, F32x2 b) noexcept { return {sse(a.v, b.v)}; }
#else
 #define APP_SIMD_BIN2(name, neon, sse, op)                                                                          \
     APP_ALWAYS_INLINE F32x2 name(F32x2 a, F32x2 b) noexcept { return {{op(a.v[0], b.v[0]), op(a.v[1], b.v[1])}}; }
#endif
APP_SIMD_BIN2(add, vadd_f32, _mm_add_ps, detail::add)
APP_SIMD_BIN2(sub, vsub_f32, _mm_sub_ps, detail::sub)
APP_SIMD_BIN2(mul, vmul_f32, _mm_mul_ps, detail::mul)
APP_SIMD_BIN2(min, vmin_f32, _mm_min_ps, detail::min)
APP_SIMD_BIN2(max, vmax_f32, _mm_max_ps, detail::max)
#undef APP_SIMD_BIN2

APP_ALWAYS_INLINE F32x2 operator+ (F32x2 a, F32x2 b) noexcept { return add(a, b); }
APP_ALWAYS_INLINE F32x2 operator- (F32x2 a, F32x2 b) noexcept { return sub(a, b); }
APP_ALWAYS_INLINE F32x2 operator* (F32x2 a, F32x2 b) noexcept { return mul(a, b); }
APP_ALWAYS_INLINE F32x2 operator* (F32x2 a, float s) noexcept { return mul(a, F32x2::splat(s)); }
} // namespace base::simd
