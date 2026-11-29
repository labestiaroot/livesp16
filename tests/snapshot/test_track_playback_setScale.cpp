// track.playback.setScale against v1's frame (tests/snapshot/v1/track_playback_setScale.dl): opened from HOME on track 1 with v1's default data.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_playback_setScale: v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback.setScale", "track_playback_setScale");
}
