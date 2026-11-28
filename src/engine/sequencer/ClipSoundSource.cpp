#include "engine/sequencer/ClipSoundSource.h"

#include <algorithm>
#include <cmath>

namespace engine::sequencer
{
void ClipSoundSource::prepare(double sampleRate, float crossfadeMs) noexcept
{
    fs_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    setCrossfadeMs(crossfadeMs);
    fadeLeft_ = 0;
    activeClipId_ = 0;
    activeCfg_ = {};
    outgoingCfg_ = {};
}

void ClipSoundSource::setCrossfadeMs(float ms) noexcept
{
    fadeMs_ = std::clamp(std::isfinite(ms) ? ms : 5.0f, kMinCrossfadeMs, kMaxCrossfadeMs);
    fadeTotal_ = std::max(1, static_cast<int>(std::llround(static_cast<double>(fadeMs_) * 0.001 * fs_)));
}

void ClipSoundSource::switchClip(int clipId, const ClipSoundConfig& cfg) noexcept
{
    if (clipId == activeClipId_ && cfg.mode == activeCfg_.mode && cfg.presetIndex == activeCfg_.presetIndex)
    {
        activeCfg_ = cfg;
        return;
    }
    outgoingCfg_ = activeCfg_;
    activeCfg_ = cfg;
    activeClipId_ = clipId;
    fadeLeft_ = fadeTotal_;
}

void ClipSoundSource::mixHandover(const float* outgoingL, const float* outgoingR, const float* incomingL,
                                  const float* incomingR, float* dstL, float* dstR, int frames) noexcept
{
    const int n = std::clamp(frames, 0, kBlockFrames);
    if (n <= 0 || dstL == nullptr || dstR == nullptr)
        return;

    const float inG = std::max(0.0f, activeCfg_.gain);
    if (fadeLeft_ <= 0)
    {
        for (int i = 0; i < n; ++i)
        {
            dstL[i] = incomingL != nullptr ? incomingL[i] * inG : 0.0f;
            dstR[i] = incomingR != nullptr ? incomingR[i] * inG : 0.0f;
        }
        return;
    }

    const float outG = std::max(0.0f, outgoingCfg_.gain);
    const float invTotal = 1.0f / static_cast<float>(fadeTotal_);
    for (int i = 0; i < n; ++i)
    {
        const float rem = fadeLeft_ > 0 ? static_cast<float>(fadeLeft_--) * invTotal : 0.0f;
        const float gOut = rem * outG;
        const float gIn = (1.0f - rem) * inG;
        const float ol = outgoingL != nullptr ? outgoingL[i] * gOut : 0.0f;
        const float or_ = outgoingR != nullptr ? outgoingR[i] * gOut : 0.0f;
        const float il = incomingL != nullptr ? incomingL[i] * gIn : 0.0f;
        const float ir = incomingR != nullptr ? incomingR[i] * gIn : 0.0f;
        dstL[i] = ol + il;
        dstR[i] = or_ + ir;
    }
}
} // namespace engine::sequencer
