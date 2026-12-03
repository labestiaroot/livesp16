// Pure buffer utilities on dsp::SampleBuffer (auto-trim, auto-normalize, zero-crossing snap).
// Supports both SampleStorage::Float32 and SampleStorage::Int16 cleanly with zero NaN/OOB propagation.
#pragma once

#include "dsp/SampleBuffer.h"

#include <cstdint>

namespace dsp
{
struct TrimBounds
{
    std::int64_t start = 0;
    std::int64_t end = 0;
    bool trimmed = false;
};

// Finds the nearest zero-crossing ((s[f-1] < 0 && s[f] >= 0) || (s[f-1] >= 0 && s[f] < 0))
// across the stereo mean (or mono channel) inside [frame - windowFrames, frame + windowFrames].
// Clamps safely to valid frame indices and ignores non-finite samples.
std::int64_t snapToZeroCrossing(const SampleBuffer& buf, std::int64_t frame, int windowFrames) noexcept;

// Finds the first and last frame where max(|L|, |R|) >= 10^(thresholdDb / 20), snapping
// start/end outward (falling back to nearest) to a zero-crossing within +-5 ms, clamped to [0, buf.frames].
// Returns {0, buf.frames, false} if the buffer is empty or entirely silent.
TrimBounds autoTrimBounds(const SampleBuffer& buf, float thresholdDb = -48.0f, bool snapZero = true) noexcept;

// Scans the finite peak amplitude across all channels/frames; returns the linear gain needed to reach
// 10^(targetDb / 20), or 1.0f if silent (peak <= 1e-6f) or non-finite.
float computeNormalizeGain(const SampleBuffer& buf, float targetDb = -0.3f) noexcept;

// Allocates a new immutable padded SampleBuffer (refs = 0) containing src scaled by computeNormalizeGain(src, targetDb).
// Preserves SampleStorage::Int16 (clamping cleanly to [-32768, 32767]) or Float32. Returns nullptr on invalid/empty src or OOM.
SampleBuffer* cloneNormalized(const SampleBuffer& src, float targetDb = -0.3f) noexcept;

// Allocates a new immutable padded SampleBuffer (refs = 0) containing [start, end) of src, preserving src.storage.
// Returns nullptr if clamped range is empty, src is invalid, or allocation fails.
SampleBuffer* cloneTrimmed(const SampleBuffer& src, std::int64_t start, std::int64_t end) noexcept;
} // namespace dsp
