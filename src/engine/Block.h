// The engine block (plan §5.1): 64 frames at 44.1 kHz, planar stereo, 16-byte aligned.
#pragma once

#include "base/Limits.h"

#include <cstring>

namespace engine
{
inline constexpr int kBlockFrames = base::kBlockFrames;
inline constexpr int kTracks = base::kTracks;
inline constexpr int kScenes = base::kScenes;
inline constexpr int kRackBuses = base::kRackBuses;
inline constexpr int kGlobalVoices = base::kGlobalVoices;
inline constexpr float kIdleSleepThreshold = base::kIdleSleepThreshold;
inline constexpr int kIdleSleepHoldBlocks = base::kIdleSleepHoldBlocks;

struct alignas(16) StereoBlock
{
    alignas(16) float l[kBlockFrames];
    alignas(16) float r[kBlockFrames];
    void clear() noexcept
    {
        std::memset(l, 0, sizeof(l));
        std::memset(r, 0, sizeof(r));
    }
};
} // namespace engine
