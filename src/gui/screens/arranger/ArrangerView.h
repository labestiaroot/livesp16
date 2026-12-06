// What ARRANGER shows of the arrangement (v1 read the project's sections, core::arrangement::liveSongStatus() and the
// screen's clipboard): view name "arranger"; null = an empty arrangement (END OF ARRANGEMENT only), not playing.
#pragma once

#include <cstdint>
#include <span>

namespace gui::screens
{
struct ArrangerRow
{
    int scene = 0, pattern = 0; // 0-based
    int repeats = 1;
    float bpm = 0;              // fixed tempo of the row; < 20 = "--" (the tempo in force, ARR-002)
    long length16 = 16;         // repeats × the pattern's length, in 16th steps
    std::uint16_t rackMask = 0; // 0 = single-scene fallback (1u << scene); non-zero = bitmask of concurrent Racks
};
struct ArrangerView
{
    std::span<const ArrangerRow> rows {};
    int playing = -1;           // the row the song plays (−1 = none)
    int remaining = 0;          // repeats left on the playing row
    bool clipboardHasRow = false;
};
} // namespace gui::screens
