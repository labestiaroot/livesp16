#include "fx/effects/Saturator.h"

#include "base/simd/F32x4.h"
#include "dsp/Numerics.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>

namespace fx::effects
{
namespace
{
constexpr double kButterworthQ = 0.7071067811865476;
constexpr float kInvBlock = 1.0f / static_cast<float>(base::kBlockFrames);
constexpr int kHist = Saturator::kEvenTaps - 1; // 7

// Hamming-windowed 15-tap causal half-band FIR even-phase taps (K=4, h[0] != 0, sum = 0.5).
constexpr float kHalfbandEven[Saturator::kEvenTaps] = {
    -0.003665183f, 0.016240086f, -0.068669000f, 0.306094097f,
    0.306094097f,  -0.068669000f, 0.016240086f, -0.003665183f};

constexpr std::array<float, Saturator::kEvenTaps> kHalfbandUp = []() consteval
{
    std::array<float, Saturator::kEvenTaps> out{};
    for (int i = 0; i < Saturator::kEvenTaps; ++i)
        out[static_cast<std::size_t>(i)] = 2.0f * kHalfbandEven[i];
    return out;
}();

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

float dbToLin(float db) noexcept
{
    return static_cast<float>(std::pow(10.0, static_cast<double>(db * 0.05f)));
}

bool hasNonFinite(const float* l, const float* r, int n) noexcept
{
    std::uint32_t acc = 0;
    for (int i = 0; i < n; ++i)
    {
        std::uint32_t bl, br;
        std::memcpy(&bl, l + i, sizeof(bl));
        std::memcpy(&br, r + i, sizeof(br));
        acc |= ((bl & 0x7FFFFFFFu) + 0x00800000u) | ((br & 0x7FFFFFFFu) + 0x00800000u);
    }
    return (acc & 0x80000000u) != 0;
}

void scrubNonFinite(float* buf, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        std::uint32_t b;
        std::memcpy(&b, buf + i, sizeof(b));
        if ((((b & 0x7FFFFFFFu) + 0x00800000u) & 0x80000000u) != 0)
            buf[i] = 0.0f;
    }
}

float shapeScalar(float x, int curve) noexcept
{
    APP_FX_NOFUSE
    switch (curve)
    {
    case 0: // SOFT CLIP: cubic soft clip u - (4/27) u^3 on [-1.5, 1.5]
    {
        const float u = x < -1.5f ? -1.5f : (x > 1.5f ? 1.5f : x);
        const float u3 = u * (u * u);
        return u - (4.0f / 27.0f) * u3;
    }
    case 1: // TAPE: warm asymmetric saturation
    {
        const float u = x < -1.6f ? -1.6f : (x > 1.6f ? 1.6f : x);
        const float u2 = u * u;
        const float u3 = u * u2;
        return (u + 0.1f * u2) - 0.13020833f * u3;
    }
    case 2: // TUBE: asymmetric triode curve, f(0) == 0
    {
        if (x >= 0.0f)
        {
            const float u = x > 1.5f ? 1.5f : x;
            const float u3 = u * (u * u);
            return u - (4.0f / 27.0f) * u3;
        }
        const float u = x < -2.0f ? -2.0f : x;
        const float u3 = u * (u * u);
        return u * 0.75f - 0.03125f * u3;
    }
    case 3: // WAVEFOLD: triangle fold + smooth cubic shaping
    {
        if (! std::isfinite(x))
            return 0.0f;
        const float xc = x < -64.0f ? -64.0f : (x > 64.0f ? 64.0f : x);
        const float t = xc * 0.25f + 0.25f;
        const int ti = static_cast<int>(t);
        const float fi = static_cast<float>(ti);
        const float fl = t < fi ? (fi - 1.0f) : fi;
        const float frac = t - fl;
        const float tri = 1.0f - 4.0f * dsp::absf(frac - 0.5f);
        return tri * (1.5f - 0.5f * (tri * tri));
    }
    default: // DIGITAL: hard clip
        return x < -1.0f ? -1.0f : (x > 1.0f ? 1.0f : x);
    }
}

base::simd::F32x4 shapeVec(base::simd::F32x4 x, int curve) noexcept
{
    APP_FX_NOFUSE
    using namespace base::simd;
    switch (curve)
    {
    case 0:
    {
        const F32x4 u = clamp(x, F32x4::splat(-1.5f), F32x4::splat(1.5f));
        const F32x4 u3 = u * (u * u);
        return u - u3 * (4.0f / 27.0f);
    }
    case 1:
    {
        const F32x4 u = clamp(x, F32x4::splat(-1.6f), F32x4::splat(1.6f));
        const F32x4 u2 = u * u;
        const F32x4 u3 = u * u2;
        return (u + u2 * 0.1f) - u3 * 0.13020833f;
    }
    case 2:
    {
        const F32x4 zero = F32x4::zero();
        const F32x4 up = min(x, F32x4::splat(1.5f));
        const F32x4 upY = up - (up * (up * up)) * (4.0f / 27.0f);
        const F32x4 un = max(x, F32x4::splat(-2.0f));
        const F32x4 unY = un * 0.75f - (un * (un * un)) * 0.03125f;
        return select(greaterEqual(x, zero), upY, unY);
    }
    case 3:
    {
        const F32x4 one = F32x4::splat(1.0f);
        const F32x4 zero = F32x4::zero();
        const M32x4 finite = lessEqual(abs(x), F32x4::splat(std::numeric_limits<float>::max()));
        const F32x4 xf = select(finite, x, zero);
        const F32x4 xc = clamp(xf, F32x4::splat(-64.0f), F32x4::splat(64.0f));
        const F32x4 t = xc * 0.25f + F32x4::splat(0.25f);
        const F32x4 fi = toFloat(truncToInt(t));
        const F32x4 fl = fi - select(lessThan(t, fi), one, zero);
        const F32x4 frac = t - fl;
        const F32x4 tri = one - abs(frac - F32x4::splat(0.5f)) * 4.0f;
        const F32x4 y = tri * (F32x4::splat(1.5f) - (tri * tri) * 0.5f);
        return select(finite, y, zero);
    }
    default:
        return clamp(x, F32x4::splat(-1.0f), F32x4::splat(1.0f));
    }
}
} // namespace

void Saturator::prepare(double sampleRate, int)
{
    if (! std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0)
        sampleRate = 44100.0;
    fs_ = sampleRate;
    dcHpf_.prepare(sampleRate);
    dcHpf_.setCutoff(10.0f);
    tiltSplit_.setCutoff(sampleRate, 1000.0);
    clear();
}

void Saturator::clear() noexcept
{
    p_[0] = 0.0f; // 0 dB drive
    p_[1] = 0.5f; // 0 dB tone
    p_[2] = 0.8f; // 0 dB outTrim
    p_[3] = 0.5f; // 0 % bias
    p_[4] = 0.0f; // 20 Hz lowCut
    p_[5] = 1.0f; // 100 % mix
    curve_ = 0;
    oversample_ = 0;
    reset();
}

void Saturator::zeroHistory() noexcept
{
    for (int c = 0; c < 2; ++c)
    {
        std::memset(upHist_[c], 0, sizeof(upHist_[c]));
        std::memset(downEvenHist_[c], 0, sizeof(downEvenHist_[c]));
        std::memset(downOddHist_[c], 0, sizeof(downOddHist_[c]));
    }
}

void Saturator::updateFilters() noexcept
{
    lastTone_ = p_[1];
    lastLowCut_ = p_[4];
    const float toneDb = clamp01(p_[1]) * 24.0f - 12.0f;
    toneHighG_ = dbToLin(0.5f * toneDb);
    toneLowG_ = dbToLin(-0.5f * toneDb);
    const double lcHz = 20.0 + static_cast<double>(clamp01(p_[4])) * 230.0;
    lowCutHpf_.setParams(fs_, lcHz, kButterworthQ);
}

void Saturator::reset() noexcept
{
    prevOversample_ = oversample_;
    driveCur_ = dbToLin(clamp01(p_[0]) * 36.0f);
    biasCur_ = (clamp01(p_[3]) * 2.0f - 1.0f) * 0.5f;
    trimCur_ = dbToLin(clamp01(p_[2]) * 30.0f - 24.0f);
    lowCutHpf_.zero();
    tiltSplit_.zero();
    dcHpf_.zero();
    updateFilters();
    zeroHistory();
}

void Saturator::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        p_[index] = clamp01(value01);
}

void Saturator::setOption(int which, int value) noexcept
{
    switch (which)
    {
    case kOptCurve:
        curve_ = value < 0 ? 0 : (value > 4 ? 4 : value);
        break;
    case kOptOversampling:
        oversample_ = value != 0 ? 1 : 0;
        break;
    case kClearState:
        if (value != 0)
            clear();
        break;
    default:
        break;
    }
}

template <bool Vec> void Saturator::run(float* left, float* right) noexcept
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;

    if (oversample_ != prevOversample_)
    {
        prevOversample_ = oversample_;
        zeroHistory();
    }

    if (p_[1] != lastTone_ || p_[4] != lastLowCut_)
        updateFilters();

    if (hasNonFinite(left, right, n)) [[unlikely]]
    {
        scrubNonFinite(left, n);
        scrubNonFinite(right, n);
        lowCutHpf_.zero();
    }

    lowCutHpf_.process(dsp::Svf::Mode::HighPass, left, right, n);

    const float driveTgt = dbToLin(clamp01(p_[0]) * 36.0f);
    const float biasTgt = (clamp01(p_[3]) * 2.0f - 1.0f) * 0.5f;
    const float trimTgt = dbToLin(clamp01(p_[2]) * 30.0f - 24.0f);
    const float stepD = (driveTgt - driveCur_) * kInvBlock;
    const float stepB = (biasTgt - biasCur_) * kInvBlock;
    const float stepT = (trimTgt - trimCur_) * kInvBlock;

    alignas(16) float driveBuf[n];
    alignas(16) float biasBuf[n];
    alignas(16) float dcBuf[n];
    alignas(16) float trimBuf[n];
    {
        float d = driveCur_, b = biasCur_, tr = trimCur_;
        for (int i = 0; i < n; ++i)
        {
            d = d + stepD;
            b = b + stepB;
            tr = tr + stepT;
            driveBuf[i] = d;
            biasBuf[i] = b;
            dcBuf[i] = b == 0.0f ? 0.0f : shapeScalar(b, curve_);
            trimBuf[i] = tr;
        }
        driveCur_ = driveTgt;
        biasCur_ = biasTgt;
        trimCur_ = trimTgt;
    }

    auto processShaperBlock = [&](float* ch, int count, int cIdx) noexcept
    {
        if constexpr (Vec)
        {
            using base::simd::F32x4;
            for (int i = 0; i < count; i += 4)
            {
                const F32x4 x = F32x4::load(ch + i);
                const F32x4 d = F32x4::load(driveBuf + i);
                const F32x4 b = F32x4::load(biasBuf + i);
                const F32x4 dc = F32x4::load(dcBuf + i);
                const F32x4 shaped = shapeVec(x * d + b, curve_) - dc;
                shaped.store(ch + i);
            }
        }
        else
        {
            for (int i = 0; i < count; ++i)
            {
                const float x = ch[i] * driveBuf[i] + biasBuf[i];
                ch[i] = shapeScalar(x, curve_) - dcBuf[i];
            }
        }
        (void) cIdx;
    };

    if (oversample_ == 0)
    {
        processShaperBlock(left, n, 0);
        processShaperBlock(right, n, 1);
    }
    else
    {
        float* chans[2] = {left, right};
        for (int c = 0; c < 2; ++c)
        {
            float* ch = chans[c];
            float* uh = upHist_[c];
            float* deh = downEvenHist_[c];
            float* doh = downOddHist_[c];

            std::memcpy(uh + kHist, ch, sizeof(float) * static_cast<std::size_t>(n));
            alignas(16) float upEven[n];
            alignas(16) float upOdd[n];

            if constexpr (Vec)
            {
                using base::simd::F32x4;
                for (int i = 0; i < n; i += 4)
                {
                    F32x4 acc = F32x4::zero();
                    for (int j = 0; j < kEvenTaps; ++j)
                        acc = mulAdd(F32x4::load(uh + i + kHist - j),
                                     F32x4::splat(kHalfbandUp[static_cast<std::size_t>(j)]), acc);
                    acc.store(upEven + i);
                    F32x4::load(uh + i + kHist - 3).store(upOdd + i);
                }
            }
            else
            {
                for (int i = 0; i < n; ++i)
                {
                    float acc = 0.0f;
                    for (int j = 0; j < kEvenTaps; ++j)
                        acc = acc + uh[i + kHist - j] * kHalfbandUp[static_cast<std::size_t>(j)];
                    upEven[i] = acc;
                    upOdd[i] = uh[i + kHist - 3];
                }
            }
            std::memmove(uh, uh + n, sizeof(float) * static_cast<std::size_t>(kHist));

            processShaperBlock(upEven, n, c);
            processShaperBlock(upOdd, n, c);

            std::memcpy(deh + kHist, upEven, sizeof(float) * static_cast<std::size_t>(n));
            std::memcpy(doh + kHist, upOdd, sizeof(float) * static_cast<std::size_t>(n));

            if constexpr (Vec)
            {
                using base::simd::F32x4;
                const F32x4 half = F32x4::splat(0.5f);
                for (int i = 0; i < n; i += 4)
                {
                    F32x4 acc = F32x4::zero();
                    for (int j = 0; j < kEvenTaps; ++j)
                        acc = mulAdd(F32x4::load(deh + i + kHist - j), F32x4::splat(kHalfbandEven[j]), acc);
                    const F32x4 oddTerm = F32x4::load(doh + i + kHist - 4) * half;
                    (acc + oddTerm).store(ch + i);
                }
            }
            else
            {
                for (int i = 0; i < n; ++i)
                {
                    float acc = 0.0f;
                    for (int j = 0; j < kEvenTaps; ++j)
                        acc = acc + deh[i + kHist - j] * kHalfbandEven[j];
                    ch[i] = acc + doh[i + kHist - 4] * 0.5f;
                }
            }
            std::memmove(deh, deh + n, sizeof(float) * static_cast<std::size_t>(kHist));
            std::memmove(doh, doh + n, sizeof(float) * static_cast<std::size_t>(kHist));
        }
    }

    if (hasNonFinite(left, right, n)) [[unlikely]]
    {
        scrubNonFinite(left, n);
        scrubNonFinite(right, n);
        dcHpf_.zero();
        tiltSplit_.zero();
        zeroHistory();
    }

    dcHpf_.process(left, right, n);

    if (toneLowG_ != 1.0f || toneHighG_ != 1.0f)
    {
        alignas(16) float lpL[n];
        alignas(16) float lpR[n];
        std::memcpy(lpL, left, sizeof(lpL));
        std::memcpy(lpR, right, sizeof(lpR));
        tiltSplit_.lowPass(lpL, lpR, n);
        if (hasNonFinite(lpL, lpR, n)) [[unlikely]]
        {
            scrubNonFinite(lpL, n);
            scrubNonFinite(lpR, n);
            tiltSplit_.zero();
        }
        const float gl = toneLowG_;
        const float gh = toneHighG_;
        for (int i = 0; i < n; ++i)
        {
            const float hpL = left[i] - lpL[i];
            const float hpR = right[i] - lpR[i];
            left[i] = lpL[i] * gl + hpL * gh;
            right[i] = lpR[i] * gl + hpR * gh;
        }
    }

    if constexpr (Vec)
    {
        using base::simd::F32x4;
        for (int i = 0; i < n; i += 4)
        {
            const F32x4 tr = F32x4::load(trimBuf + i);
            (F32x4::load(left + i) * tr).store(left + i);
            (F32x4::load(right + i) * tr).store(right + i);
        }
    }
    else
    {
        for (int i = 0; i < n; ++i)
        {
            left[i] = left[i] * trimBuf[i];
            right[i] = right[i] * trimBuf[i];
        }
    }
}

void Saturator::processScalar(float* left, float* right, const ProcessContext&) noexcept
{
    run<false>(left, right);
}

void Saturator::processVector(float* left, float* right, const ProcessContext&) noexcept
{
    run<true>(left, right);
}

void Saturator::process(float* left, float* right, const ProcessContext&) noexcept
{
    run<true>(left, right);
}
} // namespace fx::effects

namespace
{
constexpr std::string_view kSaturatorOptions[] = {"fx.saturator.type1", "fx.saturator.type2"};
}

const fx::EffectDescriptor fx::effects::kSaturatorEffect{
    .id = "saturator",
    .name = "SATURATOR",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.saturator.drive", "fx.saturator.tone", "fx.saturator.outTrim", "fx.saturator.bias",
               "fx.saturator.lowCut", "fx.saturator.mix"},
    .options = kSaturatorOptions,
    .visual = "meters",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::Saturator>,
    .featureFlag = {}};
