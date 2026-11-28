// Clean-room MIT-style mastering & character FX suite (zero RT allocations, rt-lint = 0).
//
// Stages:
//   1. ConsoleTapeStage   — ToTape / PurestDrive-inspired asymmetric tape hysteresis, head bump & AD/DC HPF.
//   2. PressureCompStage  — Pressure-style stereo RMS/peak dynamics compressor with soft knee & parallel mix.
//   3. GalacticFdnStage   — 4x4 Hadamard Feedback Delay Network (FDN) reverb with fixed pre-allocated buffers.
//   4. SoftClipLimiter    — PurestDrive / ClipOnly-inspired soft-clipper + peak-guard limiter.
#pragma once

#include <array>
#include <cstdint>

namespace engine::fx::airwindows
{
enum class AirwindowsMode : std::uint8_t
{
    ConsoleTape = 0,
    PressureComp = 1,
    GalacticVerb = 2,
    SoftClipLimiter = 3,
    ChannelStrip = 4, // All 4 stages in series (each gated by its mix/drive)
    Count = 5
};

struct AirwindowsParams
{
    AirwindowsMode mode = AirwindowsMode::ChannelStrip;
    float tapeDrive = 0.25f;   // 0..1 Console/Tape saturation
    float tapeBump = 0.15f;    // 0..1 Low-end head-bump warmth
    float compAmount = 0.30f;  // 0..1 Pressure compression depth
    float compSpeed = 0.45f;   // 0..1 Release speed
    float reverbMix = 0.0f;    // 0..1 Galactic FDN wet mix
    float reverbSize = 0.55f;  // 0..1 FDN room size
    float reverbDamp = 0.35f;  // 0..1 HF damping
    float clipCeiling = 0.96f; // 0.1..1.0 SoftClip/Limiter ceiling
    float outputTrim = 1.0f;   // 0..2 linear output trim
};

class AirwindowsCoreFx
{
public:
    AirwindowsCoreFx() noexcept = default;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    void setParams(const AirwindowsParams& params) noexcept;
    void setParam(int index, float value) noexcept; // 0..9
    const AirwindowsParams& params() const noexcept { return params_; }

    void process(float* left, float* right, int frames) noexcept;
    int latencySamples() const noexcept { return 0; }
    float gainReductionDb() const noexcept { return gainReductionDb_; }

private:
    static constexpr int kFdnLines = 4;
    static constexpr int kMaxDelaySamples = 4096; // covers up to 96 kHz with prime FDN taps

    static float clamp01(float v) noexcept { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
    static float flushDenormal(float v) noexcept { return (v > -1.0e-18f && v < 1.0e-18f) ? 0.0f : v; }
    static float fastTanh(float x) noexcept;

    void processTape(float& l, float& r) noexcept;
    void processComp(float& l, float& r) noexcept;
    void processFdn(float& l, float& r) noexcept;
    void processLimiter(float& l, float& r) noexcept;

    double sampleRate_ = 44100.0;
    float invSampleRate_ = 1.0f / 44100.0f;
    AirwindowsParams params_{};

    // Console / Tape state
    float tapePrevL_ = 0.0f, tapePrevR_ = 0.0f;
    float bumpL_ = 0.0f, bumpR_ = 0.0f;
    float dcInL_ = 0.0f, dcOutL_ = 0.0f;
    float dcInR_ = 0.0f, dcOutR_ = 0.0f;

    // Pressure compressor state
    float compEnv_ = 0.0f;
    float compGain_ = 1.0f;
    float gainReductionDb_ = 0.0f;

    // Galactic 4x4 Hadamard FDN state (fixed zero-alloc storage)
    std::array<std::array<float, kMaxDelaySamples>, kFdnLines> fdnBuf_{};
    std::array<int, kFdnLines> fdnWrite_{};
    std::array<int, kFdnLines> fdnLengths_{1103, 1487, 1933, 2411};
    std::array<float, kFdnLines> fdnLp_{};
    float fdnLfoPhase_ = 0.0f;

    // SoftClip / Limiter state
    float limEnv_ = 0.0f;
    float prevOutL_ = 0.0f, prevOutR_ = 0.0f;
};
} // namespace engine::fx::airwindows
