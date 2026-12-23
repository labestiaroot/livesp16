// AutoFilter — ZDF TPT SVF (12 dB LP/HP/BP/Notch) + 4-pole ZDF Ladder (24 dB) with sidechain envelope follower
// and phase-continuous / tempo-syncable LFO (Sine 25%/60%, Tri 50%, S&H 50%).
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

#include <cstdint>

namespace fx::effects
{
class AutoFilter final : public EffectBase
{
public:
    enum Option : int
    {
        kOptTopology = 0, // "fx.autoFilter.type1": 0 LP12, 1 HP12, 2 BP12, 3 NOTCH, 4 LADDER 24
        kOptLfo = 1,      // "fx.autoFilter.type2": 0 OFF, 1 SINE 25%, 2 SINE 60%, 3 TRI 50%, 4 S&H 50%
        kOptSync = 2      // "fx.autoFilter.sync": 0 FREE, 1 SYNC
    };
    enum Telemetry : int
    {
        kTelCutoffNorm = 0 // normalized modulated cutoff [0..1]
    };

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void retrigger() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext& ctx) noexcept override;
    int latencySamples() const noexcept override { return 0; }
    float telemetry(int which) const noexcept override;
    void fillTelemetry(EffectTelemetry& out) const noexcept override;

private:
    void clear() noexcept;
    void zeroFilterState() noexcept;

    double fs_ = 44100.0;
    float p_[base::kKnobs]{0.926f, 0.0f, 0.0f, 0.5f, 99.0f / 999.0f, 1.0f};
    float cur_[base::kKnobs]{0.926f, 0.0f, 0.0f, 0.5f, 99.0f / 999.0f, 1.0f};
    int topo_ = 0;
    int prevTopo_ = 0;
    int lfoMode_ = 0;
    bool sync_ = false;

    float env_ = 0.0f;
    float envAtt_ = 0.0f;
    float envRel_ = 0.0f;
    float lfoPhase_ = 0.0f;
    std::uint32_t shRng_ = 0x5EED1600u;
    float shVal_ = 0.0f;
    float normCutoff_ = 0.926f;
    float scPeak_ = 0.0f;

    // ZDF SVF state (L/R)
    float ic1_[2]{};
    float ic2_[2]{};
    // 4-pole ZDF Ladder state (stage 0..3, L/R)
    float ladder_[4][2]{};
};
} // namespace fx::effects
