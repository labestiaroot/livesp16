// TRACK SETTING against v1's frame (tests/snapshot/v1/trackSetting.dl): HOME's demo tracks in the setting variant of the
// tile grid, the MASTER meter and track 1's pad settings (VELOCITY ON, CHOKE --, PAD COLOR RED, MOTION REC OFF, MUTE
// MODE STOP SOUND).
#include "snapshot/Screens.h"

TEST_CASE("snapshot.trackSetting: TRACK SETTING is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "trackSetting", "trackSetting");
}
