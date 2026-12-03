// The input stage (SMP-003/004, MIX-021; ported from v1 engine/sampling/InputStage): INPUT LEVEL → SOFT LIMIT on/off →
// input meter → the sampler's SOURCE | THRU tracks | the input monitor.
//
//   raw input (BlockBuffers::inputs, every channel one block late) → clip detect (raw |x| ≥ kClipLevel) → soft limiter
//   (on/off, default OFF: mix::SoftLimiter, transparent ≤ −3 dBFS, soft knee to the −0.3 dBFS ceiling; a static shaper,
//   so each channel alone gives what a linked pair gave) → peak meter → BlockBuffers::inputs again. Everything after it
//   — THRU tracks, the input monitor, the input peak, the sampler — reads the post-limiter channels.
//
// Limiter OFF (the default) or a channel below −3 dBFS: no copy, the pointer stays the raw input (the shaper is the
// identity there). Limiter ON and a louder channel: one copy of the block into this stage's buffer, then the shaper.
//
// Threads: audio thread only; no allocation. Budget: limiter ≤ 300, meter ≤ 60 A9 cycles per block and stereo pair.
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/mix/Mixer.h"
#include "model/InputCodes.h"

#include <array>
#include <cstdint>

namespace engine::taps
{
class InputStage
{
public:
    static constexpr int kInputs = model::input::kMaxInputs;
    static constexpr float kClipLevel = 0.9999f; // S16 full scale is 32767/32768 = 0.99997
    static_assert(kInputs <= 64, "the clip mask is 64 bits"); // lint-ok: the mask width, not a count

    void setLimiter(bool on) noexcept { limiterOn_ = on; }
    bool limiter() const noexcept { return limiterOn_; }

    // After the input drain, before the THRU sources: b.inputs → the post-limiter channels. Absent channels: peak 0.
    void process(BlockBuffers& b) noexcept;

    float peak(int ch) const noexcept { return ch >= 0 && ch < kInputs ? peak_[static_cast<std::size_t>(ch)] : 0.0f; }
    bool clipped() const noexcept { return clip_ != 0; } // a raw input channel reached full scale this block
    bool clipped(int ch) const noexcept { return ch >= 0 && ch < kInputs && ((clip_ >> ch) & 1u) != 0; }
    std::uint64_t activeMask() const noexcept { return activeMask_; }
    const mix::SoftLimiter& shaper() const noexcept { return limiter_; }

private:
    mix::SoftLimiter limiter_; // builds its table in the constructor (message thread, with the engine)
    bool limiterOn_ = false;
    std::uint64_t clip_ = 0;       // bit c = raw channel c clipped this block
    std::uint64_t activeMask_ = 0; // bit c = channel c had non-zero peak last block
    std::array<float, kInputs> peak_ {};
    alignas(16) std::array<std::array<float, kBlockFrames>, kInputs> shaped_ {};
};
} // namespace engine::taps
