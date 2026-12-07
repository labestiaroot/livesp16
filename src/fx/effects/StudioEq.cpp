#include "fx/effects/StudioEq.h"

#include "dsp/Numerics.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <cmath>
#include <string_view>

namespace fx::effects
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kShelfQ = 0.7071067811865476;
constexpr double kLowCutHz = 80.0;
constexpr double kHighShelfHz = 4000.0;
constexpr int kSubBlock = base::kBlockFrames / 4;

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

double clampFc(double fc, double fs) noexcept
{
    const double hi = 0.48 * fs;
    return fc < 5.0 ? 5.0 : (fc > hi ? hi : fc);
}

float flushDenormal(float v) noexcept
{
    return (std::isfinite(v) && dsp::absf(v) >= 1e-24f) ? v : 0.0f;
}
} // namespace

void StudioEq::TptStage::zero() noexcept
{
    ic1[0] = ic1[1] = ic2[0] = ic2[1] = 0.0f;
}

void StudioEq::TptStage::setLowShelf(double fs, double fc, double q, double gainDb) noexcept
{
    fc = clampFc(fc, fs);
    const double a = std::pow(10.0, gainDb / 40.0);
    const double g = std::tan(kPi * fc / fs) / std::sqrt(a);
    const double k = 1.0 / q;
    const double a1d = 1.0 / (1.0 + g * (g + k));
    a1 = static_cast<float>(a1d);
    a2 = static_cast<float>(g * a1d);
    a3 = static_cast<float>(g * g * a1d);
    m0 = 1.0f;
    m1 = static_cast<float>(k * (a - 1.0));
    m2 = static_cast<float>(a * a - 1.0);
}

void StudioEq::TptStage::setPeak(double fs, double fc, double q, double gainDb) noexcept
{
    fc = clampFc(fc, fs);
    const double a = std::pow(10.0, gainDb / 40.0);
    const double g = std::tan(kPi * fc / fs);
    const double k = 1.0 / (q * a);
    const double a1d = 1.0 / (1.0 + g * (g + k));
    a1 = static_cast<float>(a1d);
    a2 = static_cast<float>(g * a1d);
    a3 = static_cast<float>(g * g * a1d);
    m0 = 1.0f;
    m1 = static_cast<float>(k * (a * a - 1.0));
    m2 = 0.0f;
}

void StudioEq::TptStage::setHighShelf(double fs, double fc, double q, double gainDb) noexcept
{
    fc = clampFc(fc, fs);
    const double a = std::pow(10.0, gainDb / 40.0);
    const double g = std::tan(kPi * fc / fs) * std::sqrt(a);
    const double k = 1.0 / q;
    const double a1d = 1.0 / (1.0 + g * (g + k));
    a1 = static_cast<float>(a1d);
    a2 = static_cast<float>(g * a1d);
    a3 = static_cast<float>(g * g * a1d);
    m0 = static_cast<float>(a * a);
    m1 = static_cast<float>(k * (1.0 - a) * a);
    m2 = static_cast<float>(1.0 - a * a);
}

void StudioEq::TptStage::setHighPass(double fs, double fc, double q) noexcept
{
    fc = clampFc(fc, fs);
    const double g = std::tan(kPi * fc / fs);
    const double k = 1.0 / q;
    const double a1d = 1.0 / (1.0 + g * (g + k));
    a1 = static_cast<float>(a1d);
    a2 = static_cast<float>(g * a1d);
    a3 = static_cast<float>(g * g * a1d);
    m0 = 1.0f;
    m1 = static_cast<float>(-k);
    m2 = -1.0f;
}

void StudioEq::TptStage::processChannel(int ch, float* x, int n) noexcept
{
    APP_FX_NOFUSE
    const float la1 = a1, la2 = a2, la3 = a3;
    const float lm0 = m0, lm1 = m1, lm2 = m2;
    float s1 = ic1[ch];
    float s2 = ic2[ch];
    for (int i = 0; i < n; ++i)
    {
        const float in = x[i];
        const float v3 = in - s2;
        const float v1 = la1 * s1 + la2 * v3;
        const float v2 = s2 + la2 * s1 + la3 * v3;
        s1 = 2.0f * v1 - s1;
        s2 = 2.0f * v2 - s2;
        x[i] = (lm0 * in + lm1 * v1) + lm2 * v2;
    }
    ic1[ch] = flushDenormal(s1);
    ic2[ch] = flushDenormal(s2);
}

void StudioEq::TptStage::processStereo(float* l, float* r, int n) noexcept
{
    processChannel(0, l, n);
    processChannel(1, r, n);
}

void StudioEq::prepare(double sampleRate, int)
{
    if (! std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0)
        sampleRate = 44100.0;
    fs_ = sampleRate;
    clear();
}

void StudioEq::clear() noexcept
{
    p_[0] = 0.5f;   // lowGain 0 dB
    p_[1] = 0.493f; // lowFreq 120 Hz
    p_[2] = 0.477f; // midFreq 1000 Hz
    p_[3] = 0.5f;   // midGain 0 dB
    p_[4] = 0.343f; // midQ 1.0
    p_[5] = 0.5f;   // highGain 0 dB
    chMode_ = 0;
    lowCut_ = 0;
    reset();
}

void StudioEq::updateCoeffs(const float* params) noexcept
{
    const double lowGainDb = static_cast<double>(clamp01(params[0])) * 36.0 - 18.0;
    const double lowFreq = 30.0 * std::pow(500.0 / 30.0, static_cast<double>(clamp01(params[1])));
    const double midFreq = 150.0 * std::pow(8000.0 / 150.0, static_cast<double>(clamp01(params[2])));
    const double midGainDb = static_cast<double>(clamp01(params[3])) * 36.0 - 18.0;
    const double midQ = 0.3 * std::pow(10.0 / 0.3, static_cast<double>(clamp01(params[4])));
    const double highGainDb = static_cast<double>(clamp01(params[5])) * 36.0 - 18.0;

    low_.setLowShelf(fs_, lowFreq, kShelfQ, lowGainDb);
    mid_.setPeak(fs_, midFreq, midQ, midGainDb);
    high_.setHighShelf(fs_, kHighShelfHz, kShelfQ, highGainDb);
}

void StudioEq::reset() noexcept
{
    for (int k = 0; k < base::kKnobs; ++k)
        cur_[k] = p_[k];
    prevChMode_ = chMode_;
    prevLowCut_ = lowCut_;
    hpf1_.zero();
    hpf2_.zero();
    low_.zero();
    mid_.zero();
    high_.zero();
    hpf1_.setHighPass(fs_, kLowCutHz, kShelfQ);
    hpf2_.setHighPass(fs_, kLowCutHz, kShelfQ);
    updateCoeffs(cur_);
}

void StudioEq::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        p_[index] = clamp01(value01);
}

void StudioEq::setOption(int which, int value) noexcept
{
    switch (which)
    {
    case kOptChannelMode:
        chMode_ = value != 0 ? 1 : 0;
        break;
    case kOptLowCut:
        lowCut_ = value < 0 ? 0 : (value > 2 ? 2 : value);
        break;
    case kClearState:
        if (value != 0)
            clear();
        break;
    default:
        break;
    }
}

void StudioEq::process(float* left, float* right, const ProcessContext&) noexcept
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;

    if (chMode_ != prevChMode_)
    {
        prevChMode_ = chMode_;
        hpf1_.zero();
        hpf2_.zero();
        low_.zero();
        mid_.zero();
        high_.zero();
    }
    if (lowCut_ != prevLowCut_)
    {
        if (prevLowCut_ == 0)
            hpf1_.zero();
        if (prevLowCut_ < 2)
            hpf2_.zero();
        prevLowCut_ = lowCut_;
    }

    auto runChunk = [&](int off, int len) noexcept
    {
        float* l = left + off;
        float* r = right + off;
        if (chMode_ == 0)
        {
            if (lowCut_ >= 1)
                hpf1_.processStereo(l, r, len);
            if (lowCut_ >= 2)
                hpf2_.processStereo(l, r, len);
            low_.processStereo(l, r, len);
            mid_.processStereo(l, r, len);
            high_.processStereo(l, r, len);
        }
        else
        {
            for (int i = 0; i < len; ++i)
            {
                const float lv = l[i], rv = r[i];
                l[i] = 0.5f * (lv + rv);
                r[i] = 0.5f * (lv - rv);
            }
            if (lowCut_ >= 1)
                hpf1_.processChannel(0, l, len);
            if (lowCut_ >= 2)
                hpf2_.processChannel(0, l, len);
            low_.processChannel(0, l, len);
            mid_.processChannel(1, r, len);
            high_.processChannel(1, r, len);
            for (int i = 0; i < len; ++i)
            {
                const float m = l[i], s = r[i];
                l[i] = m + s;
                r[i] = m - s;
            }
        }
    };

    bool ramping = false;
    for (int k = 0; k < base::kKnobs; ++k)
        if (cur_[k] != p_[k])
            ramping = true;

    if (! ramping)
    {
        runChunk(0, n);
        return;
    }

    float step[base::kKnobs]{};
    for (int k = 0; k < base::kKnobs; ++k)
        step[k] = (p_[k] - cur_[k]) * 0.25f;

    for (int sub = 0; sub < 4; ++sub)
    {
        for (int k = 0; k < base::kKnobs; ++k)
            cur_[k] = sub == 3 ? p_[k] : (cur_[k] + step[k]);
        updateCoeffs(cur_);
        runChunk(sub * kSubBlock, kSubBlock);
    }
}
} // namespace fx::effects

namespace
{
constexpr std::string_view kStudioEqOptions[] = {"fx.studioEq.type1", "fx.studioEq.type2"};
}

const fx::EffectDescriptor fx::effects::kStudioEqEffect{
    .id = "studioEq",
    .name = "STUDIO EQ",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.studioEq.lowGain", "fx.studioEq.lowFreq", "fx.studioEq.midFreq", "fx.studioEq.midGain",
               "fx.studioEq.midQ", "fx.studioEq.highGain"},
    .options = kStudioEqOptions,
    .visual = "eqCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::StudioEq>,
    .featureFlag = {}};
