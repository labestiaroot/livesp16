// MasterLimiter — true 2 ms look-ahead brickwall master limiter with sliding-maximum deque,
// soft-clip stage, stereo link, program-dependent auto-release, and GR / RMS telemetry.
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

#include <cstdint>
#include <vector>

namespace fx::effects
{
class MasterLimiter final : public EffectBase
{
public:
    enum Option : int
    {
        kOptMode = 0 // "fx.masterLimiter.type1": 0 TRANSPARENT, 1 PUNCH, 2 CLIP+LIMIT
    };
    enum Telemetry : int
    {
        kTelGainReduction = 0, // normalized GR [0..1] (matches Compressor sign/scale)
        kTelRmsLevel = 1       // short-term RMS level [0..2]
    };
    static constexpr float kGrFullScaleDb = 24.0f;

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    int latencySamples() const noexcept override { return delaySamples_; }
    float telemetry(int which) const noexcept override;
    void fillTelemetry(EffectTelemetry& out) const noexcept override;

private:
    struct Deque
    {
        std::vector<float> val;
        std::vector<std::uint16_t> pos;
        int cap = 0;
        int head = 0;
        int tail = 0;
        int count = 0;

        void prepare(int capacity);
        void reset() noexcept;
        float pushAndMax(float v, std::uint16_t sampleIdx, std::uint16_t winLen) noexcept;
    };

    void clear() noexcept;
    void updateConstants() noexcept;

    double fs_ = 44100.0;
    float p_[base::kKnobs]{0.0f, 0.975f, 0.5f, 0.0f, 1.0f, 0.5f};
    int mode_ = 0;
    bool dirty_ = true;

    float gainTarget_ = 1.0f;
    float gainCur_ = 1.0f;
    float ceilLin_ = 0.96605088f;
    float attCoeff_ = 0.0f;
    float relFastCoeff_ = 0.99f;
    float relSlowCoeff_ = 0.998f;
    float rmsCoeff_ = 0.99f;

    float envL_ = 1.0f;
    float envR_ = 1.0f;
    float minGain_ = 1.0f;
    float rmsSq_ = 0.0f;
    float grActivity_ = 0.0f;

    int delaySamples_ = 88;
    int laLen_ = 89;
    int laPos_ = 0;
    std::uint16_t sampleCounter_ = 0;
    std::vector<float> laL_;
    std::vector<float> laR_;
    Deque dqL_{};
    Deque dqR_{};
};
} // namespace fx::effects
