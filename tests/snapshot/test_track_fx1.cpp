// FX1 against v1's frame (tests/snapshot/v1/track_fx1.dl): track 1's FX1 slot is NONE (no "fx.slots" view: v1's fresh
// slots): the header, "No effect in this slot.", the empty FX1 strip.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_fx1: FX1 is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.fx1", "track_fx1");
}
