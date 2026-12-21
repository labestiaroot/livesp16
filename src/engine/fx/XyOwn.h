// XY FX's own effects (ported from DriftOS with Hybrid On-Demand memory contract, ADR-DSP-LIFECYCLE §6.2):
//
//   NOISE SWEEP  white or pink noise through a resonant high- or band-pass (generator)
//   SYNTH SWEEP  supersaw / saw / square through a resonant low-pass (generator)
//   BEAT REPEAT  (XyFx hybrid history ring) repeats a slice from the nearest beat
//   GATE         trance gate on the transport's grid (stateless, 0 B)
//   TAPE STOP    (XyFx hybrid history ring) slows to a stop
//   ECHO OUT     echo capture + fade (on-demand echo tank)
//   SPIRAL       high-passed feedback echo (on-demand echo tank)
//   PING-PONG    stereo cross-feedback echo (on-demand echo tank)
//
// Real-time: process() and start() never allocate or lock. Echo tank and room reverb buffers are allocated
// off-RT on demand (0 B when unused).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace engine::fxbank
{
enum class XyOwn : std::uint8_t
{
    None,
    Looper,
    NoiseSweep,
    Synth,
    Repeat,
    Gate,
    TapeStop,
    EchoOut,
    Spiral,
    PingPong
};

inline constexpr double kRepeatBeats[] = {1.0, 0.5, 0.25, 0.125, 0.0625};
inline constexpr std::string_view kRepeatLabels[] = {"1/4", "1/8", "1/16", "1/32", "1/64"};
inline constexpr double kEchoBeats[] = {0.125, 0.25, 0.5, 0.75, 1.0};
inline constexpr std::string_view kEchoLabels[] = {"1/8 BEAT", "1/4 BEAT", "1/2 BEAT", "3/4 BEAT", "1 BEAT"};
template <std::size_t N> constexpr int stepOf(float v) noexcept
{
    if (! (v >= 0.0f))
        return 0;
    if (v >= 1.0f)
        return static_cast<int>(N) - 1;
    const int i = static_cast<int>(v * static_cast<float>(N));
    return i < 0 ? 0 : (i >= static_cast<int>(N) ? static_cast<int>(N) - 1 : i);
}
inline constexpr float kTapeMinSeconds = 0.1f, kTapeMaxSeconds = 3.0f;
float tapeStopSeconds(float v) noexcept;
float noiseSweepHz(float v) noexcept;
float synthNote(float v) noexcept;
float synthHz(float note) noexcept;

inline constexpr std::string_view kNoiseTypes[] = {"HPF", "BPF"};
inline constexpr std::string_view kNoiseColors[] = {"WHITE", "PINK"};
inline constexpr std::string_view kSynthWaves[] = {"SUPERSAW", "SAW", "SQUARE"};
inline constexpr std::string_view kSynthSteps[] = {"FREE", "SEMITONE"};

struct XyOwnOption
{
    std::string_view label;
    std::span<const std::string_view> values;
    int def = 0;
};
struct XyOwnSpec
{
    XyOwn kind;
    std::string_view name;
    std::array<std::string_view, 3> knobs;
    std::array<float, 3> defaults;
    std::array<XyOwnOption, 2> options {};
    int optionCount = 0;
};
inline constexpr XyOwnSpec kXyOwnSpecs[] = {
    {XyOwn::NoiseSweep, "NOISE SWEEP", {"FREQ", "LEVEL", "RESONANCE"}, {0.5f, 0.7f, 0.4f},
     {{{"TYPE", kNoiseTypes, 0}, {"COLOR", kNoiseColors, 0}}}, 2},
    {XyOwn::Synth, "SYNTH SWEEP", {"PITCH", "CUTOFF", "LEVEL"}, {0.4f, 0.6f, 0.7f},
     {{{"WAVE", kSynthWaves, 0}, {"STEP", kSynthSteps, 0}}}, 2},
    {XyOwn::Repeat, "BEAT REPEAT", {"DIVISION", "DECAY", ""}, {0.5f, 0.0f, 0.0f}},
    {XyOwn::Gate, "GATE", {"DIVISION", "DEPTH", ""}, {0.5f, 1.0f, 0.0f}},
    {XyOwn::TapeStop, "TAPE STOP", {"TIME", "CURVE", ""}, {0.5f, 0.3f, 0.0f}},
    {XyOwn::EchoOut, "ECHO OUT", {"TIME", "FEEDBACK", ""}, {0.5f, 0.6f, 0.0f}},
    {XyOwn::Spiral, "SPIRAL", {"TIME", "FEEDBACK", "TONE"}, {0.5f, 0.7f, 0.4f}},
    {XyOwn::PingPong, "PING-PONG", {"TIME", "FEEDBACK", "TONE"}, {0.5f, 0.5f, 0.7f}},
};
constexpr const XyOwnSpec* ownSpec(XyOwn kind) noexcept
{
    for (const auto& s : kXyOwnSpecs)
        if (s.kind == kind)
            return &s;
    return nullptr;
}

struct XyOwnBlock
{
    float knob[3] {};
    int option[2] {};
    double sampleRate = base::kEngineRate;
    double bpm = 120.0; // lint-ok: stopped fallback tempo
    bool playing = false;
    double ppqStart = 0.0, ppqEnd = 0.0;
};

struct XyFilterCoefficients
{
    float a1 = 0, a2 = 0, a3 = 0, k = 0;
};

struct XyEchoTank
{
    std::vector<float> delayL, delayR; // rt-ok: allocated off-RT
    std::size_t bytes() const noexcept { return (delayL.size() + delayR.size()) * sizeof(float); }
};

class XyOwnFx
{
public:
    void prepare(double sampleRate) noexcept; // 0 B eager allocation (Hybrid On-Demand)
    void start(XyOwn kind) noexcept;
    void process(XyOwn kind, float* l, float* r, const XyOwnBlock& b) noexcept;

    // On-demand echo tank lifecycle (off-RT allocate, RT install/swap).
    static std::size_t echoTankFrames(double sampleRate) noexcept;
    void setEchoTank(XyEchoTank* tank) noexcept
    {
        echoTank_ = tank;
        write_ = 0;
        elapsed_ = 0;
        lenNow_ = 0.0;
        capture_ = 1.0f;
        hp_[0] = hp_[1] = hpIn_[0] = hpIn_[1] = 0.0f;
        lp_[0] = lp_[1] = 0.0f;
    }
    const XyEchoTank* echoTank() const noexcept { return echoTank_; }
    std::size_t tankBytes() const noexcept { return echoTank_ != nullptr ? echoTank_->bytes() : 0u; }

    float synthHzNow() const noexcept { return synthHz_; }
    float gateGain() const noexcept { return gate_; }

private:
    struct Svf
    {
        float ic1 = 0, ic2 = 0;
    };
    float noise() noexcept;
    float pink(int ch, float w) noexcept;
    void synthBlock(float* l, float* r, const XyOwnBlock& b) noexcept;
    void addDry(float* l, float* r, const float* gl, const float* gr) noexcept;
    void readDelay(float& left, float& right) const noexcept;
    void echoBlock(XyOwn kind, float* l, float* r, const XyOwnBlock& b) noexcept;

    double sampleRate_ = base::kEngineRate;
    std::uint32_t seed_ = 0x9E3779B9u;
    std::array<std::array<float, 7>, 2> pink_ {};
    Svf svf_[2] {};
    XyFilterCoefficients cutoff_ {};
    double gatePhase_ = 0.0;
    static constexpr int kVoices = 7;
    std::array<double, kVoices> phase_ {};
    float synthHz_ = 0.0f;
    float level_ = -1.0f;
    std::array<float, kVoices> ratios_ {};
    float gate_ = 1.0f;
    XyEchoTank* echoTank_ = nullptr; // non-owning RT pointer (owned/retired by XyFx off-RT)
    std::size_t write_ = 0;
    double lenNow_ = 0.0;
    float capture_ = 1.0f;
    float feedback_ = 0.0f;
    float lastTone_ = -1.0f, pole_ = 0.0f;
    float gatePole_ = 0.0f;
    std::int64_t elapsed_ = 0;
    float hp_[2] {}, hpIn_[2] {}, lp_[2] {};
};
} // namespace engine::fxbank
