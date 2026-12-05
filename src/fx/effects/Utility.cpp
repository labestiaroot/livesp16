#include "fx/effects/Utility.h"

#include "dsp/Numerics.h"
#include "dsp/Vec.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <cmath>
#include <string_view>

namespace fx::effects
{
namespace
{
constexpr float kDbToLinMul = 0.05f;
constexpr float kInvBlock = 1.0f / static_cast<float>(base::kBlockFrames);
constexpr double kButterworthQ = 0.7071067811865476;

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

float dbToLin(float db) noexcept
{
    return static_cast<float>(std::pow(10.0, static_cast<double>(db * kDbToLinMul)));
}
} // namespace

void Utility::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    dcHpf_.prepare(sampleRate);
    dcHpf_.setCutoff(10.0f);
    clear();
}

void Utility::clear() noexcept
{
    p_[0] = 5.0f / 7.0f; // 0 dB
    p_[1] = 0.5f;        // 100 % width
    p_[2] = 0.35f;       // 120 Hz bass mono
    p_[3] = 0.5f;        // 0 % balance
    p_[4] = 0.0f;        // DC filter off
    p_[5] = 0.5f;        // 0 dB trim
    phaseMode_ = 0;
    bassMono_ = false;
    reset();
}

Utility::Targets Utility::computeTargets() const noexcept
{
    APP_FX_NOFUSE
    Targets t;
    const float gainDb = -60.0f + clamp01(p_[0]) * 84.0f;
    t.inGain = dbToLin(gainDb);
    t.width = clamp01(p_[1]) * 2.0f;
    t.bassHz = 50.0f + clamp01(p_[2]) * 200.0f;
    const float bal = clamp01(p_[3]) * 2.0f - 1.0f;
    const float balL = bal > 0.0f ? (1.0f - bal) : 1.0f;
    const float balR = bal < 0.0f ? (1.0f + bal) : 1.0f;
    t.dcOn = clamp01(p_[4]) >= 0.5f;
    const float trimDb = clamp01(p_[5]) * 24.0f - 12.0f;
    const float trim = dbToLin(trimDb);
    const float signL = (phaseMode_ == 1 || phaseMode_ == 3) ? -1.0f : 1.0f;
    const float signR = (phaseMode_ == 2 || phaseMode_ == 3) ? -1.0f : 1.0f;
    t.outL = trim * balL * signL;
    t.outR = trim * balR * signR;
    return t;
}

void Utility::reset() noexcept
{
    const Targets t = computeTargets();
    inGainCur_ = t.inGain;
    widthCur_ = t.width;
    outLCur_ = t.outL;
    outRCur_ = t.outR;
    lastBassHz_ = t.bassHz;
    prevBassMono_ = bassMono_;
    prevDcOn_ = t.dcOn;
    bassSvf_.zero();
    bassSvf_.setParams(fs_, static_cast<double>(t.bassHz), kButterworthQ);
    dcHpf_.zero();
    inPeak_ = 0.0f;
    outPeak_ = 0.0f;
}

void Utility::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        p_[index] = clamp01(value01);
}

void Utility::setOption(int which, int value) noexcept
{
    switch (which)
    {
    case kOptPhase:
        phaseMode_ = value < 0 ? 0 : (value > 3 ? 3 : value);
        break;
    case kOptBassMono:
        bassMono_ = value != 0;
        break;
    case kClearState:
        if (value != 0)
            clear();
        break;
    default:
        break;
    }
}

void Utility::process(float* left, float* right, const ProcessContext&) noexcept
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;
    const float peakInL = dsp::vec::peakAbs(left, n);
    const float peakInR = dsp::vec::peakAbs(right, n);
    inPeak_ = peakInL > peakInR ? peakInL : peakInR;

    const Targets t = computeTargets();
    const float stepIn = (t.inGain - inGainCur_) * kInvBlock;
    const float stepW = (t.width - widthCur_) * kInvBlock;
    const float stepOutL = (t.outL - outLCur_) * kInvBlock;
    const float stepOutR = (t.outR - outRCur_) * kInvBlock;

    if (bassMono_ && ! prevBassMono_)
        bassSvf_.zero();
    prevBassMono_ = bassMono_;

    if (t.bassHz != lastBassHz_)
    {
        lastBassHz_ = t.bassHz;
        bassSvf_.setParams(fs_, static_cast<double>(t.bassHz), kButterworthQ);
    }

    if (t.dcOn && ! prevDcOn_)
        dcHpf_.zero();
    prevDcOn_ = t.dcOn;

    alignas(16) float mid[n];
    alignas(16) float side[n];
    alignas(16) float dummy[n]{};

    float gIn = inGainCur_;
    for (int i = 0; i < n; ++i)
    {
        gIn = gIn + stepIn;
        const float l = left[i] * gIn;
        const float r = right[i] * gIn;
        mid[i] = 0.5f * (l + r);
        side[i] = 0.5f * (l - r);
    }
    inGainCur_ = t.inGain;

    if (bassMono_)
        bassSvf_.process(dsp::Svf::Mode::HighPass, side, dummy, n);

    float w = widthCur_;
    for (int i = 0; i < n; ++i)
    {
        w = w + stepW;
        const float s = side[i] * w;
        left[i] = mid[i] + s;
        right[i] = mid[i] - s;
    }
    widthCur_ = t.width;

    if (t.dcOn)
        dcHpf_.process(left, right, n);

    float oL = outLCur_;
    float oR = outRCur_;
    for (int i = 0; i < n; ++i)
    {
        oL = oL + stepOutL;
        oR = oR + stepOutR;
        left[i] = left[i] * oL;
        right[i] = right[i] * oR;
    }
    outLCur_ = t.outL;
    outRCur_ = t.outR;

    const float peakOutL = dsp::vec::peakAbs(left, n);
    const float peakOutR = dsp::vec::peakAbs(right, n);
    outPeak_ = peakOutL > peakOutR ? peakOutL : peakOutR;
}

float Utility::telemetry(int which) const noexcept
{
    switch (which)
    {
    case kTelOutputPeak:
        return outPeak_ > 2.0f ? 2.0f : outPeak_;
    case kTelInputPeak:
        return inPeak_ > 2.0f ? 2.0f : inPeak_;
    default:
        return 0.0f;
    }
}
} // namespace fx::effects

namespace
{
constexpr std::string_view kUtilityOptions[] = {"fx.utility.type1", "fx.utility.type2"};
}

const fx::EffectDescriptor fx::effects::kUtilityEffect{
    .id = "utility",
    .name = "UTILITY",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.utility.gain", "fx.utility.width", "fx.utility.bassMonoFreq", "fx.utility.balance",
               "fx.utility.dcFilter", "fx.utility.outTrim"},
    .options = kUtilityOptions,
    .visual = "meters",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::Utility>,
    .featureFlag = {}};
