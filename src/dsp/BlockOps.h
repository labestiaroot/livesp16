// Block operations of the engine frame (ported from v1 engine/dsp/simd/Kernels, now one source over base::simd::F32x4
// for every architecture): the 4-wide body plus a scalar tail, any n ≥ 0, unaligned pointers allowed. Each output
// sample is the same single rounded operation as v1's scalar reference (no fused multiply-add), so the results are
// bit-identical on NEON, SSE2 and plain scalar builds. Only the meter sums differ from a sequential sum: they add in
// four partial sums (fixed order). Real-time safe.
#pragma once

#include "base/simd/F32x4.h"
#include "dsp/Vec.h"

#include <cmath>
#include <cstdint>

namespace dsp
{
// Canonical 5-state DSP lifecycle (ADR-DSP-LIFECYCLE §2).
enum class DspLifecycleState : std::uint8_t
{
    Off = 0,
    Sleeping,
    Active,
    Draining,
    MutedBypassed
};

// Domain-calibrated, NaN/Inf-safe silence predicates (ADR-DSP-LIFECYCLE §3.2):
// NaN / +Inf / -Inf are NEVER silent (delegates to branchless SIMD per-lane check in base::simd).
[[nodiscard]] inline bool isSilentBelow(float peakAbs, float threshold) noexcept
{
    return base::simd::isSilentBelow(peakAbs, threshold);
}

[[nodiscard]] inline bool isBlockSilentBelow(const float* samples, int n, float threshold) noexcept
{
    return base::simd::isBlockSilentBelow(samples, n, threshold);
}

[[nodiscard]] inline bool isPairSilentBelow(const float* l, const float* r, int n, float threshold) noexcept
{
    return base::simd::isPairSilentBelow(l, r, n, threshold);
}

[[nodiscard]] inline bool isSilentBelow(const float* l, const float* r, int n, float threshold) noexcept
{
    return base::simd::isPairSilentBelow(l, r, n, threshold);
}
struct PeakSum
{
    float peak = 0.0f;       // max |x|
    float sumSquares = 0.0f; // Σ x² (four partial sums, then ((s0 + s1) + (s2 + s3)), then the tail)
};

inline PeakSum peakSum(const float* x, int n) noexcept
{
    using base::simd::F32x4;
    F32x4 p = F32x4::zero(), s = F32x4::zero();
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
    {
        const auto v = F32x4::load(x + i);
        p = max(p, abs(v));
        s = s + v * v;
    }
    PeakSum r {horizontalMax(p), horizontalSum(s)};
    for (int i = body; i < n; ++i)
    {
        const float a = x[i] < 0.0f ? -x[i] : x[i];
        r.peak = a > r.peak ? a : r.peak;
        r.sumSquares += x[i] * x[i];
    }
    return r;
}

inline float peakAbs(const float* x, int n) noexcept
{
    // Single canonical peakAbs: dsp::vec::peakAbs is the SIMD+tail source of truth (F32x4 body, scalar tail;
    // normal/subnormal/NaN handling identical by construction under FPSCR.FZ | FPSCR.DN). peakSum stays here: it
    // accumulates the meter sum alongside the peak in one pass.
    return vec::peakAbs(x, n);
}

// dst += src
inline void add(float* dst, const float* src, int n) noexcept
{
    using base::simd::F32x4;
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        (F32x4::load(dst + i) + F32x4::load(src + i)).store(dst + i);
    for (int i = body; i < n; ++i)
        dst[i] += src[i];
}

// dst = src × g
inline void scale(float* dst, const float* src, float g, int n) noexcept
{
    using base::simd::F32x4;
    const auto gv = F32x4::splat(g);
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        (F32x4::load(src + i) * gv).store(dst + i);
    for (int i = body; i < n; ++i)
        dst[i] = src[i] * g;
}

// dst += src × g[i]
inline void mulAdd(float* dst, const float* src, const float* g, int n) noexcept
{
    using base::simd::F32x4;
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        mulAdd(F32x4::load(src + i), F32x4::load(g + i), F32x4::load(dst + i)).store(dst + i);
    for (int i = body; i < n; ++i)
        dst[i] += src[i] * g[i];
}

// dst ×= g[i]
inline void multiply(float* dst, const float* g, int n) noexcept
{
    using base::simd::F32x4;
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        (F32x4::load(dst + i) * F32x4::load(g + i)).store(dst + i);
    for (int i = body; i < n; ++i)
        dst[i] *= g[i];
}
// dst += (l + r) × 0.5 (mono fold; × 0.5 is exact)
inline void addMono(float* dst, const float* l, const float* r, int n) noexcept
{
    using base::simd::F32x4;
    const auto half = F32x4::splat(0.5f);
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        (F32x4::load(dst + i) + (F32x4::load(l + i) + F32x4::load(r + i)) * half).store(dst + i);
    for (int i = body; i < n; ++i)
        dst[i] = dst[i] + (l[i] + r[i]) * 0.5f;
}

// dst += ((l + r) × 0.5) × g[i]
inline void addMonoGain(float* dst, const float* l, const float* r, const float* g, int n) noexcept
{
    using base::simd::F32x4;
    const auto half = F32x4::splat(0.5f);
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        (F32x4::load(dst + i) + ((F32x4::load(l + i) + F32x4::load(r + i)) * half) * F32x4::load(g + i))
            .store(dst + i);
    for (int i = body; i < n; ++i)
        dst[i] = dst[i] + ((l[i] + r[i]) * 0.5f) * g[i];
}

// dst = src × g[i]
inline void copyGain(float* dst, const float* src, const float* g, int n) noexcept
{
    using base::simd::F32x4;
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        (F32x4::load(src + i) * F32x4::load(g + i)).store(dst + i);
    for (int i = body; i < n; ++i)
        dst[i] = src[i] * g[i];
}
} // namespace dsp
