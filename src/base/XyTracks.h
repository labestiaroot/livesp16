// XY FX input selection on the chosen output. A nonnegative value is a mask of track numbers (zero bypasses XY).
#pragma once

#include <cstdint>

namespace base::xy
{
inline constexpr int kOutput = -1, kGroupA = -2, kGroupB = -3;
inline constexpr int kAllTracks = 0xffff;

constexpr int resolve(int selection, std::uint16_t groupB) noexcept
{
    if (selection == kGroupA)
        return kAllTracks ^ groupB;
    if (selection == kGroupB)
        return groupB;
    return selection;
}
} // namespace base::xy
