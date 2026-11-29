// SEQUENCE edits of one track's steps (sequence/Commands.md; v1 core/commands/perf/ShiftSteps,
// core/commands/sequencer clearTriggers / quantizeOffsets, ui/input/steps StepController). Each edit is one undo step
// on the CommandBus: the pattern is rewritten as a whole (edit::SetValue<Pattern>, exact undo), consecutive SHIFT
// detents of one pattern coalesce into one step (SEQ-036, EDT-U2), CLEAR and QUANTIZE never coalesce.
//
//   shiftSteps      rotates the track's cells by `detents` steps inside SHIFT AREA (BAR b = steps 16b … 16b + 15
//                   clipped to the pattern length, ALL = the whole pattern), circularly; the track's step locks
//                   travel with their cells
//   clearTriggers   the masked steps of a bar lose their trigger and their locks (v1 clearCell)
//   quantizeOffsets the masked steps' micro timing (the cell's OFF SET and an OFF SET lock) back to the grid
//   toggleStep      a step key in STEP entry: an empty step gets a trigger of the entry type, a set one is cleared
//
// Steps are 0-based pattern steps; masks are per bar (bit n = step n of the bar). Message thread only.
#pragma once

#include "base/Types.h"
#include "model/Enums.h"

#include <cstdint>

namespace edit
{
class CommandBus;
}

namespace model
{
struct Pattern;
}

namespace domain
{
// Where the edits apply: a track of a pattern of a scene (0-based).
struct TrackPattern
{
    int scene = 0, pattern = 0, track = 0;
};

// The steps a SHIFT rotates for a pattern of `length` steps: [first, first + count) (count 0 = nothing; bar −1 = ALL).
struct StepRange
{
    int first = 0, count = 0;
};
StepRange shiftRange(int length, int bar) noexcept;

// The pattern steps of `bar` (0–3) selected by `mask` (bit n = step n of the bar), clipped to 64 steps.
std::uint64_t barSteps(int bar, std::uint32_t mask) noexcept;

// Triggers (non-empty cells) of the track among the pattern steps in `steps` (bit s = step s).
int countTriggers(const model::Pattern&, int track, std::uint64_t steps) noexcept;

// False when nothing changed (no command was executed).
bool shiftSteps(edit::CommandBus&, TrackPattern, int bar, int detents);
// The number of steps cleared / quantized.
int clearTriggers(edit::CommandBus&, TrackPattern, std::uint64_t steps);
int quantizeOffsets(edit::CommandBus&, TrackPattern, std::uint64_t steps);
// STEP entry (v1 StepController): true when a trigger was set, false when one was cleared.
bool toggleStep(edit::CommandBus&, TrackPattern, int step, model::Trig entry);

// MOTION (motion/Commands.md): one step's lock of a slot, a slot's every lock, or every lock of the track (no slot)
// in the pattern. The number of locks removed (0: no command).
int clearLocks(edit::CommandBus&, TrackPattern, int slot, int step = -1);
int clearAllLocks(edit::CommandBus&, TrackPattern);
// Bit s = lock slot s holds a lock of the track on a step < length; steps: bit n = step n holds one.
std::uint64_t lockedSlots(const model::Pattern&, int track, std::uint64_t* steps = nullptr) noexcept;

// The pure rewrites the commands apply (tests, previews).
void rotateTrack(model::Pattern&, int track, StepRange, int detents) noexcept;
int clearSteps(model::Pattern&, int track, std::uint64_t steps);
int zeroOffsets(model::Pattern&, int track, std::uint64_t steps);
} // namespace domain
