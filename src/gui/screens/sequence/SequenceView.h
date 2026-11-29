// The SEQUENCE screen's pattern data (view "sequence"): the selected track's cells of the current scene / pattern and
// the playing step. The domain layer keeps it current (v1 read m2::Session::patternLength / cell and the playhead
// feed). Null: an empty 16-step pattern, nothing playing.
#pragma once

#include "gui/widgets/StepGrid.h"

#include "base/Limits.h"

#include <array>

namespace gui::screens
{
struct SequenceView
{
    int length = kStepsPerBar;                                 // pattern length in steps (4–64)
    std::array<StepCellView, base::kStepsPerPattern> cells {}; // the selected track's steps (0-based)
    int playStep = 0;                                          // 1–64 while the transport plays this pattern, 0 = none
    float playFraction = 0;                                    // position inside the playing step 0–1
};
} // namespace gui::screens
