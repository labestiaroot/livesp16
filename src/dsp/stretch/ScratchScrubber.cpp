#include "dsp/stretch/ScratchScrubber.h"

#include "base/Limits.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dsp::stretch
{
namespace
{
constexpr float kMaxRate = 4.0f;
constexpr float kDeadband = 0.002f;
constexpr float kVelocityRateScale = 0.5f;
constexpr double kDirectDeadbandFrames = 0.5;
constexpr double kDirectKp = 1.0 / (4.0 * static_cast<double>(base::kBlockFrames));
constexpr double kPlatterTauSec = 0.020;
constexpr double kMuteFadeSec = 0.002;
constexpr float kMuteRateThreshold = 0.01f;
constexpr float kSubnormalThreshold = 1e-20f;
constexpr float kInt16Scale = 1.0f / 32768.0f;

inline float flushSubnormal(float v) noexcept
{
    return (! std::isfinite(v) || std::fabs(v) < kSubnormalThreshold) ? 0.0f : v;
}

inline double wrapLoopPos(double p, double regStart, double regEnd, double loopLen) noexcept
{
    if (loopLen <= 0.0)
        return regStart;
    if (p >= regEnd || p < regStart)
    {
        p = regStart + std::fmod(p - regStart, loopLen);
        if (p < regStart)
            p += loopLen;
        if (p >= regEnd || p < regStart)
            p = regStart;
    }
    return p;
}
} // namespace

void ScratchScrubber::prepare(double sampleRate) noexcept
{
    sampleRate_ = (std::isfinite(sampleRate) && sampleRate > 0.0) ? sampleRate : base::kEngineRate;
    const double dt = static_cast<double>(base::kBlockFrames) / sampleRate_;
    smoothAlpha_ = static_cast<float>(1.0 - std::exp(-dt / kPlatterTauSec));
    const double fadeSamples = std::max(1.0, kMuteFadeSec * sampleRate_);
    muteStep_ = static_cast<float>(1.0 / fadeSamples);
    deactivate();
}

void ScratchScrubber::reset(double startFrame, double regionStart, double regionEnd, bool loop) noexcept
{
    regionStart_ = (std::isfinite(regionStart) && regionStart > 0.0) ? regionStart : 0.0;
    regionEnd_ = (std::isfinite(regionEnd) && regionEnd > regionStart_) ? regionEnd : regionStart_ + 1.0;
    loop_ = loop;
    const double maxFrame = loop_ ? regionEnd_ : std::max(regionStart_, regionEnd_ - 1.0);
    double start = std::isfinite(startFrame) ? startFrame : regionStart_;
    if (loop_)
        start = wrapLoopPos(start, regionStart_, regionEnd_, regionEnd_ - regionStart_);
    else
        start = std::clamp(start, regionStart_, maxFrame);
    positionFrames_ = start;
    prevPos01_ = 0.0f;
    rate_ = 0.0f;
    targetRate_ = 0.0f;
    muteGain_ = 1.0f;
    contact_ = false;
    hold_ = false;
    hasPrevPos_ = false;
    active_ = true;
}

void ScratchScrubber::deactivate() noexcept
{
    active_ = false;
    contact_ = false;
    hold_ = false;
    hasPrevPos_ = false;
    rate_ = 0.0f;
    targetRate_ = 0.0f;
}

void ScratchScrubber::updateStrip(float pos01, bool contact, bool hold, ScrubLaw law) noexcept
{
    if (! active_)
        return;
    const float p = std::isfinite(pos01) ? std::clamp(pos01, 0.0f, 1.0f) : 0.0f;
    contact_ = contact;
    hold_ = hold;
    if (contact)
    {
        if (law == ScrubLaw::Velocity)
        {
            if (hasPrevPos_)
            {
                const float dPos = p - prevPos01_;
                if (std::fabs(dPos) < kDeadband)
                {
                    targetRate_ = 0.0f;
                }
                else
                {
                    const double dtSeconds = static_cast<double>(base::kBlockFrames) / sampleRate_;
                    const float inst =
                        static_cast<float>((static_cast<double>(kVelocityRateScale) * static_cast<double>(dPos)) / dtSeconds);
                    targetRate_ = std::clamp(inst, -kMaxRate, kMaxRate);
                }
            }
            else
            {
                targetRate_ = 0.0f;
            }
        }
        else
        {
            const double targetFrame = regionStart_ + static_cast<double>(p) * (regionEnd_ - regionStart_);
            const double err = targetFrame - positionFrames_;
            if (std::fabs(err) < kDirectDeadbandFrames)
            {
                targetRate_ = 0.0f;
            }
            else
            {
                const float prop = static_cast<float>(err * kDirectKp);
                targetRate_ = std::clamp(prop, -kMaxRate, kMaxRate);
            }
        }
        prevPos01_ = p;
        hasPrevPos_ = true;
    }
    else
    {
        hasPrevPos_ = false;
        targetRate_ = hold ? 0.0f : 1.0f;
    }
    rate_ += smoothAlpha_ * (targetRate_ - rate_);
    rate_ = std::clamp(rate_, -kMaxRate, kMaxRate);
    rate_ = flushSubnormal(rate_);
}

int ScratchScrubber::render(const dsp::SampleBuffer& buf, float* outL, float* outR, int frames) noexcept
{
    if (frames <= 0 || outL == nullptr || outR == nullptr)
        return 0;
    const bool is16 = buf.isInt16();
    const bool hasCh0 = is16 ? (buf.ch16[0] != nullptr) : (buf.ch[0] != nullptr);
    if (! active_ || buf.frames <= 0 || buf.channels < 1 || ! hasCh0)
    {
        std::memset(outL, 0, static_cast<std::size_t>(frames) * sizeof(float));
        std::memset(outR, 0, static_cast<std::size_t>(frames) * sizeof(float));
        return frames;
    }

    const bool stereo = buf.channels >= 2 && (is16 ? (buf.ch16[1] != nullptr) : (buf.ch[1] != nullptr));
    const std::int64_t maxIdx = buf.frames - 1;
    const double regStart = std::clamp(regionStart_, 0.0, static_cast<double>(maxIdx));
    const double regEnd = std::clamp(regionEnd_, regStart, static_cast<double>(buf.frames));
    const double loopLen = regEnd - regStart;
    const double maxNonLoop = std::max(regStart, regEnd - 1.0);
    const bool wantMute = (std::fabs(rate_) < kMuteRateThreshold) && ! contact_ && hold_;
    const float targetMute = wantMute ? 0.0f : 1.0f;

    auto wrapOrClamp = [&](double p) noexcept -> double {
        if (loop_)
            return wrapLoopPos(p, regStart, regEnd, loopLen);
        return std::clamp(p, regStart, maxNonLoop);
    };

    double pos = wrapOrClamp(positionFrames_);
    const double step = static_cast<double>(rate_);
    float mute = muteGain_;

    for (int i = 0; i < frames; ++i)
    {
        if (mute < targetMute)
            mute = std::min(targetMute, mute + muteStep_);
        else if (mute > targetMute)
            mute = std::max(targetMute, mute - muteStep_);

        const double clampedPos = std::clamp(pos, 0.0, static_cast<double>(maxIdx));
        const auto idx = static_cast<std::int64_t>(std::floor(clampedPos));
        const float x = static_cast<float>(clampedPos - static_cast<double>(idx));
        const float x2 = x * x;
        const float wm1 = ((-0.5f * x + 1.0f) * x - 0.5f) * x;
        const float w0 = (1.5f * x - 2.5f) * x2 + 1.0f;
        const float w1 = ((-1.5f * x + 2.0f) * x + 0.5f) * x;
        const float w2 = (0.5f * x - 0.5f) * x2;

        const std::int64_t im1 = std::clamp<std::int64_t>(idx - 1, 0, maxIdx);
        const std::int64_t i0 = std::clamp<std::int64_t>(idx, 0, maxIdx);
        const std::int64_t i1 = std::clamp<std::int64_t>(idx + 1, 0, maxIdx);
        const std::int64_t i2 = std::clamp<std::int64_t>(idx + 2, 0, maxIdx);

        float l = 0.0f;
        float r = 0.0f;
        if (is16)
        {
            const std::int16_t* s0 = buf.ch16[0];
            l = (wm1 * static_cast<float>(s0[im1]) + w0 * static_cast<float>(s0[i0])
                 + w1 * static_cast<float>(s0[i1]) + w2 * static_cast<float>(s0[i2]))
                * kInt16Scale;
            if (stereo)
            {
                const std::int16_t* s1 = buf.ch16[1];
                r = (wm1 * static_cast<float>(s1[im1]) + w0 * static_cast<float>(s1[i0])
                     + w1 * static_cast<float>(s1[i1]) + w2 * static_cast<float>(s1[i2]))
                    * kInt16Scale;
            }
            else
            {
                r = l;
            }
        }
        else
        {
            const float* s0 = buf.ch[0];
            l = wm1 * s0[im1] + w0 * s0[i0] + w1 * s0[i1] + w2 * s0[i2];
            if (stereo)
            {
                const float* s1 = buf.ch[1];
                r = wm1 * s1[im1] + w0 * s1[i0] + w1 * s1[i1] + w2 * s1[i2];
            }
            else
            {
                r = l;
            }
        }

        l *= mute;
        r *= mute;
        outL[i] = flushSubnormal(l);
        outR[i] = flushSubnormal(r);

        pos = wrapOrClamp(pos + step);
    }

    positionFrames_ = pos;
    muteGain_ = flushSubnormal(mute);
    return frames;
}
} // namespace dsp::stretch
