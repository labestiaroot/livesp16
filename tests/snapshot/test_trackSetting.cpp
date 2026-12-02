// TRACK SETTING against v1's frame (tests/snapshot/v1/trackSetting.dl): HOME's demo tracks in the setting variant of the
// tile grid, the MASTER meter and track 1's pad settings (VELOCITY ON, CHOKE --, PAD COLOR RED, MOTION REC OFF, MUTE
// MODE STOP SOUND).
#include "snapshot/Screens.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"

TEST_CASE("snapshot.trackSetting: TRACK SETTING is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "trackSetting", "trackSetting");
}

// The context bar's TRACKS button: TRACK SETTING from HOME, a HOME shortcut on every other screen that shows the menu
// buttons (TRACK SETTING itself included); the selected track stays.
TEST_CASE("snapshot.trackSetting: TRACKS opens TRACK SETTING from HOME and returns HOME from the other screens",
          "[snapshot]")
{
    snapshot::ShellFixture fx;
    const auto tapTracks = [&fx] { // a tap on the context bar's first menu button
        const auto b = gui::layout::menuButton(0);
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>((b.x + b.w / 2) / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>((b.y + b.h / 2) / gui::touch::kToCanvas);
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.now);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.now);
        fx.settle();
    };
    fx.shell->selectTrack(5);
    REQUIRE(fx.shell->current().id == "home");
    tapTracks();
    REQUIRE(fx.shell->current().id == "trackSetting");
    tapTracks();
    CHECK(fx.shell->current().id == "home");
    for (const auto* screen : {"mixer", "arranger", "utility", "utility.pads", "project", "sceneManager"})
    {
        CAPTURE(screen);
        REQUIRE(fx.shell->open(screen));
        fx.settle();
        REQUIRE(fx.shell->current().contextBar == gui::ContextBarKind::Menu); // the menu buttons are shown
        tapTracks();
        CHECK(fx.shell->current().id == "home");
        CHECK(fx.shell->state().selectedTrack == 5); // the selection survives the return
    }
}
