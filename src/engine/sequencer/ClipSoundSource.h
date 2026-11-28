// Clip Sound Source (MC-707 style per-clip override with clickless 2-10 ms crossfade handover, INV-LTG-01).
//
// Each track can hold an InheritTrack source or a ClipOverride source; switching clips triggers a smooth equal-power
// / linear dual-source crossfade over [2..10 ms] on the audio thread with zero allocations.
#pragma once

#include "engine/EngineApi.h"

#include <array>
#include <cstdint>

namespace engine::sequencer
{
enum class SoundSourceMode : std::uint8_t
{
    InheritTrack = 0,
    ClipOverride
};

struct ClipSoundConfig
{
    SoundSourceMode mode = SoundSourceMode::InheritTrack;
    std::uint16_t presetIndex = 0;
    float gain = 1.0f;
    float pan = 0.0f;
    float cutoff01 = 1.0f;
    float send01 = 0.0f;
};

class ClipSoundSource
{
public:
    static constexpr float kMinCrossfadeMs = 2.0f;
    static constexpr float kMaxCrossfadeMs = 10.0f;

    void prepare(double sampleRate, float crossfadeMs = 5.0f) noexcept;
    void setCrossfadeMs(float ms) noexcept;
    float crossfadeMs() const noexcept { return fadeMs_; }

    // Requests switch to `cfg`; begins clickless 2-10 ms crossfade from outgoing to incoming clip source.
    void switchClip(int clipId, const ClipSoundConfig& cfg) noexcept;

    // Mixes outgoing (fading out) and incoming (fading in) stereo buffers into dstL/dstR.
    void mixHandover(const float* outgoingL, const float* outgoingR, const float* incomingL, const float* incomingR,
                     float* dstL, float* dstR, int frames = kBlockFrames) noexcept;

    bool crossfading() const noexcept { return fadeLeft_ > 0; }
    int activeClipId() const noexcept { return activeClipId_; }
    const ClipSoundConfig& activeConfig() const noexcept { return activeCfg_; }
    const ClipSoundConfig& outgoingConfig() const noexcept { return outgoingCfg_; }

private:
    double fs_ = 44100.0;
    float fadeMs_ = 5.0f;
    int fadeTotal_ = 221;
    int fadeLeft_ = 0;
    int activeClipId_ = 0;
    ClipSoundConfig activeCfg_{};
    ClipSoundConfig outgoingCfg_{};
};
} // namespace engine::sequencer
