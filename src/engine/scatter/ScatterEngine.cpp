#include "engine/scatter/ScatterEngine.h"

#include <algorithm>
#include <cmath>

namespace engine::scatter
{
void ScatterEngine::prepare(double sampleRate, int) noexcept
{
    fs_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    fadeTotal_ = std::max(1, static_cast<int>(std::llround(0.002 * fs_))); // 2 ms phase-locked return crossfade
    ringFrames_ = kMaxRingFrames;
    ringL_.assign(static_cast<std::size_t>(ringFrames_), 0.0f);
    ringR_.assign(static_cast<std::size_t>(ringFrames_), 0.0f);
    reset();
}

void ScatterEngine::reset() noexcept
{
    std::fill(ringL_.begin(), ringL_.end(), 0.0f);
    std::fill(ringR_.begin(), ringR_.end(), 0.0f);
    writePos_ = 0;
    absFrame_ = 0;
    active_ = false;
    hold_ = false;
    triggerFrame_ = 0;
    playCursor_ = 0.0;
    crossfadeLeft_ = 0;
}

void ScatterEngine::setPad(int pad0to15, bool pressed, bool hold) noexcept
{
    if (pad0to15 < 0 || pad0to15 >= 16)
        return;
    pattern_ = static_cast<ScatterPattern>(pad0to15);
    hold_ = hold;
    const bool wantActive = pressed || hold_;
    if (wantActive && ! active_)
    {
        active_ = true;
        triggerFrame_ = absFrame_;
        playCursor_ = 0.0;
        crossfadeLeft_ = fadeTotal_;
    }
    else if (! wantActive && active_)
    {
        active_ = false;
        crossfadeLeft_ = fadeTotal_;
    }
}

void ScatterEngine::setDepth(float depth01) noexcept
{
    depth_ = std::isfinite(depth01) ? std::clamp(depth01, 0.0f, 1.0f) : 1.0f;
}

void ScatterEngine::setTempo(double bpm) noexcept
{
    if (std::isfinite(bpm) && bpm > 0.0)
        bpm_ = std::clamp(bpm, 40.0, 220.0);
}

int ScatterEngine::sliceLengthSamples(double bpm) const noexcept
{
    const double safeBpm = std::clamp(std::isfinite(bpm) && bpm > 0.0 ? bpm : bpm_, 40.0, 220.0);
    const double beatSamples = (60.0 / safeBpm) * fs_;
    double beats = 0.25; // 1/16 note
    switch (pattern_)
    {
    case ScatterPattern::Stutter8th:
    case ScatterPattern::Reverse8th:
        beats = 0.5;
        break;
    case ScatterPattern::Stutter16th:
    case ScatterPattern::Reverse16th:
    case ScatterPattern::ShuffleFwdBack:
    case ScatterPattern::GateChop:
    case ScatterPattern::PitchUp:
    case ScatterPattern::PitchDown:
    case ScatterPattern::SwingStutter:
        beats = 0.25;
        break;
    case ScatterPattern::Stutter32nd:
        beats = 0.125;
        break;
    case ScatterPattern::Triplet16:
        beats = 1.0 / 6.0;
        break;
    case ScatterPattern::GranularFreeze:
        beats = 0.0625;
        break;
    case ScatterPattern::TapeStop:
    case ScatterPattern::HalfTime:
        beats = 1.0;
        break;
    case ScatterPattern::RollAccel:
    case ScatterPattern::DoubleTime:
        beats = 0.25;
        break;
    case ScatterPattern::Count:
        break;
    }
    const double scale = 1.0 - 0.5 * static_cast<double>(1.0f - depth_);
    return std::clamp(static_cast<int>(std::llround(beatSamples * beats * scale)), 64, ringFrames_ / 2);
}

void ScatterEngine::process(float* l, float* r, int frames, double bpm, bool playing) noexcept
{
    if (l == nullptr || r == nullptr || frames <= 0 || ringL_.empty())
        return;
    (void)playing;
    setTempo(bpm);
    const int sliceLen = sliceLengthSamples(bpm_);
    const float invFade = 1.0f / static_cast<float>(fadeTotal_);

    for (int i = 0; i < frames; ++i)
    {
        const float dryL = l[i];
        const float dryR = r[i];
        // Continuous background capture (phase-locked).
        ringL_[static_cast<std::size_t>(writePos_)] = dryL;
        ringR_[static_cast<std::size_t>(writePos_)] = dryR;

        if (active_ || crossfadeLeft_ > 0)
        {
            const int anchorWrite =
                (writePos_ - static_cast<int>((absFrame_ - triggerFrame_) % static_cast<std::uint64_t>(ringFrames_)) +
                 ringFrames_) %
                ringFrames_;
            const int sliceStart = (anchorWrite - sliceLen + ringFrames_) % ringFrames_;

            double step = 1.0;
            bool reverse = false;
            float gate = 1.0f;
            switch (pattern_)
            {
            case ScatterPattern::Reverse8th:
            case ScatterPattern::Reverse16th:
                reverse = true;
                break;
            case ScatterPattern::ShuffleFwdBack:
                reverse = ((static_cast<int>(absFrame_ - triggerFrame_) / sliceLen) & 1) != 0;
                break;
            case ScatterPattern::GateChop:
                gate = (static_cast<int>(playCursor_) < (sliceLen * 3) / 5) ? 1.0f : 0.0f;
                break;
            case ScatterPattern::TapeStop:
                step = std::max(0.05, 1.0 - static_cast<double>(absFrame_ - triggerFrame_) / (sliceLen * 2.0));
                break;
            case ScatterPattern::PitchUp:
                step = 1.498307;
                break; // +7 st
            case ScatterPattern::PitchDown:
                step = 0.749154;
                break; // -5 st
            case ScatterPattern::HalfTime:
                step = 0.5;
                break;
            case ScatterPattern::DoubleTime:
                step = 2.0;
                break;
            default:
                break;
            }

            const double localPos = reverse ? (static_cast<double>(sliceLen - 1) - playCursor_) : playCursor_;
            const int idx0 =
                (sliceStart + ((static_cast<int>(std::floor(localPos)) % sliceLen + sliceLen) % sliceLen)) %
                ringFrames_;
            const float wetL = ringL_[static_cast<std::size_t>(idx0)] * gate;
            const float wetR = ringR_[static_cast<std::size_t>(idx0)] * gate;

            playCursor_ += step;
            if (playCursor_ >= static_cast<double>(sliceLen))
                playCursor_ -= static_cast<double>(sliceLen);

            if (active_)
            {
                float wetMix = 1.0f;
                if (crossfadeLeft_ > 0)
                    wetMix = 1.0f - static_cast<float>(crossfadeLeft_--) * invFade;
                l[i] = dryL * (1.0f - wetMix) + wetL * wetMix;
                r[i] = dryR * (1.0f - wetMix) + wetR * wetMix;
            }
            else
            {
                // Phase-locked return crossfade back to dry live stream at exact absFrame_.
                const float wetMix = static_cast<float>(crossfadeLeft_--) * invFade;
                l[i] = dryL * (1.0f - wetMix) + wetL * wetMix;
                r[i] = dryR * (1.0f - wetMix) + wetR * wetMix;
            }
        }

        writePos_ = (writePos_ + 1) % ringFrames_;
        ++absFrame_;
    }
}
} // namespace engine::scatter
