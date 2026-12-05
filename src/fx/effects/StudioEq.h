// StudioEq — 3-band TPT SVF EQ (Low Shelf, Mid Peak, High Shelf @ 4 kHz) + 12/24 dB/oct Low Cut + Stereo/M-S mode.
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

namespace fx::effects
{
class StudioEq final : public EffectBase
{
public:
    enum Option : int
    {
        kOptChannelMode = 0, // "fx.studioEq.type1": 0 STEREO, 1 MID/SIDE
        kOptLowCut = 1       // "fx.studioEq.type2": 0 OFF, 1 12 dB, 2 24 dB
    };

    struct TptStage
    {
        float a1 = 1.0f, a2 = 0.0f, a3 = 0.0f;
        float m0 = 1.0f, m1 = 0.0f, m2 = 0.0f;
        float ic1[2]{}, ic2[2]{};

        void zero() noexcept;
        void setLowShelf(double fs, double fc, double q, double gainDb) noexcept;
        void setPeak(double fs, double fc, double q, double gainDb) noexcept;
        void setHighShelf(double fs, double fc, double q, double gainDb) noexcept;
        void setHighPass(double fs, double fc, double q) noexcept;
        void processChannel(int ch, float* x, int n) noexcept;
        void processStereo(float* l, float* r, int n) noexcept;
    };

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    int latencySamples() const noexcept override { return 0; }

private:
    void clear() noexcept;
    void updateCoeffs(const float* params) noexcept;

    double fs_ = 44100.0;
    float p_[base::kKnobs]{0.5f, 0.493f, 0.477f, 0.5f, 0.343f, 0.5f};
    float cur_[base::kKnobs]{0.5f, 0.493f, 0.477f, 0.5f, 0.343f, 0.5f};
    int chMode_ = 0;
    int prevChMode_ = 0;
    int lowCut_ = 0;
    int prevLowCut_ = 0;

    TptStage hpf1_{};
    TptStage hpf2_{};
    TptStage low_{};
    TptStage mid_{};
    TptStage high_{};
};
} // namespace fx::effects
