// REC THRESHOLD detection (SMP-002; ported from v1 engine/sampling/Threshold): the first frame of a block at which the
// input exceeds the threshold, on either channel. Threshold index (sampling threshold): 0 = OFF, 1…41 = −60…−20 dB in
// 1 dB steps, 42 = PLAY (the sequencer start edge). The level is the sample's absolute value ("exceeds": strictly
// greater), of the sampler's source after the soft limiter.
//
// One peak pass per channel (dsp::peakAbs, SIMD) in the common case, a scalar scan only in the block that crosses:
// only compares, so every target gives the same frame. Budget ≤ 60 A9 cycles per 64-frame stereo block.
#pragma once

namespace engine::taps
{
inline constexpr int kThresholdOff = 0, kThresholdPlay = 42;
inline constexpr int kThresholdMinDb = -60, kThresholdMaxDb = -20;
inline constexpr int kThresholdLevels = kThresholdMaxDb - kThresholdMinDb + 1; // 41

// Linear amplitude of threshold index 1…41 (−60…−20 dB); 0 for OFF / PLAY.
float thresholdGain(int index) noexcept;
// The threshold in dB of index 1…41 (tests, UI); 0 otherwise.
constexpr int thresholdDb(int index) noexcept
{
    return index >= 1 && index <= kThresholdLevels ? index - 1 + kThresholdMinDb : 0;
}

// First i in [0, n) with |l[i]| > thr or |r[i]| > thr (r null = l); −1 when none.
int firstAbove(const float* l, const float* r, int n, float thr) noexcept;
} // namespace engine::taps
