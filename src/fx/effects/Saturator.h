// Saturator — drive, tilt tone EQ, output trim, bias, pre-drive HPF, 5 waveshaping curves,
// 10 Hz post DC blocker, and causal minimum-latency 2x polyphase half-band FIR (F32x4 non-fused).
#pragma once

#include "base/Limits.h"
#include "dsp/Filters.h"
#include "dsp/kernels/halfband_2x.h"
#include "fx/EffectBase.h"

namespace fx::effects
{
class Saturator final : public EffectBase
{
public:
    enum Option : int
    {
        kOptCurve = 0,       // "fx.saturator.type1": 0 SOFT CLIP, 1 TAPE, 2 TUBE, 3 WAVEFOLD, 4 DIGITAL
        kOptOversampling = 1 // "fx.saturator.type2": 0 1X, 1 2X
    };
    static constexpr int kEvenTaps = dsp::halfband::kEvenTaps; // 8
    static constexpr int kLatency = dsp::halfband::kLatency;     // 7

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext& ctx) noexcept override;
    void processScalar(float* left, float* right, const ProcessContext& ctx) noexcept;
    void processVector(float* left, float* right, const ProcessContext& ctx) noexcept;
    int latencySamples() const noexcept override { return oversample_ != 0 ? dsp::halfband::kLatency : 0; }

private:
    template <bool Vec> void run(float* left, float* right) noexcept;
    void clear() noexcept;
    void zeroHistory() noexcept;
    void updateFilters() noexcept;

    double fs_ = 44100.0;
    float p_[base::kKnobs]{0.0f, 0.5f, 0.8f, 0.5f, 0.0f, 1.0f};
    int curve_ = 0;
    int oversample_ = 0;
    int prevOversample_ = 0;

    float lastTone_ = 0.5f;
    float lastLowCut_ = 0.0f;
    float toneLowG_ = 1.0f;
    float toneHighG_ = 1.0f;

    float driveCur_ = 1.0f;
    float biasCur_ = 0.0f;
    float trimCur_ = 1.0f;

    dsp::Svf lowCutHpf_{};
    dsp::OnePole tiltSplit_{};
    dsp::Hpf1 dcHpf_{};

    // Causal 2x polyphase half-band history (L/R), see dsp::halfband:
    // upHist: kLatency (= 7) previous input samples
    // downEvenHist: kLatency (= 7) previous shaped even-branch samples
    // downOddHist: kLatency (= 7) previous shaped odd-branch samples
    alignas(16) float upHist_[2][dsp::halfband::kLatency + base::kBlockFrames]{};
    alignas(16) float downEvenHist_[2][dsp::halfband::kLatency + base::kBlockFrames]{};
    alignas(16) float downOddHist_[2][dsp::halfband::kLatency + base::kBlockFrames]{};
};
} // namespace fx::effects
