// The SEQUENCE screen's pattern data (view "sequence"): the selected track's cells of the current scene / pattern and
// the playing step. The domain layer keeps it current (v1 read m2::Session::patternLength / cell and the playhead
// feed). Null: an empty 16-step pattern, nothing playing.
#pragma once

#include "gui/widgets/StepGrid.h"

#include "base/Limits.h"

#include <array>
#include <cstdint>

namespace gui::screens
{
struct SequenceView
{
    int length = kStepsPerBar;                                // pattern length in steps (4–64)
    std::array<StepCellView, base::kStepsPerPattern> cells{}; // the selected track's steps (0-based)
    int playStep = 0;                                         // 1–64 while the transport plays this pattern, 0 = none
    float playFraction = 0;                                   // position inside the playing step 0–1
    int trackLoopStart = 0;
    int trackLoopLen = kStepsPerBar;
    int trackRate = 0;
    int phaseReset = 0;
    std::array<std::uint8_t, base::kStepsPerPattern> stepCond{};
    std::array<std::uint8_t, base::kStepsPerPattern> stepProb{};
    std::uint8_t trackCond = 0;
    std::uint8_t trackProb = 100;
    bool hasTrackDefaults = false;
    bool canRandomizeSlices = false;
};
} // namespace gui::screens
