// PLAYBACK against v1's frame (tests/snapshot/v1/track_playback.dl): track 1 (Kick_01) with no sample overview — the
// empty editor, overview and zoom gauge, the rail and the PLAYBACK strip with v1's defaults.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_playback: PLAYBACK is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback", "track_playback");
}
