#include "engine/fx/airwindows/AirwindowsCoreFx.h"

#include <algorithm>
#include <cmath>

namespace engine::fx::airwindows
{
namespace
{
constexpr float kTwoPi = 6.28318530717958647692f;
}

float AirwindowsCoreFx::fastTanh(float x) noexcept
{
    if (x < -3.0f)
        return -1.0f;
    if (x > 3.0f)
        return 1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

void AirwindowsCoreFx::prepare(double sampleRate) noexcept
{
    sampleRate_ = (sampleRate > 8000.0 && std::isfinite(sampleRate)) ? sampleRate : 44100.0;
    invSampleRate_ = static_cast<float>(1.0 / sampleRate_);
    setParams(params_);
    reset();
}

void AirwindowsCoreFx::reset() noexcept
{
    tapePrevL_ = tapePrevR_ = 0.0f;
    bumpL_ = bumpR_ = 0.0f;
    dcInL_ = dcOutL_ = dcInR_ = dcOutR_ = 0.0f;
    compEnv_ = 0.0f;
    compGain_ = 1.0f;
    gainReductionDb_ = 0.0f;
    for (auto& line : fdnBuf_)
        line.fill(0.0f);
    fdnWrite_.fill(0);
    fdnLp_.fill(0.0f);
    fdnLfoPhase_ = 0.0f;
    limEnv_ = 0.0f;
    prevOutL_ = prevOutR_ = 0.0f;
}

void AirwindowsCoreFx::setParams(const AirwindowsParams& params) noexcept
{
    const auto m = static_cast<std::uint8_t>(params.mode);
    params_.mode = m < static_cast<std::uint8_t>(AirwindowsMode::Count) ? params.mode : AirwindowsMode::ChannelStrip;
    params_.tapeDrive = clamp01(params.tapeDrive);
    params_.tapeBump = clamp01(params.tapeBump);
    params_.compAmount = clamp01(params.compAmount);
    params_.compSpeed = clamp01(params.compSpeed);
    params_.reverbMix = clamp01(params.reverbMix);
    params_.reverbSize = clamp01(params.reverbSize);
    params_.reverbDamp = clamp01(params.reverbDamp);
    params_.clipCeiling = std::clamp(params.clipCeiling, 0.10f, 1.0f);
    params_.outputTrim = std::clamp(params.outputTrim, 0.0f, 2.0f);

    static constexpr int kBasePrimes[kFdnLines] = {743, 1061, 1451, 1879};
    const float srScale = static_cast<float>(sampleRate_ / 44100.0);
    const float sizeScale = 0.45f + params_.reverbSize * 1.15f;
    for (int i = 0; i < kFdnLines; ++i)
    {
        const int len = static_cast<int>(static_cast<float>(kBasePrimes[i]) * srScale * sizeScale);
        fdnLengths_[static_cast<std::size_t>(i)] = std::clamp(len, 64, kMaxDelaySamples - 16);
    }
}

void AirwindowsCoreFx::setParam(int index, float value) noexcept
{
    AirwindowsParams next = params_;
    switch (index)
    {
    case 0:
        next.mode = static_cast<AirwindowsMode>(std::min(4, static_cast<int>(clamp01(value) * 4.99f)));
        break;
    case 1:
        next.tapeDrive = value;
        break;
    case 2:
        next.tapeBump = value;
        break;
    case 3:
        next.compAmount = value;
        break;
    case 4:
        next.compSpeed = value;
        break;
    case 5:
        next.reverbMix = value;
        break;
    case 6:
        next.reverbSize = value;
        break;
    case 7:
        next.reverbDamp = value;
        break;
    case 8:
        next.clipCeiling = 0.10f + clamp01(value) * 0.90f;
        break;
    case 9:
        next.outputTrim = clamp01(value) * 2.0f;
        break;
    default:
        return;
    }
    setParams(next);
}

void AirwindowsCoreFx::processTape(float& l, float& r) noexcept
{
    const float drive = params_.tapeDrive;
    const float bump = params_.tapeBump;
    if (drive <= 0.0001f && bump <= 0.0001f)
        return;

    // Gentle low-end head bump (~85 Hz shelf)
    const float bumpCoeff = 1.0f - std::exp(-kTwoPi * 85.0f * invSampleRate_);
    bumpL_ = flushDenormal(bumpL_ + (l - bumpL_) * bumpCoeff);
    bumpR_ = flushDenormal(bumpR_ + (r - bumpR_) * bumpCoeff);
    float inL = l + bumpL_ * bump * 0.35f;
    float inR = r + bumpR_ * bump * 0.35f;

    // Slewed hysteresis + PurestDrive-style soft transfer
    const float slewL = (inL - tapePrevL_) * 0.25f * drive;
    const float slewR = (inR - tapePrevR_) * 0.25f * drive;
    tapePrevL_ = inL;
    tapePrevR_ = inR;

    const float preGain = 1.0f + drive * 2.6f;
    const float satL = fastTanh((inL - slewL) * preGain + 0.04f * drive * inL * inL) / (1.0f + drive * 0.55f);
    const float satR = fastTanh((inR - slewR) * preGain + 0.04f * drive * inR * inR) / (1.0f + drive * 0.55f);

    // 15 Hz DC blocker
    const float hpL = satL - dcInL_ + 0.9978f * dcOutL_;
    dcInL_ = satL;
    dcOutL_ = flushDenormal(hpL);
    const float hpR = satR - dcInR_ + 0.9978f * dcOutR_;
    dcInR_ = satR;
    dcOutR_ = flushDenormal(hpR);

    l = flushDenormal(hpL);
    r = flushDenormal(hpR);
}

void AirwindowsCoreFx::processComp(float& l, float& r) noexcept
{
    const float amt = params_.compAmount;
    if (amt <= 0.0001f)
    {
        gainReductionDb_ = 0.0f;
        return;
    }

    const float absPeak = std::max(std::fabs(l), std::fabs(r));
    const float rmsSq = 0.5f * (l * l + r * r);
    const float detector = 0.65f * absPeak + 0.35f * std::sqrt(rmsSq + 1.0e-12f);

    const float atkCoeff = 1.0f - std::exp(-invSampleRate_ / 0.004f);
    const float relSec = 0.035f + (1.0f - params_.compSpeed) * 0.320f;
    const float relCoeff = 1.0f - std::exp(-invSampleRate_ / relSec);
    compEnv_ += (detector - compEnv_) * (detector > compEnv_ ? atkCoeff : relCoeff);
    compEnv_ = flushDenormal(compEnv_);

    const float threshold = 0.65f - amt * 0.48f;
    float targetGain = 1.0f;
    if (compEnv_ > threshold)
    {
        const float over = compEnv_ / std::max(threshold, 1.0e-4f);
        const float ratio = 1.0f + amt * 5.0f;
        targetGain = std::pow(over, (1.0f / ratio) - 1.0f);
    }

    const float makeup = 1.0f + amt * 0.45f;
    compGain_ += (targetGain - compGain_) * 0.15f;
    const float wetL = l * compGain_ * makeup;
    const float wetR = r * compGain_ * makeup;
    const float mix = std::min(1.0f, 0.35f + amt * 0.65f);
    l = flushDenormal(l * (1.0f - mix) + wetL * mix);
    r = flushDenormal(r * (1.0f - mix) + wetR * mix);
    gainReductionDb_ = 20.0f * std::log10(std::max(compGain_, 1.0e-4f));
}

void AirwindowsCoreFx::processFdn(float& l, float& r) noexcept
{
    const float mix = params_.reverbMix;
    if (mix <= 0.0001f)
        return;

    fdnLfoPhase_ += 0.37f * invSampleRate_;
    if (fdnLfoPhase_ >= 1.0f)
        fdnLfoPhase_ -= 1.0f;
    const float mod = std::sin(kTwoPi * fdnLfoPhase_) * 2.5f;

    float taps[kFdnLines]{};
    const float dampCoeff = 1.0f - std::clamp(params_.reverbDamp * 0.82f, 0.02f, 0.88f);
    for (int i = 0; i < kFdnLines; ++i)
    {
        const int len = fdnLengths_[static_cast<std::size_t>(i)];
        const float modOffset = (i & 1) ? mod : -mod;
        float readPos = static_cast<float>(fdnWrite_[static_cast<std::size_t>(i)] - len) + modOffset;
        while (readPos < 0.0f)
            readPos += static_cast<float>(kMaxDelaySamples);
        const int idx0 = static_cast<int>(readPos) % kMaxDelaySamples;
        const int idx1 = (idx0 + 1) % kMaxDelaySamples;
        const float frac = readPos - std::floor(readPos);
        const float s = fdnBuf_[static_cast<std::size_t>(i)][static_cast<std::size_t>(idx0)] * (1.0f - frac) +
                        fdnBuf_[static_cast<std::size_t>(i)][static_cast<std::size_t>(idx1)] * frac;
        fdnLp_[static_cast<std::size_t>(i)] =
            flushDenormal(fdnLp_[static_cast<std::size_t>(i)] + (s - fdnLp_[static_cast<std::size_t>(i)]) * dampCoeff);
        taps[i] = fdnLp_[static_cast<std::size_t>(i)];
    }

    // 4x4 Hadamard orthogonal feedback matrix (0.5 * H4)
    const float h0 = 0.5f * (taps[0] + taps[1] + taps[2] + taps[3]);
    const float h1 = 0.5f * (taps[0] - taps[1] + taps[2] - taps[3]);
    const float h2 = 0.5f * (taps[0] + taps[1] - taps[2] - taps[3]);
    const float h3 = 0.5f * (taps[0] - taps[1] - taps[2] + taps[3]);

    const float feedback = 0.62f + params_.reverbSize * 0.28f;
    const float inMono = 0.5f * (l + r);
    const float inSide = 0.5f * (l - r);
    const float inputs[kFdnLines] = {
        inMono + inSide * 0.7f + h0 * feedback,
        inMono - inSide * 0.7f + h1 * feedback,
        inMono + inSide * 0.5f + h2 * feedback,
        inMono - inSide * 0.5f + h3 * feedback,
    };

    for (int i = 0; i < kFdnLines; ++i)
    {
        const int w = fdnWrite_[static_cast<std::size_t>(i)];
        fdnBuf_[static_cast<std::size_t>(i)][static_cast<std::size_t>(w)] = flushDenormal(fastTanh(inputs[i]));
        fdnWrite_[static_cast<std::size_t>(i)] = (w + 1) % kMaxDelaySamples;
    }

    const float wetL = 0.5f * (taps[0] + taps[2] - taps[1] * 0.35f);
    const float wetR = 0.5f * (taps[1] + taps[3] - taps[0] * 0.35f);
    l = flushDenormal(l * (1.0f - mix * 0.5f) + wetL * mix);
    r = flushDenormal(r * (1.0f - mix * 0.5f) + wetR * mix);
}

void AirwindowsCoreFx::processLimiter(float& l, float& r) noexcept
{
    const float ceil = params_.clipCeiling;
    const float trim = params_.outputTrim;
    float sl = l * trim;
    float sr = r * trim;

    // Peak envelope limiter
    const float peak = std::max(std::fabs(sl), std::fabs(sr));
    const float rel = std::exp(-invSampleRate_ / 0.045f);
    limEnv_ = peak > limEnv_ ? peak : flushDenormal(limEnv_ * rel);
    if (limEnv_ > ceil)
    {
        const float g = ceil / limEnv_;
        sl *= g;
        sr *= g;
    }

    // ClipOnly-style soft ceiling guard with 2-point slew smoothing on clip transitions
    auto softClip = [ceil](float x, float& prev) noexcept
    {
        const float norm = x / ceil;
        const float clipped = (std::fabs(norm) > 0.75f) ? (ceil * fastTanh(norm)) : x;
        const float out = (std::fabs(clipped - prev) > ceil * 0.9f) ? 0.5f * (clipped + prev) : clipped;
        prev = out;
        return std::clamp(out, -ceil, ceil);
    };

    l = flushDenormal(softClip(sl, prevOutL_));
    r = flushDenormal(softClip(sr, prevOutR_));
}

void AirwindowsCoreFx::process(float* left, float* right, int frames) noexcept
{
    if (left == nullptr || right == nullptr || frames <= 0)
        return;

    for (int i = 0; i < frames; ++i)
    {
        float l = left[i];
        float r = right[i];
        switch (params_.mode)
        {
        case AirwindowsMode::ConsoleTape:
            processTape(l, r);
            break;
        case AirwindowsMode::PressureComp:
            processComp(l, r);
            break;
        case AirwindowsMode::GalacticVerb:
            processFdn(l, r);
            break;
        case AirwindowsMode::SoftClipLimiter:
            processLimiter(l, r);
            break;
        case AirwindowsMode::ChannelStrip:
        default:
            processTape(l, r);
            processComp(l, r);
            processFdn(l, r);
            processLimiter(l, r);
            break;
        }
        left[i] = l;
        right[i] = r;
    }
}

namespace detail
{
AirwindowsCoreFx* createAirwindowsFx(double sampleRate)
{
    auto* fx = new AirwindowsCoreFx(); // rt-ok: message-thread PluginAudioNode factory
    fx->prepare(sampleRate);
    return fx;
}

void destroyAirwindowsFx(AirwindowsCoreFx* fx) noexcept
{
    delete fx; // rt-ok: message-thread PluginAudioNode destruction
}

void resetAirwindowsFx(AirwindowsCoreFx* fx) noexcept
{
    if (fx != nullptr)
        fx->reset();
}

void airwindowsSetParam(AirwindowsCoreFx* fx, int index, float value) noexcept
{
    if (fx != nullptr)
        fx->setParam(index, value);
}

void airwindowsProcessEffect(AirwindowsCoreFx* fx, float* left, float* right, int frames) noexcept
{
    if (fx != nullptr)
        fx->process(left, right, frames);
}
} // namespace detail
} // namespace engine::fx::airwindows
