// The slice table the engine plays (spec 02-features/slicing.md SLC-003/004/010/011, audio-engine.md "Sample
// memory": voices read through a slice view, slicing never copies audio). An immutable plain value — at most 65 frame
// offsets — built on the message thread from the track's slice settings and its sample's frame count (< 10 µs) and
// handed to the engine per scene × track through an ObjectSwap; engine/voice/SliceMap.h is the engine's name for it.
// It lives in model/ because both halves use it: services builds it, the engine reads it.
//
// Pad → region is O(1): slice = 16·window + pad (pad 0 = bottom-left), region = [points[s], points[s + 1]).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <type_traits>

namespace model::slice
{
inline constexpr int kTableSlices = 64;
// SliceSettings::grids holds (tag, frame) pairs: tag 0…63 a moved grid point, kAddedTag a point added there.
inline constexpr std::int64_t kAddedTag = kTableSlices;

struct SliceRegion // end = the next slice's start (SLC-004)
{
    std::int64_t start = 0, end = 0;
    friend constexpr bool operator== (const SliceRegion&, const SliceRegion&) = default;
};

struct SliceTable
{
    std::int32_t slices = 0;  // 0 (no sample) … 64
    std::int32_t window = 0;  // AREA: the pads play slices 16·window … 16·window + 15 (windowOffset)
    std::int64_t frames = 0;  // the sample's frame count the table was built for (points[slices] = frames)
    std::array<std::int64_t, kTableSlices + 1> points {};

    constexpr int count() const noexcept { return slices; }
    constexpr int windowOffset() const noexcept { return window; }
    // Region of slice `s` (0-based); an empty region for a slice that does not exist.
    constexpr SliceRegion region(int s) const noexcept
    {
        return s >= 0 && s < slices && s < kTableSlices ? SliceRegion {points[static_cast<std::size_t>(s)], points[static_cast<std::size_t>(s + 1)]}
                                    : SliceRegion {};
    }
    // Pad 0–15 → slice 16·windowOffset + pad, −1 when the grid has no such slice.
    constexpr int sliceForPad(int pad, int windowOffset) const noexcept
    {
        if (pad < 0 || pad >= base::kPads || windowOffset < 0)
            return -1;
        const int s = windowOffset * base::kPads + pad;
        return s < slices ? s : -1;
    }
    // GRID SNAP (SLC-011, PLY-004): the slice point nearest to `frame` (ties: the earlier one); `frame` itself
    // without slices.
    constexpr std::int64_t snap(std::int64_t frame) const noexcept
    {
        if (slices <= 0)
            return frame;
        int lo = 0, hi = slices; // binary search over points[0…slices]
        while (lo < hi)
        {
            const int mid = (lo + hi) / 2;
            if (points[static_cast<std::size_t>(mid)] < frame)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo == 0)
            return points[0];
        const std::int64_t a = points[static_cast<std::size_t>(lo - 1)], b = points[static_cast<std::size_t>(lo)];
        return frame - a <= b - frame ? a : b;
    }
};
static_assert(std::is_trivially_copyable_v<SliceTable>, "the slice table is a plain value");

} // namespace model::slice
