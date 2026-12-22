// Block kernels of the track mixer (ported from v1 engine/mixer/MixerKernels, rewritten once over base::simd::F32x4).
//
// Arithmetic follows the research model operation for operation (tools/fx/track_mix.py, F101: bit-exact for normal
// audio): every gain is its own float multiply with its own rounding — pan, then mute, then the send tap (copy × send
// gain), then the fader — and the buses are float additions in track order. The build has no FMA contraction
// (-ffp-contract=off), so NEON, SSE2 and scalar builds give the same audio bits. Meter sums use four partial sums.
//
// Layout: one strip's four gains (lanes PanL, PanR, Send, Fader) are planar, g[lane × n + i]; the ramp generator
// advances the four ramps of a strip in one 4-lane vector and transposes 4 frames at a time into that layout.
#pragma once

#include <cstdint>

namespace engine::mix::kernels
{
enum Lane : int
{
    PanL = 0,
    PanR = 1,
    Send = 2,
    Fader = 3,
    kLanes = 4
};

// Per-block meter values of one stereo signal: peak |x| and sum of squares per channel.
struct StereoMeter
{
    float peakL = 0.0f, peakR = 0.0f, sumL = 0.0f, sumR = 0.0f;
};

// One strip (pan → mute → send tap → fader → buses). n is a multiple of 4 (the engine block is 64).
struct StripArgs
{
    float* l = nullptr; // the track block, in place: holds the post-fader signal afterwards
    float* r = nullptr;
    float* mainL = nullptr; // main bus (+=); null = not summed here (the caller sums the post-fader block later)
    float* mainR = nullptr;
    float* sendL = nullptr; // send bus (+=), tapped post-mute and pre-fader; null = no send tap this block
    float* sendR = nullptr;
    const float* gains = nullptr; // rampGains: 4 × n planar per lane; else the 4 constant gains
    const float* mute = nullptr;  // n per-frame mute gains; null = open (gain 1, no multiply)
    bool rampGains = false;
    bool sendPostFader = false; // false = pre-fader (post-mute), true = post-fader (post-mute & post-fader)
};

// The four linear ramps of one strip over one block (track_mix.Smoother, state 2 → 1 → 0): lane k holds `cur` before
// frame start[k], steps by `step` from start[k] to end[k] − 1 (the value of a frame is the one before its step) and is
// `target` from end[k] on. Idle lanes have start = end = 0.
struct alignas(16) Ramp4
{
    float cur[kLanes];
    float step[kLanes];
    float target[kLanes];
    std::int32_t start[kLanes];
    std::int32_t end[kLanes];
};

StereoMeter strip(const StripArgs& a, int n) noexcept;
// main += x (a strip at unity with no ramp, no mute, no send: bit-transparent), with the meters.
StereoMeter unity(const float* l, const float* r, float* mainL, float* mainR, int n) noexcept;
// out[k × n + i] = lane k at frame i; accOut[k] = the lane's running value after the block (the next block's `cur`).
void rampFill(const Ramp4& s, float* out, float* accOut, int n) noexcept;
StereoMeter meter(const float* l, const float* r, int n) noexcept;
StereoMeter sanitizeAndMeter(float* l, float* r, int n) noexcept;
} // namespace engine::mix::kernels
