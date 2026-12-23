// MultiDelay — 6-algorithm studio stereo delay (DigitalStereo, PingPong, TapeWarm, BbdAnalog, DualTap, Diffused)
// with shared dual-bank preallocated workspace (<= 1.8 MiB @ 48 kHz) and click-free 448-frame (~10 ms) crossfade
// on runtime algorithm switching (ADR-TWL-02, PR-TWL-04C).
#pragma once

#include "base/Limits.h"
#include "dsp/DelayLine.h"
#include "fx/EffectBase.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace fx::effects
{
class MultiDelay final : public EffectBase
{
public:
    enum Option : int
    {
        kOptAlgo = 0, // "fx.multiDelay.type1": 0..5
        kOptSync = 1  // "fx.multiDelay.sync": 0 FREE, 1 SYNC
    };

    enum Algorithm : int
    {
        kDigitalStereo = 0,
        kPingPong = 1,
        kTapeWarm = 2,
        kBbdAnalog = 3,
        kDualTap = 4,
        kDiffused = 5,
        kAlgoCount
    };

    enum Telemetry : int
    {
        kTelDelayNorm = 0
    };

    static constexpr int kCrossfadeFrames = 448; // 7 blocks @ 64 frames (~10.16 ms @ 44.1 kHz, ~9.33 ms @ 48 kHz)
    static constexpr float kMaxDelayMs = 2000.0f;

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void retrigger() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext& ctx) noexcept override;
    int latencySamples() const noexcept override { return 0; }
    float telemetry(int which) const noexcept override;
    void fillTelemetry(EffectTelemetry& out) const noexcept override;

    std::size_t bytes() const noexcept { return bytes_; }
    std::size_t footprintBytes() const noexcept override { return bytes_; }
    int activeAlgorithm() const noexcept { return activeAlgo_; }
    int targetAlgorithm() const noexcept { return targetAlgo_; }
    bool crossfading() const noexcept { return fadeRemaining_ > 0; }
    int fadeRemaining() const noexcept { return fadeRemaining_; }
    float delayMs() const noexcept { return targetDelayMs_; }
    int delaySamples() const noexcept;

    static float freeMs(float value01) noexcept;
    static float syncMs(float value01, double bpm) noexcept;

private:
    static constexpr int kNumDiffusers = 4;

    struct AllPass
    {
        std::unique_ptr<float[]> bufL;
        std::unique_ptr<float[]> bufR;
        int lenL = 1;
        int lenR = 1;
        int idxL = 0;
        int idxR = 0;

        std::size_t prepare(int maxSamplesL, int maxSamplesR);
        void clear() noexcept;
        void processSample(float& l, float& r, float g) noexcept;
    };

    struct Bank
    {
        dsp::DelayLine delay;
        std::array<AllPass, kNumDiffusers> ap{};
        float lpfState[2]{};
        float lpf2State[2]{};
        float hpfState[2]{};
        float dcIn[2]{};
        float dcOut[2]{};
        float lfoPhaseL = 0.0f;
        float lfoPhaseR = 0.25f;
        float lfo2Phase = 0.0f;
        float delaySamplesCur = 441.0f;

        std::size_t prepare(int maxAge, double fs);
        void clear(float snapDelaySamples) noexcept;
    };

    void initDefaults() noexcept;
    float computeTargetDelaySamples(double bpm) noexcept;
    void processBank(Bank& bank, int algo, const float* inL, const float* inR, float* outL, float* outR, int n,
                     float targetDelaySamples, std::array<float, 8>& tapPeaks) noexcept;

    double fs_ = 44100.0;
    float p_[base::kKnobs]{490.0f / 1990.0f, 0.45f, 0.5f, 0.25f, 0.5f, 0.35f};
    float cur_[base::kKnobs]{490.0f / 1990.0f, 0.45f, 0.5f, 0.25f, 0.5f, 0.35f};
    int targetAlgo_ = kDigitalStereo;
    int activeAlgo_ = kDigitalStereo;
    int incomingAlgo_ = kDigitalStereo;
    int activeBank_ = 0;
    int fadeRemaining_ = 0;
    bool sync_ = false;

    int maxDelaySamples_ = 88200;
    float minDelaySamples_ = 44.0f;
    float maxSafeDelaySamples_ = 88200.0f;
    float targetDelayMs_ = 500.0f;
    float dcCoeff_ = 0.9985f;
    float tapeLpCoeff_ = 0.5f;
    float bbdLpCoeff_ = 0.25f;
    float diffLpCoeff_ = 0.6f;

    std::array<Bank, 2> banks_{};
    std::size_t bytes_ = 0;
    std::array<float, 8> tapLevels_{};

    alignas(16) float cleanL_[base::kBlockFrames]{};
    alignas(16) float cleanR_[base::kBlockFrames]{};
    alignas(16) float fadeBufL_[base::kBlockFrames]{};
    alignas(16) float fadeBufR_[base::kBlockFrames]{};
};
} // namespace fx::effects
