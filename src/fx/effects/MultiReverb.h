// MultiReverb ("multiReverb"): 6-algorithm studio stereo reverb with zero-alloc RT processing,
// <= 1.0 MiB preallocated workspace at 48 kHz, and click-free 448-frame (~10 ms) dual-bank crossfade
// on algorithm switches.
//
// Algorithms (option "fx.multiReverb.type1", indices 0..5):
//   0: Hall            - broad prime FDN8, wide early reflections, 4-stage diffusion, warm damping
//   1: Room            - tight early reflections, compact FDN8, 2-stage light diffusion, faster decay
//   2: Plate           - instant onset, dense 4-stage diffusion, bright damping, wide stereo image
//   3: Chamber         - asymmetric alt-polarity ER cluster, 3-stage diffusion, mid-focus peaking EQ
//   4: Shimmer         - lush FDN8 + preallocated +12 st dual-head granular pitch-shifter in feedback loop
//   5: SpringNonLinear - 6-stage short dispersion allpass chirp + soft saturation + flutter + NL envelope
#pragma once

#include "base/Limits.h"
#include "dsp/kernels/reverb_kernels.h"
#include "fx/EffectBase.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace fx::effects
{
class MultiReverb final : public EffectBase
{
public:
    enum Option : int
    {
        kOptAlgorithm = 0 // "fx.multiReverb.type1": 0..5
    };

    enum Algorithm : int
    {
        kHall = 0,
        kRoom = 1,
        kPlate = 2,
        kChamber = 3,
        kShimmer = 4,
        kSpringNonLinear = 5,
        kAlgoCount = 6
    };

    static constexpr int kLines = dsp::reverb::Fdn8::kLines;
    static constexpr int kDiffusers = 4;
    static constexpr int kErTaps = 6;
    static constexpr int kSpringStages = 6;
    static constexpr int kCrossfadeFrames = 448; // 7 blocks @ 64 frames (~10.16 ms @ 44.1 kHz, 9.33 ms @ 48 kHz)
    static constexpr float kMinDecaySec = 0.05f;
    static constexpr float kMaxDecaySec = 30.0f;
    static constexpr float kMaxShimmerFeedback = 0.92f;
    static constexpr float kSleepLevel = dsp::reverb::kSleepLevel; // -120 dBFS internal tail floor (canonical dsp::reverb)
    static constexpr float kWakeLevel = dsp::reverb::kWakeLevel; // -140 dBFS wake threshold (canonical dsp::reverb)

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    int latencySamples() const noexcept override { return 0; }

    // Parameter laws (also used by knobs/MultiReverb.cpp formatters & tests).
    static float decaySeconds(float v) noexcept;
    static float preDelayMs(float v) noexcept;
    static float dampingHz(float v, double fs) noexcept;
    static float shimmerFeedback(float mod01) noexcept;

    // Introspection & budget metrics.
    std::size_t bytes() const noexcept { return bytes_; }
    std::size_t footprintBytes() const noexcept override { return bytes_; }
    int tailHoldoutBlocks() const noexcept { return quietNeeded_; }
    bool sleeping() const noexcept { return sleeping_; }
    int activeAlgorithm() const noexcept { return activeAlgo_; }
    int targetAlgorithm() const noexcept { return targetAlgo_; }
    bool crossfading() const noexcept { return xfadePos_ < kCrossfadeFrames; }

private:
    struct VarAllPass
    {
        std::size_t prepare(int maxDelay);
        void configure(int delaySamples, float g) noexcept;
        void clear() noexcept { ring.clear(); }
        void process(float* x, int n) noexcept;

        dsp::reverb::Ring ring;
        int maxDelay = dsp::reverb::kMaxN + 1;
        int delay = dsp::reverb::kMaxN + 1;
        float g = 0.0f;
    };

    struct ShortAllPass
    {
        std::size_t prepare(int capSamples);
        void configure(int delaySamples, float g) noexcept;
        void clear() noexcept
        {
            w = 0;
            fill = 0;
        }
        float processSample(float x) noexcept;

        std::unique_ptr<float[]> buf;
        int cap = 8;
        int delay = 1;
        int w = 0;
        int fill = 0;
        float g = 0.0f;
    };

    struct ShimmerShifter
    {
        std::size_t prepare(int capPow2);
        void clear() noexcept;
        void process(const float* inL, const float* inR, float* outL, float* outR, int n) noexcept;

        std::unique_ptr<float[]> bufL;
        std::unique_ptr<float[]> bufR;
        int cap = 4096;
        int mask = 4095;
        int win = 2048;
        int w = 0;
        int fill = 0;
        float phA = 0.0f;
        float invWin = 1.0f / 2048.0f;
        float lpStateL = 0.0f;
        float lpStateR = 0.0f;
        float hpX1L = 0.0f, hpY1L = 0.0f;
        float hpX1R = 0.0f, hpY1R = 0.0f;
    };

    struct Bank
    {
        std::size_t prepare(double fs, float spm, const float (&maxFdnDelay)[kLines]);
        void clear() noexcept;
        void configure(int algo, double fs, float spm, const float (&p)[base::kKnobs], bool snap) noexcept;
        void updateControls(double fs, float spm, const float (&p)[base::kKnobs], bool snap) noexcept;
        void updateCoefficients(bool snap) noexcept;
        void process(const float* inL, const float* inR, float* outL, float* outR, float spm) noexcept;

        int algo = kHall;
        float lastP[base::kKnobs]{-1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f};

        // Input bandwidth & mid-focus biquad (Chamber)
        float hpA = 0.0f;
        float lpC = 1.0f;
        float hpX[2]{}, hpY[2]{}, lpY[2]{};
        float midB0 = 1.0f, midB1 = 0.0f, midB2 = 0.0f, midA1 = 0.0f, midA2 = 0.0f;
        float midX1[2]{}, midX2[2]{}, midY1[2]{}, midY2[2]{};

        // Early reflections
        dsp::reverb::Ring erL, erR;
        int erTapAge[kErTaps]{};
        float erTapGainL[kErTaps]{};
        float erTapGainR[kErTaps]{};
        float erGain = 0.0f;

        // Input diffusers
        VarAllPass apL[kDiffusers], apR[kDiffusers];
        int activeDiffusers = kDiffusers;

        // Spring dispersion cascade
        ShortAllPass springL[kSpringStages], springR[kSpringStages];

        // Late FDN8
        dsp::reverb::Fdn8 fdn;
        float dMax[kLines]{};
        float dCur[kLines]{}, dTgt[kLines]{}, dStart[kLines]{};
        float glide = 1.0f, glideStep = 1.0f;
        float aCur[kLines]{}, bCur[kLines]{}, aTgt[kLines]{}, bTgt[kLines]{};
        bool coefMoving = false;
        dsp::reverb::BlockSine lfo[kLines / 2];
        float mod[kLines]{};
        float depth = 0.0f;

        // Shimmer pitch-shifter & feedback memory
        ShimmerShifter shimmer;
        float fbL[base::kBlockFrames]{};
        float fbR[base::kBlockFrames]{};
        float shimmerMix = 0.0f;
        float shimmerFbGain = 0.0f;

        // Spring nonlinear state
        float nlDrive = 0.0f;
        float nlEnv = 0.0f;
        float nlAtt = 0.0f;
        float nlRel = 0.0f;

        // Gains & stereo width
        float inGain = 0.2f;
        float outGain = 1.0f;
        float width = 1.0f;
    };

    void clearState() noexcept;
    void beginCrossfade(int newAlgo) noexcept;
    void updateQuietNeeded() noexcept;
    void updatePreDelay(bool snap) noexcept;

    double fs_ = 44100.0;
    float spm_ = 44.1f;
    float p_[base::kKnobs]{0.50f, 0.05f, 0.35f, 0.50f, 0.45f, 0.30f};
    float lastPreDelay_ = -1.0f;

    // Shared pre-delay
    dsp::reverb::Ring pdL_, pdR_;
    float pdCur_ = 0.0f, pdTgt_ = 0.0f, pdStart_ = 0.0f, pdProg_ = 1.0f, pdStep_ = 1.0f;

    // Dual banks for click-free 448-frame algorithm crossfade
    Bank bank_[2];
    int activeBank_ = 0;
    int activeAlgo_ = kHall;
    int targetAlgo_ = kHall;
    int xfadePos_ = kCrossfadeFrames;

    // Sleep state
    int quiet_ = 0;
    int quietNeeded_ = 64;
    bool sleeping_ = false;
    std::size_t bytes_ = 0;
};

extern const EffectDescriptor kMultiReverbEffect;
} // namespace fx::effects
