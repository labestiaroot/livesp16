// The slice view (model/SliceTable.h, engine/voice/SliceMap.h): pad → slice through the AREA window, region lookup,
// GRID SNAP to the nearest slice point, and the default 16-slice grid of a sample without a table built for it.
#include "engine/voice/SliceMap.h"

#include <catch_amalgamated.hpp>

namespace
{
model::slice::SliceTable table(int slices, std::int64_t frames, int window = 0)
{
    model::slice::SliceTable t;
    t.slices = slices;
    t.window = window;
    t.frames = frames;
    for (int s = 0; slices > 0 && s <= slices; ++s)
        t.points[static_cast<std::size_t>(s)] = static_cast<std::int64_t>(s) * frames / slices;
    return t;
}
} // namespace

TEST_CASE("slice table: pads map through the AREA window, regions end at the next point", "[voice][slice]")
{
    const auto t = table(40, 4000, 2);
    CHECK(t.sliceForPad(0, t.windowOffset()) == 32);
    CHECK(t.sliceForPad(7, t.windowOffset()) == 39);
    CHECK(t.sliceForPad(8, t.windowOffset()) == -1); // 40 slices: the window's last pads are empty
    CHECK(t.sliceForPad(-1, 0) == -1);
    CHECK(t.sliceForPad(0, -1) == -1);
    CHECK(t.region(3) == model::slice::SliceRegion {300, 400});
    CHECK(t.region(39) == model::slice::SliceRegion {3900, 4000});
    CHECK(t.region(40) == model::slice::SliceRegion {});
    CHECK(t.snap(349) == 300);
    CHECK(t.snap(350) == 300); // a tie goes to the earlier point
    CHECK(t.snap(351) == 400);
    CHECK(t.snap(-5) == 0);
    CHECK(table(0, 0).snap(1234) == 1234); // no slices: the frame itself
}

TEST_CASE("slice map: the installed table for its buffer, else the default 16-slice grid", "[voice][slice]")
{
    const auto t = table(8, 800);
    engine::voice::SliceRegion r;
    REQUIRE(engine::voice::sliceRegion(&t, 800, 5, r));
    CHECK(r == engine::voice::SliceRegion {500, 600});
    CHECK_FALSE(engine::voice::sliceRegion(&t, 800, 8, r)); // no such slice: silent
    // A table built for another length (the sample changed, the table is not rebuilt yet): the default grid.
    REQUIRE(engine::voice::sliceRegion(&t, 1600, 5, r));
    CHECK(r == engine::voice::SliceRegion {500, 600});
    REQUIRE(engine::voice::sliceRegion(nullptr, 1600, 15, r));
    CHECK(r == engine::voice::SliceRegion {1500, 1600});
    CHECK_FALSE(engine::voice::sliceRegion(nullptr, 1600, 16, r));
    CHECK_FALSE(engine::voice::sliceRegion(nullptr, 0, 0, r));
    CHECK_FALSE(engine::voice::sliceRegion(nullptr, 1600, -1, r));
    CHECK_FALSE(engine::voice::sliceRegion(nullptr, 8, 0, r)); // 8 frames: slice 0 would be empty
}
