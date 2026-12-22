// Modulation & XY FX routing edits over the CommandBus (PR-B3D):
//   - Track LFO 4-slot multi-target edits (bipolar depth [-100, +100], Track FX 0..2, CLAP FX/Instrument ids)
//   - XY FX target rack routing (-1 = MASTER, 0..15 = RACK 01..16)
// Every edit runs through edit::SetValue for exact undo/redo and automatic EngineSync forwarding.
// Scenes and tracks are 0-based. Message thread only.
#pragma once

#include <cstdint>
#include <string>

namespace edit
{
class CommandBus;
}

namespace domain
{
// Assigns LFO target `slot` (clamped [0, model::kLfoTargets - 1]) on `(scene, track)` with bipolar `depth`
// (clamped [-100, +100]), `fxUnit` (clamped [0, base::kTrackChainMax - 1]), and optional `clapParamId`.
// When `slot == 0`, mirrors `lfo.destination` (for catalogue keys or "") and `lfo.depth = clamp(|depth|, 0, 127)`.
// Returns false when the state is unchanged or the bus guard refuses the edit.
bool setLfoTarget(edit::CommandBus& bus, int scene, int track, int slot, const std::string& destination, int depth,
                  int fxUnit = 0, std::uint32_t clapParamId = 0);

// Updates only the bipolar `depth` (clamped [-100, +100]) of LFO target `slot` on `(scene, track)`.
// When `slot == 0`, mirrors `lfo.depth = clamp(|depth|, 0, 127)`.
bool setLfoTargetDepth(edit::CommandBus& bus, int scene, int track, int slot, int depth);

// Clears LFO target `slot` on `(scene, track)` to default (inactive). When `slot == 0`, clears `lfo.destination`.
bool clearLfoTarget(edit::CommandBus& bus, int scene, int track, int slot);

// Routes XY FX to MASTER (`-1`) or RACK `0..base::kRacks - 1` (clamped). Undoable via `project.xyFx`.
bool setXyFxTargetRack(edit::CommandBus& bus, int targetRack);
} // namespace domain
