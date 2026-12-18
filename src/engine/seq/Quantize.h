// Record quantise (SEQ-042; ported from v1 core/util/sequencer/RecordQuantize.h): where a live hit is stored when the
// sequencer records it. RT-safe, header-only, no allocation.
//
// Units: a step is a 1/16 note (SEQ-002); offsets are in 1/24 step (SEQ-005, −24…+24 = ±1 step). The grid is in 1/24
// steps, from the project's PAD QUANTIZE (model::QuantizeUnit): OFF = 1 (the exact timing), STEP = 24, BEAT = 96,
// BAR = 384, PATTERN = length × 24 (every hit on step 1). v1's sub-step grids (1/32, 1/16T, 1/8T, 1/8) are grids of
// 12, 16, 32 and 48: the arithmetic takes any grid, the model has no value for them.
#pragma once

#include "model/Enums.h"
#include "model/MusicTime.h"

#include <cmath>
#include <cstdint>

namespace engine::seq
{
inline constexpr int kOffsetsPerStep = 24; // 1/24 step (SEQ-005)

constexpr int gridIn24ths(model::QuantizeUnit q, int length) noexcept
{
    switch (q)
    {
        case model::QuantizeUnit::Off: return 1;
        case model::QuantizeUnit::Step: return kOffsetsPerStep;
        case model::QuantizeUnit::Beat: return model::musictime::kStepsPerBeat * kOffsetsPerStep;
        case model::QuantizeUnit::Bar: return model::musictime::kStepsPerBar * kOffsetsPerStep;
        case model::QuantizeUnit::Pattern: break;
    }
    return (length < 1 ? 1 : length) * kOffsetsPerStep;
}

// Where a recorded hit is stored: step 0…length−1 of the pass the quantised point falls in, plus its offset.
struct RecordedPosition
{
    int step = 0;
    int offset24 = 0;     // −24…+24
    bool wrapped = false; // the quantised point is the next pass's step 1
};

// `pos` = the hit's position in steps from the start of the current pass, 0 ≤ pos < length. `swingSteps` = the swing
// delay of odd steps in steps (0–0.75). grid24 > 1 snaps to the straight grid; the trigger is stored on the step whose
// line is at or before the grid point, the rest as its offset. Swing is not compensated — quantised recordings swing
// like step entry. grid24 = 1 (OFF) stores the exact timing as the nearest step + offset, compensated for that step's
// swing so the playback lands on the hit (±1/48 step).
inline RecordedPosition quantizeHit(double pos, int length, int grid24, double swingSteps) noexcept
{
    RecordedPosition r;
    if (length < 1)
        length = 1;
    if (grid24 <= 1)
    {
        int step = static_cast<int>(std::floor(pos + 0.5));
        const double swing = (step & 1) != 0 ? swingSteps : 0.0;
        int off = static_cast<int>(std::lround((pos - step - swing) * kOffsetsPerStep));
        off = off < -kOffsetsPerStep ? -kOffsetsPerStep : (off > kOffsetsPerStep ? kOffsetsPerStep : off);
        if (step >= length)
        {
            step -= length;
            r.wrapped = true;
        }
        r.step = step;
        r.offset24 = off;
        return r;
    }
    const long point = std::lround(pos * kOffsetsPerStep / grid24) * grid24; // in 1/24 steps
    long step = point / kOffsetsPerStep;
    r.offset24 = static_cast<int>(point - step * kOffsetsPerStep);
    if (step >= length)
    {
        step -= length;
        r.wrapped = true;
    }
    r.step = static_cast<int>(step);
    return r;
}
} // namespace engine::seq
