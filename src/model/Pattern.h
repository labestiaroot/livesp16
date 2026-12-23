// Patterns, step cells and step locks (plan §4.1). A pattern always holds 16 tracks × 64 cells; `length` only limits
// playback. Locks are sparse, one record per locked (step, track, slot), kept sorted.
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"
#include "model/TrackLoop.h"
#include "model/Unknown.h"

#include <array>
#include <cstdint>
#include <tuple>
#include <vector>

namespace model
{
struct StepCell // 4 bytes: 16 × 64 cells × 16 patterns × 16 scenes = 1 MB a project
{
    Trig trig = Trig::Off;
    std::uint8_t velocity = 127; // 1–127
    std::int8_t offset = 0;      // micro timing, 1/24 step units (−23…+23)
    std::uint8_t retrig = 0;     // per-step retrigger count (0 = off)
    bool empty() const noexcept { return trig == Trig::Off; }
    friend bool operator==(const StepCell&, const StepCell&) = default;
};
static_assert(sizeof(StepCell) == 4);

struct StepLock
{
    std::uint8_t step = 0, track = 0;
    LockSlot slot = LockSlot::Volume;
    double value = 0.0; // the locked parameter's value, in its ParamSpec unit (frames stay exact)
    LockChange change = LockChange::Revert;
    friend bool operator==(const StepLock&, const StepLock&) = default;
    // The order locks are kept in: by step, track, slot.
    static bool before(const StepLock& a, const StepLock& b) noexcept
    {
        return std::tuple(a.step, a.track, a.slot) < std::tuple(b.step, b.track, b.slot);
    }
};

using TrackSteps = std::array<StepCell, base::kStepsPerPattern>;

struct StepModifier
{
    std::uint8_t step = 0;
    std::uint8_t track = 0;
    std::uint8_t prob = 100;
    StepCondition cond = StepCondition::Always;
    friend bool operator==(const StepModifier&, const StepModifier&) = default;
    static constexpr bool before(const StepModifier& a, const StepModifier& b) noexcept
    {
        return a.step != b.step ? a.step < b.step : a.track < b.track;
    }
};

struct PatternStepExtras
{
    std::array<std::uint8_t, base::kTracks> trackProb{
        100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100,
    };
    std::array<StepCondition, base::kTracks> trackCond{};
    std::vector<StepModifier> overrides{}; // sorted by (step, track), no duplicates
    friend bool operator==(const PatternStepExtras&, const PatternStepExtras&) = default;

    const StepModifier* findOverride(int step, int track) const noexcept;
    std::uint8_t effectiveProb(int step, int track) const noexcept;
    StepCondition effectiveCond(int step, int track) const noexcept;
    void setOverride(int step, int track, std::uint8_t prob, StepCondition cond);
    void pruneDefaultOverrides();
};

struct Pattern
{
    int length = 16; // 4–64 (A p.83); files may hold 1–64
    std::array<bool, base::kTracks> trackMutes{}, trackSolos{};
    std::array<TrackSteps, base::kTracks> cells{}; // cells[track][step] (track-major, as the stock StepData)
    std::vector<StepLock> locks{};                 // sorted by (step, track, slot), no duplicates
    TrackLoops trackLoops{};
    PatternStepExtras stepExtras{};
    Unknown unknown{};
    friend bool operator==(const Pattern&, const Pattern&) = default;

    const StepLock* lock(int step, int track, LockSlot slot) const noexcept;
    void setLock(StepLock lock);
    bool clearLock(int step, int track, LockSlot slot);
};
} // namespace model
