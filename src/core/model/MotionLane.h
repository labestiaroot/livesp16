// Up to 8 parameter automation MotionLanes per 128-step pattern (8x Motion Designer). Pure C++20, no JUCE.
#pragma once

#include "core/model/Extras.h"
#include "core/model/enums/Enums.h"

#include <array>
#include <cstdint>
#include <string>

namespace core::model
{
inline constexpr int kMaxMotionSteps = 128;
inline constexpr int kMaxMotionLanes = 8;

struct MotionLane
{
    bool enabled = false;
    std::string targetParam{}; // ParamSpec id or lock slot name
    int trackIndex = 0;        // 0..15, or -1 for scene/master target
    double smoothingMs = 0.0;  // dual-slew CV smoothing (0..500 ms)
    bool bipolar = false;
    std::array<float, kMaxMotionSteps> values{};
    std::array<std::uint8_t, kMaxMotionSteps / 8> activeBits{};
    std::array<LockChange, kMaxMotionSteps> change{};
    Extras extras{};

    bool hasStep(int step) const noexcept
    {
        if (step < 0 || step >= kMaxMotionSteps)
            return false;
        return (activeBits[static_cast<std::size_t>(step >> 3)] & static_cast<std::uint8_t>(1u << (step & 7))) != 0;
    }

    void setStep(int step, float value, LockChange ch = LockChange::Revert) noexcept
    {
        if (step < 0 || step >= kMaxMotionSteps)
            return;
        activeBits[static_cast<std::size_t>(step >> 3)] |= static_cast<std::uint8_t>(1u << (step & 7));
        values[static_cast<std::size_t>(step)] = value;
        change[static_cast<std::size_t>(step)] = ch;
    }

    void clearStep(int step) noexcept
    {
        if (step < 0 || step >= kMaxMotionSteps)
            return;
        activeBits[static_cast<std::size_t>(step >> 3)] &= static_cast<std::uint8_t>(~(1u << (step & 7)));
        values[static_cast<std::size_t>(step)] = 0.0f;
        change[static_cast<std::size_t>(step)] = LockChange::Revert;
    }

    int activeStepCount() const noexcept
    {
        int count = 0;
        for (int s = 0; s < kMaxMotionSteps; ++s)
            if (hasStep(s))
                ++count;
        return count;
    }

    friend bool operator==(const MotionLane&, const MotionLane&) = default;
};
} // namespace core::model
