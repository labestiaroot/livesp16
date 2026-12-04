#include "engine/mix/StripKernels.h"

#include "base/Limits.h"
#include "base/simd/F32x4.h"

#include <limits>

namespace engine::mix::kernels
{
namespace
{
using base::simd::F32x4;
using base::simd::M32x4;

APP_ALWAYS_INLINE F32x4 sanitizeVec(F32x4 v, F32x4 lo, F32x4 hi, F32x4 zero) noexcept
{
    const F32x4 a = abs(v);
    const M32x4 ok = (greaterEqual(a, lo) & lessEqual(a, hi)) | lessEqual(a, zero);
    return select(ok, v, zero);
}

struct MeterAcc
{
    F32x4 pl = F32x4::zero(), pr = F32x4::zero(), sl = F32x4::zero(), sr = F32x4::zero();
    void add(F32x4 xl, F32x4 xr) noexcept
    {
        pl = max(pl, abs(xl));
        pr = max(pr, abs(xr));
        sl = sl + xl * xl;
        sr = sr + xr * xr;
    }
    StereoMeter result() const noexcept
    {
        return {horizontalMax(pl), horizontalMax(pr), horizontalSum(sl), horizontalSum(sr)};
    }
};

template <bool kRamp, bool kMute, bool kSend, bool kMain> StereoMeter stripT(const StripArgs& a, int n) noexcept
{
    MeterAcc m;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    F32x4 cpl {}, cpr {}, cs {}, cf {};
    if constexpr (! kRamp)
    {
        cpl = F32x4::splat(a.gains[PanL]);
        cpr = F32x4::splat(a.gains[PanR]);
        cs = F32x4::splat(a.gains[Send]);
        cf = F32x4::splat(a.gains[Fader]);
    }
    for (int i = 0; i < n; i += 4)
    {
        F32x4 pl = cpl, pr = cpr, gs = cs, gf = cf;
        if constexpr (kRamp)
        {
            pl = F32x4::load(a.gains + PanL * n + i);
            pr = F32x4::load(a.gains + PanR * n + i);
            gs = F32x4::load(a.gains + Send * n + i);
            gf = F32x4::load(a.gains + Fader * n + i);
        }
        F32x4 xl = sanitizeVec(F32x4::load(a.l + i), lo, hi, zero) * pl;
        F32x4 xr = sanitizeVec(F32x4::load(a.r + i), lo, hi, zero) * pr;
        if constexpr (kMute)
        {
            const auto mg = F32x4::load(a.mute + i);
            xl = xl * mg;
            xr = xr * mg;
        }
        if constexpr (kSend)
        {
            (F32x4::load(a.sendL + i) + xl * gs).store(a.sendL + i);
            (F32x4::load(a.sendR + i) + xr * gs).store(a.sendR + i);
        }
        xl = xl * gf;
        xr = xr * gf;
        xl.store(a.l + i);
        xr.store(a.r + i);
        if constexpr (kMain)
        {
            (F32x4::load(a.mainL + i) + xl).store(a.mainL + i);
            (F32x4::load(a.mainR + i) + xr).store(a.mainR + i);
        }
        m.add(xl, xr);
    }
    return m.result();
}

template <bool kMain> StereoMeter stripMain(const StripArgs& a, int n) noexcept
{
    const bool send = a.sendL != nullptr;
    const bool mute = a.mute != nullptr;
    if (a.rampGains)
    {
        if (mute)
            return send ? stripT<true, true, true, kMain>(a, n) : stripT<true, true, false, kMain>(a, n);
        return send ? stripT<true, false, true, kMain>(a, n) : stripT<true, false, false, kMain>(a, n);
    }
    if (mute)
        return send ? stripT<false, true, true, kMain>(a, n) : stripT<false, true, false, kMain>(a, n);
    return send ? stripT<false, false, true, kMain>(a, n) : stripT<false, false, false, kMain>(a, n);
}
} // namespace

StereoMeter strip(const StripArgs& a, int n) noexcept
{
    return a.mainL != nullptr ? stripMain<true>(a, n) : stripMain<false>(a, n);
}

StereoMeter unity(const float* l, const float* r, float* mainL, float* mainR, int n) noexcept
{
    MeterAcc m;
    for (int i = 0; i < n; i += 4)
    {
        const auto xl = F32x4::load(l + i), xr = F32x4::load(r + i);
        (F32x4::load(mainL + i) + xl).store(mainL + i);
        (F32x4::load(mainR + i) + xr).store(mainR + i);
        m.add(xl, xr);
    }
    return m.result();
}

void rampFill(const Ramp4& s, float* out, float* accOut, int n) noexcept
{
    // Fast path (the usual block of a ramp): every lane either idle (start = end = 0, step 0, cur = target) or ramping
    // through the whole block (start 0, end > n): the four ramps advance in one vector, one add per frame.
    bool whole = (n & 3) == 0;
    for (int k = 0; k < kLanes; ++k)
        whole = whole && s.start[k] == 0 &&
                ((s.end[k] == 0 && s.step[k] == 0.0f && s.cur[k] == s.target[k]) || s.end[k] > n);
    if (whole)
    {
        F32x4 acc = F32x4::load(s.cur);
        const F32x4 step = F32x4::load(s.step);
        for (int i = 0; i < n; i += 4)
        {
            F32x4 f0 = acc; // frame i: one value per lane
            acc = acc + step;
            F32x4 f1 = acc;
            acc = acc + step;
            F32x4 f2 = acc;
            acc = acc + step;
            F32x4 f3 = acc;
            acc = acc + step;
            transpose4(f0, f1, f2, f3); // → lane k over frames i … i + 3
            f0.store(out + PanL * n + i);
            f1.store(out + PanR * n + i);
            f2.store(out + Send * n + i);
            f3.store(out + Fader * n + i);
        }
        acc.store(accOut);
        return;
    }
    for (int k = 0; k < kLanes; ++k)
    {
        float acc = s.cur[k];
        for (int i = 0; i < n; ++i)
        {
            out[k * n + i] = i >= s.end[k] ? s.target[k] : acc;
            if (i >= s.start[k] && i < s.end[k])
                acc = acc + s.step[k];
        }
        accOut[k] = acc;
    }
}

StereoMeter meter(const float* l, const float* r, int n) noexcept
{
    MeterAcc m;
    for (int i = 0; i < n; i += 4)
        m.add(F32x4::load(l + i), F32x4::load(r + i));
    return m.result();
}

StereoMeter sanitizeAndMeter(float* l, float* r, int n) noexcept
{
    MeterAcc m;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    for (int i = 0; i < n; i += 4)
    {
        F32x4 xl = F32x4::load(l + i);
        F32x4 xr = F32x4::load(r + i);
        const F32x4 al = abs(xl);
        const F32x4 ar = abs(xr);
        const M32x4 okl = (greaterEqual(al, lo) & lessEqual(al, hi)) | lessEqual(al, zero);
        const M32x4 okr = (greaterEqual(ar, lo) & lessEqual(ar, hi)) | lessEqual(ar, zero);
        if (! all(okl & okr))
        {
            if (! all(okl))
            {
                xl = select(okl, xl, zero);
                xl.store(l + i);
            }
            if (! all(okr))
            {
                xr = select(okr, xr, zero);
                xr.store(r + i);
            }
        }
        m.add(xl, xr);
    }
    return m.result();
}
} // namespace engine::mix::kernels
