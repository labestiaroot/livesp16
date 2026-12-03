// Bidirectional scratch/scrub sample reader (C28 — Touch Strip SCRATCH mode, Velocity and Direct laws).
// Real-time safe: fixed-size POD state, noexcept, zero allocations, zero locks, subnormal-flushed outputs.
#pragma once

#include "dsp/SampleBuffer.h"

#include <cstdint>

namespace dsp::stretch
{
enum class ScrubLaw : std::uint8_t
{
    Velocity = 0,
    Direct = 1
};

class ScratchScrubber
{
public:
    void prepare(double sampleRate) noexcept;
    void reset(double startFrame, double regionStart, double regionEnd, bool loop) noexcept;
    void deactivate() noexcept;

    void updateStrip(float pos01, bool contact, bool hold, ScrubLaw law) noexcept;
    int render(const dsp::SampleBuffer& buf, float* outL, float* outR, int frames) noexcept;

    double positionFrames() const noexcept { return positionFrames_; }
    float currentRate() const noexcept { return rate_; }
    bool active() const noexcept { return active_; }
    void setLoop(bool loop) noexcept { loop_ = loop; }

private:
    double sampleRate_ = 44100.0;
    double positionFrames_ = 0.0;
    double regionStart_ = 0.0;
    double regionEnd_ = 1.0;
    float prevPos01_ = 0.0f;
    float rate_ = 0.0f;
    float targetRate_ = 0.0f;
    float muteGain_ = 1.0f;
    float muteStep_ = 1.0f / 88.0f;
    float smoothAlpha_ = 0.07f;
    bool active_ = false;
    bool loop_ = false;
    bool contact_ = false;
    bool hold_ = false;
    bool hasPrevPos_ = false;
};
} // namespace dsp::stretch
