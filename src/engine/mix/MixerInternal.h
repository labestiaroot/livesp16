#pragma once

#include "engine/mix/Mixer.h"

#include "base/simd/F32x4.h"
#include "dsp/BlockOps.h"
#include "dsp/GainLaw.h"

#include <cstring>
#include <limits>

namespace engine::mix::detail
{
inline constexpr int kN = kBlockFrames;

inline int roundIndex(float v) noexcept
{
    if (! (v == v)) // NaN
        return 0;
    return static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f);
}

inline int clampi(int v, int lo, int hi) noexcept
{
    return v < lo ? lo : (v > hi ? hi : v);
}

// Linear balance (track_mix.pan_gains, F097): 0 dB in the centre, no cross-feed.
inline void panGains(int p, float& l, float& r) noexcept
{
    l = r = 1.0f;
    if (p < 0)
        r = static_cast<float>(p + 64) * 0.015625f;
    else if (p > 0)
        l = static_cast<float>(64 - p) * 0.015625f;
}

inline float faderGain(int index) noexcept
{
    return dsp::GainLaw::masterGain(index);
}
inline float sendGain(int index) noexcept
{
    return dsp::GainLaw::sendGain(index);
} // 127 → 1.0, 100 → 0.5

inline StripParams sanitise(StripParams p) noexcept
{
    p.volume = static_cast<std::uint8_t>(p.volume > 127 ? 127 : p.volume);
    p.send = static_cast<std::uint8_t>(p.send > 127 ? 127 : p.send);
    p.sendB = static_cast<std::uint8_t>(p.sendB > 127 ? 127 : p.sendB);
    p.pan = static_cast<std::int8_t>(clampi(p.pan, -64, 64));
    p.sendChannel = static_cast<std::uint8_t>(p.sendChannel > 1 ? 1 : p.sendChannel);
    return p;
}

inline RackBusParams sanitiseRack(RackBusParams p) noexcept
{
    p.volume = static_cast<std::uint8_t>(p.volume > 127 ? 127 : p.volume);
    p.send = static_cast<std::uint8_t>(p.send > 127 ? 127 : p.send);
    p.sendB = static_cast<std::uint8_t>(p.sendB > 127 ? 127 : p.sendB);
    p.pan = static_cast<std::int8_t>(clampi(p.pan, -64, 64));
    return p;
}

inline void sanitizeChannel(float* x, int n) noexcept
{
    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
    {
        const F32x4 v = F32x4::load(x + i);
        const F32x4 a = abs(v);
        const M32x4 ok = greaterEqual(a, lo) & lessEqual(a, hi);
        select(ok, v, zero).store(x + i);
    }
    for (int i = body; i < n; ++i)
    {
        const float v = x[i];
        const float a = v < 0.0f ? -v : v;
        x[i] = (a >= base::kDenormalThreshold && a <= std::numeric_limits<float>::max()) ? v : 0.0f;
    }
}

inline void sanitizeBlock(float* l, float* r, int n) noexcept
{
    sanitizeChannel(l, n);
    sanitizeChannel(r, n);
}

// dst = src × ramp (in place when dst == src); skips the multiply when the ramp is idle at exactly 1.
inline void applyGain(GainRamp& g, float* gainBuf, float* dstL, float* dstR, const float* srcL,
                      const float* srcR) noexcept
{
    if (g.idle())
    {
        const float v = g.current();
        if (v == 1.0f)
        {
            if (dstL != srcL)
            {
                std::memcpy(dstL, srcL, sizeof(float) * kN);
                std::memcpy(dstR, srcR, sizeof(float) * kN);
            }
            return;
        }
        dsp::scale(dstL, srcL, v, kN);
        dsp::scale(dstR, srcR, v, kN);
        return;
    }
    g.fill(gainBuf, kN);
    if (dstL != srcL)
    {
        std::memcpy(dstL, srcL, sizeof(float) * kN);
        std::memcpy(dstR, srcR, sizeof(float) * kN);
    }
    dsp::multiply(dstL, gainBuf, kN);
    dsp::multiply(dstR, gainBuf, kN);
}

inline void storeMeter(MeterBlock& m, int index, const kernels::StereoMeter& v) noexcept
{
    m.peak[index][0] = v.peakL;
    m.peak[index][1] = v.peakR;
    m.sumSq[index][0] = v.sumL;
    m.sumSq[index][1] = v.sumR;
    if (v.peakL >= 1.0f || v.peakR >= 1.0f)
        m.clip |= 1u << index;
}

inline void computeSendBTap(const StereoBlock& src, StereoBlock& dst, const float* muteGain, bool rampPan,
                            const float* panLGain, const float* panRGain, float constPanL, float constPanR,
                            GainRamp& sendBRamp, bool postFader = false, const float* faderGain = nullptr,
                            float constFader = 1.0f) noexcept
{
    alignas(16) float sbGain[kN];
    const bool sbRamp = ! sendBRamp.idle();
    if (sbRamp)
        sendBRamp.fill(sbGain, kN);
    const float sbConst = sendBRamp.current();

    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    const F32x4 cpl = F32x4::splat(constPanL);
    const F32x4 cpr = F32x4::splat(constPanR);
    const F32x4 csb = F32x4::splat(sbConst);
    const F32x4 cf = F32x4::splat(constFader);

    for (int i = 0; i < kN; i += 4)
    {
        F32x4 xl = F32x4::load(src.l + i);
        F32x4 xr = F32x4::load(src.r + i);
        const F32x4 al = abs(xl);
        const F32x4 ar = abs(xr);
        const M32x4 okl = (greaterEqual(al, lo) & lessEqual(al, hi)) | lessEqual(al, zero);
        const M32x4 okr = (greaterEqual(ar, lo) & lessEqual(ar, hi)) | lessEqual(ar, zero);
        xl = select(okl, xl, zero) * (rampPan ? F32x4::load(panLGain + i) : cpl);
        xr = select(okr, xr, zero) * (rampPan ? F32x4::load(panRGain + i) : cpr);
        if (muteGain != nullptr)
        {
            const F32x4 mg = F32x4::load(muteGain + i);
            xl = xl * mg;
            xr = xr * mg;
        }
        if (postFader)
        {
            const F32x4 gf = faderGain != nullptr ? F32x4::load(faderGain + i) : cf;
            xl = xl * gf;
            xr = xr * gf;
        }
        const F32x4 gs = sbRamp ? F32x4::load(sbGain + i) : csb;
        (xl * gs).store(dst.l + i);
        (xr * gs).store(dst.r + i);
    }
}
} // namespace engine::mix::detail
