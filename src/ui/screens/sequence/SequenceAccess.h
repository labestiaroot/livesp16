// Read access to the SEQUENCE body for tests and benchmarks (tests/snapshot/m2, tests/bench/bench_ui_m2.cpp): the grid
// model it draws, its target steps (128-step dual-page support), clip view state, and a stand-in play step while no
// engine feed runs. Null / 0 for another body.
#pragma once

#include "ui/widgets/StepGrid.h"

#include <cstdint>

namespace ui
{
const StepGridModel* sequenceModel(Widget* body, double nowMs);
std::uint64_t sequenceTargets(Widget* body); // bit s = pattern step s (0-based within active 64-step page) is a target
std::uint64_t sequenceTargetsPage(Widget* body, int page01); // page 0 = steps 0..63, page 1 = steps 64..127
int sequencePage(Widget* body);                              // 0 (1-64) or 1 (65-128)
int sequenceBar(Widget* body);                               // 1..8
bool sequenceClipView(Widget* body);                         // true when ClipSoundSource launch grid is active
void sequencePlayStep(Widget* body, int step1to16);
} // namespace ui
