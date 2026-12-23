// Pure C++20 polymeter/polyrhythm track loop geometry and step-condition evaluation (PR-B6A).
// Zero engine/ dependencies and zero <cmath>/libm calls: deterministic constexpr arithmetic only.
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace model
{
struct TrackLoops
{
    std::array<std::uint8_t, base::kTracks> start{};  // 0..63
    std::array<std::uint8_t, base::kTracks> length{}; // 0 = inherit Pattern::length, 1..64
    std::array<TrackRate, base::kTracks> rate{
        TrackRate::Div16, TrackRate::Div16, TrackRate::Div16, TrackRate::Div16, TrackRate::Div16, TrackRate::Div16,
        TrackRate::Div16, TrackRate::Div16, TrackRate::Div16, TrackRate::Div16, TrackRate::Div16, TrackRate::Div16,
        TrackRate::Div16, TrackRate::Div16, TrackRate::Div16, TrackRate::Div16,
    };
    PhaseReset reset = PhaseReset::Free;
    friend bool operator==(const TrackLoops&, const TrackLoops&) = default;
};

namespace trackloop
{
struct LoopSpan
{
    int start = 0;
    int len = 16; // lint-ok: default 1-bar step span
    friend bool operator==(const LoopSpan&, const LoopSpan&) = default;
};

struct Grid
{
    int start = 0;
    int len = 16; // lint-ok: default 1-bar step span
    double stepPpq = 0.25;
    double periodPpq = 4.0;
    int pointsPerPeriod = 16; // lint-ok: default 1-bar step count
    bool isTriplet = false;
    bool isOwn = false;
    friend bool operator==(const Grid&, const Grid&) = default;
};

constexpr double stepPpq(TrackRate r) noexcept
{
    switch (r)
    {
    case TrackRate::Div32:
        return 0.125;
    case TrackRate::Div16T:
        return 1.0 / 6.0;
    case TrackRate::Div16:
        return 0.25;
    case TrackRate::Div8T:
        return 1.0 / 3.0;
    case TrackRate::Div8:
        return 0.5;
    case TrackRate::Div4:
        return 1.0;
    }
    return 0.25;
}

constexpr bool isTriplet(TrackRate r) noexcept
{
    return r == TrackRate::Div16T || r == TrackRate::Div8T;
}

constexpr std::int64_t floorExact(double x) noexcept
{
    if (! (x == x))
        return 0;
    constexpr double kMaxExact = 4503599627370496.0; // 2^52
    if (x > kMaxExact)
        x = kMaxExact;
    else if (x < -kMaxExact)
        x = -kMaxExact;
    const auto i = static_cast<std::int64_t>(x);
    return static_cast<double>(i) > x ? i - 1 : i;
}

constexpr std::int64_t ceilExact(double x) noexcept
{
    if (! (x == x))
        return 0;
    constexpr double kMaxExact = 4503599627370496.0; // 2^52
    if (x > kMaxExact)
        x = kMaxExact;
    else if (x < -kMaxExact)
        x = -kMaxExact;
    const auto i = static_cast<std::int64_t>(x);
    return static_cast<double>(i) < x ? i + 1 : i;
}

constexpr std::int64_t floorDivNear(double num, double den) noexcept
{
    if (! (den > 0.0))
        return 0;
    return floorExact(num / den + 1e-9);
}

constexpr double resetPeriodPpq(PhaseReset reset, int patLen) noexcept
{
    const int pLen = patLen < 1 ? 1 : (patLen > base::kStepsPerPattern ? base::kStepsPerPattern : patLen);
    switch (reset)
    {
    case PhaseReset::Free:
        return 0.0;
    case PhaseReset::Pattern:
        return static_cast<double>(pLen) * 0.25;
    case PhaseReset::Bar1:
        return 4.0;
    case PhaseReset::Bars2:
        return 8.0;
    case PhaseReset::Bars4:
        return 16.0;
    case PhaseReset::Bars8:
        return 32.0;
    case PhaseReset::Bars16:
        return 64.0;
    }
    return 0.0;
}

constexpr LoopSpan effectiveLoop(int start, int length, int patLen) noexcept
{
    const int pLen = patLen < 1 ? 1 : (patLen > base::kStepsPerPattern ? base::kStepsPerPattern : patLen);
    if (start < 0 || start >= pLen)
        return {0, pLen};
    const int maxLen = pLen - start;
    if (length <= 0)
        return {start, maxLen};
    return {start, length > maxLen ? maxLen : length};
}

constexpr Grid makeGrid(const TrackLoops& loops, int track, int patLen) noexcept
{
    const int pLen = patLen < 1 ? 1 : (patLen > base::kStepsPerPattern ? base::kStepsPerPattern : patLen);
    const int tIdx = track < 0 ? 0 : (track >= base::kTracks ? base::kTracks - 1 : track);
    const auto t = static_cast<std::size_t>(tIdx);
    const LoopSpan span = effectiveLoop(static_cast<int>(loops.start[t]), static_cast<int>(loops.length[t]), pLen);
    const TrackRate rate = loops.rate[t];
    const double sPpq = stepPpq(rate);
    const bool trip = isTriplet(rate);
    const double resetPpq = resetPeriodPpq(loops.reset, pLen);
    const bool isOwn =
        span.start != 0 || span.len != pLen || rate != TrackRate::Div16 || loops.reset != PhaseReset::Free;

    double periodPpq = 0.0;
    int pointsPerPeriod = span.len;
    if (resetPpq > 0.0)
    {
        periodPpq = resetPpq;
        const std::int64_t pts = ceilExact(periodPpq / sPpq - 1e-9);
        pointsPerPeriod = pts < 1 ? 1 : static_cast<int>(pts);
    }
    else
    {
        periodPpq = static_cast<double>(span.len) * sPpq;
        pointsPerPeriod = span.len;
    }
    return Grid{span.start, span.len, sPpq, periodPpq, pointsPerPeriod, trip, isOwn};
}

constexpr int stepAt(const Grid& g, double relPpq) noexcept
{
    const int len = g.len > 0 ? g.len : 1;
    const double sPpq = g.stepPpq > 0.0 ? g.stepPpq : 0.25;
    const double per = g.periodPpq > 0.0 ? g.periodPpq : static_cast<double>(len) * sPpq;
    const int pts = g.pointsPerPeriod > 0 ? g.pointsPerPeriod : len;

    const std::int64_t cycle = floorDivNear(relPpq, per);
    const double inCycle = relPpq - static_cast<double>(cycle) * per;
    std::int64_t k = floorDivNear(inCycle, sPpq);
    if (k < 0)
        k = 0;
    else if (k >= static_cast<std::int64_t>(pts))
        k = static_cast<std::int64_t>(pts - 1);

    int local = static_cast<int>(k % static_cast<std::int64_t>(len));
    if (local < 0)
        local += len;
    const int step = g.start + local;
    if (step < 0)
        return 0;
    if (step >= base::kStepsPerPattern)
        return base::kStepsPerPattern - 1;
    return step;
}

constexpr bool evalStepCondition(std::uint64_t passIndex, StepCondition cond) noexcept
{
    switch (cond)
    {
    case StepCondition::Always:
        return true;
    case StepCondition::First:
        return passIndex == 0;
    case StepCondition::NotFirst:
        return passIndex > 0;
    case StepCondition::R1of2:
        return (passIndex % 2u) == 0u;
    case StepCondition::R2of2:
        return (passIndex % 2u) == 1u;
    case StepCondition::R1of3:
        return (passIndex % 3u) == 0u;
    case StepCondition::R2of3:
        return (passIndex % 3u) == 1u;
    case StepCondition::R3of3:
        return (passIndex % 3u) == 2u;
    case StepCondition::R1of4:
        return (passIndex % 4u) == 0u;
    case StepCondition::R2of4:
        return (passIndex % 4u) == 1u;
    case StepCondition::R3of4:
        return (passIndex % 4u) == 2u;
    case StepCondition::R4of4:
        return (passIndex % 4u) == 3u;
    case StepCondition::R1of5:
        return (passIndex % 5u) == 0u;
    case StepCondition::R2of5:
        return (passIndex % 5u) == 1u;
    case StepCondition::R3of5:
        return (passIndex % 5u) == 2u;
    case StepCondition::R4of5:
        return (passIndex % 5u) == 3u;
    case StepCondition::R5of5:
        return (passIndex % 5u) == 4u;
    case StepCondition::R1of6:
        return (passIndex % 6u) == 0u; // lint-ok: A:6 cycle ratio
    case StepCondition::R2of6:
        return (passIndex % 6u) == 1u; // lint-ok: A:6 cycle ratio
    case StepCondition::R3of6:
        return (passIndex % 6u) == 2u; // lint-ok: A:6 cycle ratio
    case StepCondition::R4of6:
        return (passIndex % 6u) == 3u; // lint-ok: A:6 cycle ratio
    case StepCondition::R5of6:
        return (passIndex % 6u) == 4u; // lint-ok: A:6 cycle ratio
    case StepCondition::R6of6:
        return (passIndex % 6u) == 5u; // lint-ok: A:6 cycle ratio
    case StepCondition::R1of7:
        return (passIndex % 7u) == 0u;
    case StepCondition::R2of7:
        return (passIndex % 7u) == 1u;
    case StepCondition::R3of7:
        return (passIndex % 7u) == 2u;
    case StepCondition::R4of7:
        return (passIndex % 7u) == 3u;
    case StepCondition::R5of7:
        return (passIndex % 7u) == 4u;
    case StepCondition::R6of7:
        return (passIndex % 7u) == 5u;
    case StepCondition::R7of7:
        return (passIndex % 7u) == 6u; // lint-ok: A:7 cycle ratio
    case StepCondition::R1of8:
        return (passIndex % 8u) == 0u;
    case StepCondition::R2of8:
        return (passIndex % 8u) == 1u;
    case StepCondition::R3of8:
        return (passIndex % 8u) == 2u;
    case StepCondition::R4of8:
        return (passIndex % 8u) == 3u;
    case StepCondition::R5of8:
        return (passIndex % 8u) == 4u;
    case StepCondition::R6of8:
        return (passIndex % 8u) == 5u;
    case StepCondition::R7of8:
        return (passIndex % 8u) == 6u; // lint-ok: A:8 cycle ratio
    case StepCondition::R8of8:
        return (passIndex % 8u) == 7u;
    }
    return true;
}

constexpr std::string_view stepConditionLabel(StepCondition cond) noexcept
{
    constexpr std::array<std::string_view, static_cast<std::size_t>(kStepConditionCount)> kLabels{
        "ALWAYS", "1ST", "!1ST", "1:2", "2:2", "1:3", "2:3", "3:3", "1:4", "2:4", "3:4", "4:4", "1:5",
        "2:5",    "3:5", "4:5",  "5:5", "1:6", "2:6", "3:6", "4:6", "5:6", "6:6", "1:7", "2:7", "3:7",
        "4:7",    "5:7", "6:7",  "7:7", "1:8", "2:8", "3:8", "4:8", "5:8", "6:8", "7:8", "8:8",
    };
    const auto idx = static_cast<std::size_t>(cond);
    return idx < kLabels.size() ? kLabels[idx] : std::string_view("ALWAYS");
}
} // namespace trackloop
} // namespace model
