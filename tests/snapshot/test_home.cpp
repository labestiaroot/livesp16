// HOME against v1's frame (tests/snapshot/v1/home.dl): the v2 shell, the TrackTile grid, the MASTER meter and the
// HOME knob strip of track 1 with v1's demo tracks, pixel for pixel.
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

TEST_CASE("snapshot.home: HOME is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    const auto d = fx.against("home");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}
