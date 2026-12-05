// OUTPUT SETTING against v1's frame (tests/snapshot/v1/mixer_output.dl): the output-variant ChannelStrips, the HP /
// MASTER bus pair, the routing rail and strip, opened from HOME.
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

TEST_CASE("snapshot.mixer_output: OUTPUT SETTING is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer.output"));
    const auto d = fx.against("mixer_output");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowContextBar());
}
