// The physical UI in the application: GuiHost::control → app::SurfaceHost → surface::InputRouter, with the real GUI
// shell and its screens. The chords open the real screens (with their breadcrumb parent), the capture masks hand the
// screens their keys, and the status row follows REC and the MUTE key.
#include "app/GuiHost.h"
#include "app/SurfaceHost.h"

#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

using hal::Control;
using Kind = hal::ControlEvent::Kind;

namespace
{
struct Rig
{
    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, ""};
    double now = 1000.0;
    void ev(Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10;
    }
    void tap(Control c)
    {
        ev(Kind::Press, c);
        ev(Kind::Release, c, 0);
    }
    void shiftTap(Control c)
    {
        ev(Kind::Press, Control::Shift);
        tap(c);
        ev(Kind::Release, Control::Shift, 0);
    }
    std::string_view screen() { return gui.shell().current().id; }
    bool frame() { return gui.surface().frame(now, nullptr); }
};
} // namespace

TEST_CASE("surface in the app: chords open the screens, BACK returns to their parent")
{
    Rig r;
    r.frame();
    CHECK(r.screen() == "home");
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "sceneManager");
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "home");
    r.shiftTap(Control::PadModeTrack);
    CHECK(r.screen() == "sampling.live");
    r.tap(Control::Back);
    CHECK(r.screen() == "track.menu");
    r.tap(Control::Home);
    r.tap(Control::PadModeScale);
    r.shiftTap(Control::PadModeScale);
    CHECK(r.screen() == "track.playback.setScale");
    r.tap(Control::Back);
    CHECK(r.screen() == "track.playback");
}

TEST_CASE("surface in the app: pads select and mute, REC and the MUTE key reach the status row")
{
    Rig r;
    r.tap(Control::Pad4);
    CHECK(r.gui.shell().state().selectedTrack == 4);
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2);
    CHECK(r.bus.project().scenes[0].tracks[1].mute);
    CHECK(r.frame()); // input since the last frame: GuiHost draws
    CHECK_FALSE(r.frame());
    CHECK(r.gui.shell().state().padMuteView == gui::UiState::PadMuteView::Mute);
    r.tap(Control::Rec);
    r.frame();
    CHECK(r.gui.shell().state().recArmed);
}

TEST_CASE("surface in the app: UTILITY's MUTE LED BRIGHTNESS lights a muted pad at its level")
{
    Rig r;
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2); // mute track 2
    r.frame();
    const auto pad2 = [&r] {
        surface::LampFrame f;
        r.gui.surface().router().lamps(f, {}, r.now);
        return f[Control::Pad2];
    };
    CHECK(r.gui.surface().router().options().mutedPadLevel == 0); // OFF by default: the muted pad is dark
    CHECK(pad2().mode == surface::LampMode::Off);
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("lamps.mutedBrightness") != nullptr);
    values.set("lamps.mutedBrightness", 0, 3); // MEDIUM
    r.now += 1000;                             // the settings are read every 250 ms
    r.frame();
    CHECK(r.gui.surface().router().options().mutedPadLevel == surface::mutedPadLevel(3));
    CHECK(pad2().mode == surface::LampMode::Level);
    CHECK(pad2().level == surface::mutedPadLevel(3));
    values.set("lamps.mutedBrightness", 0, 0);
    r.now += 1000;
    r.frame();
    CHECK(pad2().mode == surface::LampMode::Off);
}

TEST_CASE("surface in the app: SEQUENCE takes the step keys; HOME's step keys enter triggers")
{
    Rig r;
    r.tap(Control::Step3); // HOME: step entry on the selected track 1
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
    r.gui.shell().open("track.sequence");
    CHECK(r.screen() == "track.sequence");
    r.tap(Control::Step3); // the screen's step editor, not the surface's
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
}

TEST_CASE("surface in the app: multi-step hold writes P-locks to every held step for lockable knobs only, and "
          "SequenceScreen tracks independent step presses",
          "[app][steps]")
{
    Rig r;
    r.frame();
    // Set triggers on steps 1, 5, 9 on HOME.
    r.tap(Control::Step1);
    r.tap(Control::Step5);
    r.tap(Control::Step9);
    const auto scope = r.gui.shell().state().trackScope();
    auto& values = r.gui.shell().values();
    const float baseVol = values.get("track.volume", scope);

    // Hold steps 1, 5, 9 simultaneously and turn Knob1 (track.volume, lockable).
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Press, Control::Step5);
    r.ev(Kind::Press, Control::Step9);
    CHECK(r.gui.shell().state().stepHeldMask == ((1u << 0) | (1u << 4) | (1u << 8)));
    CHECK(r.gui.shell().knobLockable(0));
    r.ev(Kind::Turn, Control::Knob1, 2);
    for (const int step : {1, 5, 9})
    {
        float locked = 0.0f;
        REQUIRE(values.lockOf("track.volume", scope, step, locked));
        CHECK(locked > baseVol);
    }
    float unlocked = 0.0f;
    CHECK_FALSE(values.lockOf("track.volume", scope, 2, unlocked));
    r.ev(Kind::Release, Control::Step9, 0);
    r.ev(Kind::Release, Control::Step5, 0);
    r.ev(Kind::Release, Control::Step1, 0);
    CHECK(r.gui.shell().state().stepHeldMask == 0);
    for (const int stepIdx : {0, 4, 8})
        CHECK(r.bus.project().scenes[0].patterns[0].cells[0][static_cast<std::size_t>(stepIdx)].trig == model::Trig::Full);

    // Open mixer.output where Knob4 (project.headphoneVolume) is non-lockable: writes zero P-locks.
    r.gui.shell().open("mixer.output");
    r.frame();
    REQUIRE_FALSE(r.gui.shell().knobLockable(3));
    const float baseHp = values.get("project.headphoneVolume", scope);
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Press, Control::Step5);
    r.ev(Kind::Turn, Control::Knob4, 3);
    r.ev(Kind::Release, Control::Step5, 0);
    r.ev(Kind::Release, Control::Step1, 0);
    for (const int step : {1, 5})
    {
        float hpLock = 0.0f;
        CHECK_FALSE(values.lockOf("project.headphoneVolume", scope, step, hpLock));
    }
    CHECK(values.get("project.headphoneVolume", scope) == Catch::Approx(baseHp));

    // SequenceScreen: swept/overlapping step presses track independently via pressMask_ without losing earlier steps.
    r.gui.shell().open("track.sequence");
    r.frame();
    REQUIRE(r.screen() == "track.sequence");
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Press, Control::Step5);
    r.ev(Kind::Release, Control::Step1, 0);
    r.ev(Kind::Release, Control::Step5, 0);
    const float baseOff = values.get("seq.offset", scope);
    r.ev(Kind::Turn, Control::Knob1, 1);
    for (const int step : {1, 5})
    {
        float off = 0.0f;
        REQUIRE(values.lockOf("seq.offset", scope, step, off));
        CHECK(off != Catch::Approx(baseOff));
    }
    float step2Off = 0.0f;
    CHECK_FALSE(values.lockOf("seq.offset", scope, 2, step2Off));
}
