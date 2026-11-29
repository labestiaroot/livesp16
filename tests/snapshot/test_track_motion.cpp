// MOTION against v1's frame (tests/snapshot/v1/track_motion.dl): track 1, no recorded motion (no "motion" view: NO
// MOTION ON THIS TRACK), MOTION RECORD off, ADD PARAMETER focused, the STEP column at 1 / 16.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_motion: MOTION is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.motion", "track_motion");
}
