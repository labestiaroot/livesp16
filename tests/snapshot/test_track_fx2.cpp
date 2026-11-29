// FX2 against v1's frame (tests/snapshot/v1/track_fx2.dl): track 1's FX2 slot is NONE (no "fx.slots" view: v1's fresh
// slots): the header, "No effect in this slot.", the empty FX2 strip.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_fx2: FX2 is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.fx2", "track_fx2");
}
