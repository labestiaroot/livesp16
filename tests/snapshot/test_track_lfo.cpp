// LFO against v1's frame (tests/snapshot/v1/track_lfo.dl): track 1, the default LFO (SINE, SPEED 21, DEPTH 63, no
// destination): the 40 % waveform with NO DESTINATION, the rail and the LFO strip.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_lfo: LFO is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.lfo", "track_lfo");
}
