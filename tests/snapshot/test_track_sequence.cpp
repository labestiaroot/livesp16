// SEQUENCE against v1's frame (tests/snapshot/v1/track_sequence.dl): track 1, an empty 16-step pattern (no "sequence"
// view: the screen's empty state), BAR1 shown, TRIGGER TYPE FULL focused, the SEQUENCE strip.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_sequence: SEQUENCE is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.sequence", "track_sequence");
}
