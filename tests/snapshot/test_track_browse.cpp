// BROWSE against v1's frame (tests/snapshot/v1/track_browse.dl): no library (no "browse" view: "Library not
// available"), the compact rail (FILTER TYPE FOLDER, PREVIEW on, ASSIGNED SAMPLE / UNLOAD disabled) and the BROWSE
// strip with v1's preference defaults.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_browse: BROWSE is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.browse", "track_browse");
}
