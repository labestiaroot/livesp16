// LIVE SAMPLING against its reference frame (tests/snapshot/v1/sampling_live.dl, v2's own): no sampler (no ring: the
// empty ring view, LAST TAKE with no take, UNLOAD / SAVE disabled), the compact rail with the SOURCE button (LINE IN)
// and the strip with the session defaults (TRACK 1 · LINE IN, 1 BAR, OFF, +0 ms, LIBRARY, MONITOR LEVEL 100). The
// SOURCE button's picker is checked in test_source_popup.cpp.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.sampling_live: LIVE SAMPLING is its reference frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "sampling.live", "sampling_live");
}
