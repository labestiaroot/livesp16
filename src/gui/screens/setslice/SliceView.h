// What PLAYBACK and SET SLICE know of the selected track's slices (v1 read core::model::SliceSettings through the
// m2 session and core/commands/slice): view "slices" — the slice grid of the selected track in the current scene,
// resolved against its sample (the domain's slicePoints(settings, frames)). Null = the default grid of 16 slices and
// no points (no sample). Edits are UiCommands (setslice/Commands.md).
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace gui::screens
{
struct SliceView
{
    int gridCount = 16;                    // lint-ok: GRID SLICE's count (2 … 64), v1's default
    std::span<const std::int64_t> starts;  // the slice starts in frames (empty: no sample)
    bool customPoints = false;             // points were moved / added: PLAYBACK draws its grid at them (SLC-011)
    std::uint64_t edited = 0;              // bit k = point k was moved or added (its top box gets a 2 lpx outline)
    std::uint64_t deletable = 0;           // bit k = point k is an added point (DELETE SLICE, UID-341)
    bool canAdd = false;                   // ADD SLICE has room (fewer than 64 slices)
    int area = 0;                          // which 16 slices the pads play (AREA, clamped to the slices)
    int lastPadSlice = -1;                 // the slice a pad hit last played (SLICE mode), −1 none
    double lastHitMs = 0;                  // when (a change selects that slice)
    std::array<std::int8_t, 64> colours {}; // per-slice colour index (0..15)
};
} // namespace gui::screens
