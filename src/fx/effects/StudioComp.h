// StudioComp — stereo/sidechain studio compressor with Peak/RMS/Opto detection, 6 dB soft knee,
// optional 90/180 Hz sidechain HPF or Listen, and pre-allocated 2 ms look-ahead.
#pragma once

#include "base/Limits.h"
#include "dsp/Filters.h"
#include "fx/EffectBase.h"

#include <vector>

namespace fx::effects
{
class StudioComp final : public EffectBase
{
public:
    enum Option : int
    {
        kOptMode = 0,     // "fx.studioComp.type1": 0 PEAK, 1 RMS, 2 OPTO
        kOptScFilter = 1, // "fx.studioComp.type2": 0 OFF, 1 HPF 90, 2 HPF 180, 3 LISTEN
        kOptLookAhead = 2 // "fx.studioComp.lookAhead": 0 OFF, 1 ON
    };
    enum Telemetry : int
    {
        kTelGainReduction = 0, // 0 = none .. 1 = kGrFullScaleDb (matches Compressor)
        kTelOutput = 1,
        kTelInputL = 2,
        kTelInputR = 3,
        kTelMinGain = 4
    };
    static constexpr float kGrFullScaleDb = 24.0f;

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext& ctx) noexcept override;
    int latencySamples() const noexcept override;
    float telemetry(int which) const noexcept override;
    void fillTelemetry(EffectTelemetry& out) const noexcept override;

private:
    void clear() noexcept;
    void updateConstants() noexcept;

    double fs_ = 44100.0;
    float p_[base::kKnobs]{1.0f, 3.0f / 19.0f, 2.0f / 3.0f, 0.5f, 0.0f, 1.0f};
    int mode_ = 0;
    int scFilter_ = 0;
    int prevScFilter_ = 0;
    bool lookAhead_ = false;
    bool prevLookAhead_ = false;
    bool dirty_ = true;

    float thrDb_ = 0.0f;
    float invRatio_ = 0.25f;
    float attCoeff_ = 0.0f;
    float relCoeff_ = 0.0f;
    float relSlowCoeff_ = 0.0f;
    float rmsCoeff_ = 0.0f;
    float makeupTarget_ = 1.0f;
    float makeupCur_ = 1.0f;

    float rmsSq_ = 0.0f;
    float grDb_ = 0.0f;
    float minGain_ = 1.0f;
    float inPeakL_ = 0.0f;
    float inPeakR_ = 0.0f;
    float outPeak_ = 0.0f;
    float scLevel_ = 0.0f;
    bool scActive_ = false;

    dsp::Svf scHpf_{};
    std::vector<float> laL_;
    std::vector<float> laR_;
    int delaySamples_ = 88;
    int laLen_ = 89;
    int laPos_ = 0;
};
} // namespace fx::effects
