// TRACK SETTING against v1's frame (tests/snapshot/v1/trackSetting.dl): HOME's demo tracks in the setting variant of the
// tile grid, the MASTER meter and track 1's pad settings (VELOCITY ON, CHOKE --, PAD COLOR RED, MOTION REC OFF, MUTE
// MODE STOP SOUND).
#include "snapshot/Screens.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"

TEST_CASE("snapshot.trackSetting: TRACK SETTING is v1's frame below ContextBar v2", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("trackSetting"));
    const auto d = fx.against("trackSetting");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowContextBar());
}

// ContextBar v2 menu buttons (DEVICES, SONG, UTILITY) & SCOPE pill + SHIFT+EXT.UTILITY -> TRACK SETTING.
TEST_CASE("snapshot.trackSetting: ContextBar v2 slots navigate cleanly and preserve selectedTrack",
          "[snapshot]")
{
    snapshot::ShellFixture fx;
    const auto tapRect = [&fx](const gui::RectF& b) {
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

    // SHIFT + ExtUtility opens trackSetting and preserves selectedTrack.
    hal::ControlEvent shiftDown{hal::ControlEvent::Kind::Press, hal::Control::Shift, 100};
    hal::ControlEvent extUtil{hal::ControlEvent::Kind::Press, hal::Control::ExtUtility, 100};
    hal::ControlEvent shiftUp{hal::ControlEvent::Kind::Release, hal::Control::Shift, 0};
    fx.shell->dispatch(shiftDown, fx.now);
    fx.shell->dispatch(extUtil, fx.now);
    fx.shell->dispatch(shiftUp, fx.now);
    fx.settle();
    REQUIRE(fx.shell->current().id == "trackSetting");
    CHECK(fx.shell->state().selectedTrack == 5);

    // PR-D2 ContextBar Menu navigation on non-modal Menu screens (modal screens absorb outside taps without click-through).
    for (const auto* screen : {"trackSetting", "mixer", "arranger", "sceneManager"})
    {
        CAPTURE(screen);
        REQUIRE(fx.shell->open(screen));
        fx.settle();
        REQUIRE(fx.shell->current().contextBar == gui::ContextBarKind::Menu);
        REQUIRE_FALSE(fx.shell->current().modal);
        tapRect(gui::layout::songBtn);
        CHECK(fx.shell->current().id == "arranger");
        CHECK(fx.shell->state().selectedTrack == 5);
        tapRect(gui::layout::busesBtn);
        CHECK(fx.shell->current().id == "device.matrix");
        CHECK(fx.shell->state().selectedTrack == 5);
        tapRect(gui::layout::utilityBtn);
        CHECK(fx.shell->current().id == "utility");
        CHECK(fx.shell->current().modal);
        CHECK(fx.shell->state().selectedTrack == 5);
        // Tap inside floating utility modal title bar (y=72, x=1024) is absorbed without click-through to SONG.
        tapRect(gui::layout::songBtn);
        CHECK(fx.shell->current().id == "utility");
        // Tap strictly outside L::modalPanel ({88, 64, 1104, 640}) on L::slotA (x=56, y=72) closes utility back to previous screen in Navigator history ("device.matrix") without clicking through to "project".
        tapRect(gui::layout::slotA);
        CHECK(fx.shell->current().id == "device.matrix");
        CHECK(fx.shell->state().selectedTrack == 5);
    }
}
