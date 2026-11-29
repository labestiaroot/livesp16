// TRACK MENU against v1's frame (tests/snapshot/v1/track_menu.dl): opened from HOME on track 1 (SAMPLE, Kick_01),
// default data — the SAMPLE chain with FX1 / FX2 NONE, no sample overview, no motion, BROWSE focused.
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

TEST_CASE("snapshot.track_menu: TRACK MENU is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    const auto d = fx.against("track_menu");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}
