// AMP ENVELOPE against v1's frame (tests/snapshot/v1/track_ampEnvelope.dl): track 1, the default envelope (ATTACK 0,
// HOLD INF, RELEASE 0, VELOCITY 127), the hole + SETTING + SYNC rail and the AMP ENVELOPE strip.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_ampEnvelope: AMP ENVELOPE is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.ampEnvelope", "track_ampEnvelope");
}
