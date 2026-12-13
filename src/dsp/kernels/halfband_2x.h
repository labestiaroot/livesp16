// Shared 2x polyphase half-band FIR (Saturator 2x oversampling, Distortion 2x clip).
// Hamming-windowed 15-tap causal half-band even-phase taps (K=4, h[0] != 0, sum = 0.5).
// Operation for operation equal to the Saturator's local filter (PR-E1D-2 extraction):
//   up:   even[i] = sum_j buf[i + kLatency - j] * kUp[j] (separate mul + add, never fused),
//         odd[i]  = buf[i + kLatency - 3] (3-sample group-delay match)
//   down: dst[i]  = sum_j evenBuf[i + kLatency - j] * kEven[j] + oddBuf[i + kLatency - 4] * 0.5f
// Vector (<true>) and scalar (<false>) run the same float operations in the same order
// (products rounded before the sums, never fused: APP_FX_NOFUSE), so both are bit-equal
// on normal inputs (NEON flushes denormals; so does the app on its audio thread, FTZ).
// Header-only, real-time safe: no allocation, no libm, no state; history lives in the caller
// (kLatency previous samples prepended to each n-sample block, n % 4 == 0 on the Vec path).
#pragma once

#include "base/simd/F32x4.h"
#include "dsp/Numerics.h"

namespace dsp::halfband
{
inline constexpr int kEvenTaps = 8;
inline constexpr int kLatency = 7; // kEvenTaps - 1 previous input samples

inline constexpr float kEven[kEvenTaps] = {
    -0.003665183f, 0.016240086f, -0.068669000f, 0.306094097f,
    0.306094097f,  -0.068669000f, 0.016240086f, -0.003665183f};

// kUp[j] = 2.0f * kEven[j] (scaling by 2 is exact, so the decimal doubles round identically).
inline constexpr float kUp[kEvenTaps] = {
    -0.007330366f, 0.032480172f, -0.137338000f, 0.612188194f,
    0.612188194f,  -0.137338000f, 0.032480172f, -0.007330366f};

// Upsample one channel: buf[0 .. kLatency + n) (history + new input) -> even[n], odd[n].
template <bool Vec> inline void upsample(const float* buf, float* even, float* odd, int n) noexcept
{
    APP_FX_NOFUSE
    if constexpr (Vec)
    {
        using base::simd::F32x4;
        for (int i = 0; i < n; i += 4)
        {
            F32x4 acc = F32x4::zero();
            for (int j = 0; j < kEvenTaps; ++j)
                acc = mulAdd(F32x4::load(buf + i + kLatency - j), F32x4::splat(kUp[j]), acc);
            acc.store(even + i);
            F32x4::load(buf + i + kLatency - 3).store(odd + i);
        }
    }
    else
    {
        for (int i = 0; i < n; ++i)
        {
            float acc = 0.0f;
            for (int j = 0; j < kEvenTaps; ++j)
                acc = acc + buf[i + kLatency - j] * kUp[j];
            even[i] = acc;
            odd[i] = buf[i + kLatency - 3];
        }
    }
}

// Downsample one channel: evenBuf/oddBuf[0 .. kLatency + n) (history + shaped phases) -> dst[n].
template <bool Vec>
inline void downsample(const float* evenBuf, const float* oddBuf, float* dst, int n) noexcept
{
    APP_FX_NOFUSE
    if constexpr (Vec)
    {
        using base::simd::F32x4;
        const F32x4 half = F32x4::splat(0.5f);
        for (int i = 0; i < n; i += 4)
        {
            F32x4 acc = F32x4::zero();
            for (int j = 0; j < kEvenTaps; ++j)
                acc = mulAdd(F32x4::load(evenBuf + i + kLatency - j), F32x4::splat(kEven[j]), acc);
            const F32x4 oddTerm = F32x4::load(oddBuf + i + kLatency - 4) * half;
            (acc + oddTerm).store(dst + i);
        }
    }
    else
    {
        for (int i = 0; i < n; ++i)
        {
            float acc = 0.0f;
            for (int j = 0; j < kEvenTaps; ++j)
                acc = acc + evenBuf[i + kLatency - j] * kEven[j];
            dst[i] = acc + oddBuf[i + kLatency - 4] * 0.5f;
        }
    }
}
} // namespace dsp::halfband
