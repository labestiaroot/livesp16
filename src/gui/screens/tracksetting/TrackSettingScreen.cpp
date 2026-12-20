// TRACK SETTING (07-ui-design/screens/track-setting.md; UI-212/213, UID-525…531; v1 ui/screens/tracksetting): the pad
// settings of all 16 tracks — template content+meter, context bar menu (TRACKS selected), the TrackTile grid in its
// setting variant (VEL / CHOKE / #NN badges, chip and frame in the pad colour, so a PAD COLOR turn shows at once), the
// MASTER meter and the strip VELOCITY, CHOKE, PAD COLOR, MOTION REC, MUTE MODE of the selected track (track
// parameters, none lockable: a held step disables them, UI-204). Two track selections exchange track contents and
// sequences. The grid body is HOME's "TrackTile" (screens/home), which picks the setting variant for this screen id.
// v1's track.padVelocity is v2's env.velocitySensitive (TRK-032 / ENV-006: the same model field).
#include "gui/screens/Screens.h"

namespace gui::screens
{
namespace
{
constexpr StripSpec kTrackSettingStrip {
    "TRACK {track}", {"env.velocitySensitive", "track.choke", "track.colour", "track.motionRec", "track.muteMode", ""}};
} // namespace

void registerTrackSetting(ScreenRegistry& screens, BodyRegistry&)
{
    screens.add(ScreenSpec {.id = "trackSetting",
                            .title = "TRACK SETTING",
                            .parent = "home",
                            .body = BodyTemplate::ContentMeter,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "TrackTile",
                            .strip = kTrackSettingStrip,
                            .meter = params::MeterBusId::Master});
}
} // namespace gui::screens
