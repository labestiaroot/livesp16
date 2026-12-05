// Utility — gain, M/S width, bass mono, stereo balance, 10 Hz DC blocker, output trim, and phase invert.
#pragma once

#include "base/Limits.h"
#include "dsp/Filters.h"
#include "fx/EffectBase.h"

namespace fx::effects
{
class Utility final : public EffectBase
{
public:
    enum Option : int
    {
        kOptPhase = 0,    // "fx.utility.type1": 0 NORM, 1 INV L, 2 INV R, 3 INV LR
        kOptBassMono = 1  // "fx.utility.type2": 0 OFF, 1 ON
    };
    enum Telemetry : int
    {
        kTelOutputPeak = 0,
        kTelInputPeak = 1
    };

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    int latencySamples() const noexcept override { return 0; }
    float telemetry(int which) const noexcept override;

private:
    struct Targets
    {
        float inGain = 1.0f;
        float width = 1.0f;
        float outL = 1.0f;
        float outR = 1.0f;
        float bassHz = 120.0f;
        bool dcOn = false;
    };

    void clear() noexcept;
    Targets computeTargets() const noexcept;

    double fs_ = 44100.0;
    float p_[base::kKnobs]{5.0f / 7.0f, 0.5f, 0.35f, 0.5f, 0.0f, 0.5f};
    int phaseMode_ = 0;
    bool bassMono_ = false;
    bool prevBassMono_ = false;
    bool prevDcOn_ = false;

    float inGainCur_ = 1.0f;
    float widthCur_ = 1.0f;
    float outLCur_ = 1.0f;
    float outRCur_ = 1.0f;
    float lastBassHz_ = 120.0f;

    float inPeak_ = 0.0f;
    float outPeak_ = 0.0f;

    dsp::Svf bassSvf_{};
    dsp::Hpf1 dcHpf_{};
};
} // namespace fx::effects
