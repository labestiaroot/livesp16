#pragma once

#include "engine/voice/GlobalVoicePool.h"

#include "base/simd/F32x4.h"

#include <limits>

namespace engine::voice::detail
{
inline void sanitizeChannel(float* x) noexcept
{
    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    for (int f = 0; f < kBlockFrames; f += 4)
    {
        const F32x4 v = F32x4::load(x + f);
        const F32x4 a = abs(v);
        const M32x4 ok = greaterEqual(a, lo) & lessEqual(a, hi);
        select(ok, v, zero).store(x + f);
    }
}

inline float sanitizeAndPeak(float* l, float* r) noexcept
{
    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    F32x4 p = zero;
    for (int f = 0; f < kBlockFrames; f += 4)
    {
        const F32x4 vl = F32x4::load(l + f);
        const F32x4 vr = F32x4::load(r + f);
        const F32x4 al = abs(vl);
        const F32x4 ar = abs(vr);
        const M32x4 okL = greaterEqual(al, lo) & lessEqual(al, hi);
        const M32x4 okR = greaterEqual(ar, lo) & lessEqual(ar, hi);
        const F32x4 sl = select(okL, vl, zero);
        const F32x4 sr = select(okR, vr, zero);
        sl.store(l + f);
        sr.store(r + f);
        p = max(p, max(abs(sl), abs(sr)));
    }
    return base::simd::horizontalMax(p);
}
} // namespace engine::voice::detail
