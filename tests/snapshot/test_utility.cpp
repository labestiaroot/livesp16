// UTILITY's list pages against v1's frames (tests/snapshot/v1/utility*.dl): the SettingsList body with v1's rows, the
// UTILITY settings' defaults (gui/screens/utility/SettingsColumns.h) and the device data v1's capture had (no
// providers: no audio device, no MIDI port, no library location — the UtilityView below is empty). The breadcrumb
// differs: a sub-page's parent is now its category (UTILITY › MIDI › MIDI PORTS). UTILITY itself is the category panel
// (SettingsHub.cpp), not v1's single list, so its v1 frame (utility.dl) is not compared; the behaviour cases below
// cover it.
#include "snapshot/Fixture.h"

#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/core/Touch.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <catch_amalgamated.hpp>

namespace
{
void checkPage(std::string_view id, std::string_view golden)
{
    static const gui::screens::utility::UtilityView view {}; // v1's capture: every provider empty
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    fx.views[std::string(gui::screens::utility::kUtilityView)] = &view;
    REQUIRE(fx.shell->open(id));
    fx.settle();
    REQUIRE(fx.shell->current().id == id);
    const auto d = fx.against(golden);
    INFO(golden << ": differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1
                << "]");
    CHECK(d.sameBelowContextBar());
}
} // namespace

TEST_CASE("snapshot.utility: AUDIO DEVICE is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.audioDevice", "utility_audioDevice");
}
TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI IN) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.channelMapIn", "utility_channelMapIn");
}
TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI OUT) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.channelMapOut", "utility_channelMapOut");
}
TEST_CASE("snapshot.utility: MIDI PORTS is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.midiPorts", "utility_midiPorts");
}
TEST_CASE("snapshot.utility: OUTPUT CHANNEL MAP is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.outputMap", "utility_outputMap");
}
TEST_CASE("snapshot.utility: LIBRARY LOCATIONS is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.library", "utility_library");
}

// ---- behaviour (v1 tests/ui/UtilityTest.cpp's core cases): focus, sub-pages, editing through the ParamSource ----
namespace
{
using Kind = hal::ControlEvent::Kind;
void send(snapshot::ShellFixture& fx, Kind kind, hal::Control c, int value = 0)
{
    hal::ControlEvent e;
    e.kind = kind;
    e.control = c;
    e.value = static_cast<std::int16_t>(value);
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}
void turn(snapshot::ShellFixture& fx, int detents)
{
    send(fx, Kind::Turn, hal::Control::Selector, detents);
}
void push(snapshot::ShellFixture& fx)
{
    send(fx, Kind::Press, hal::Control::SelectorPush);
    send(fx, Kind::Release, hal::Control::SelectorPush);
}
void back(snapshot::ShellFixture& fx)
{
    send(fx, Kind::Press, hal::Control::Back);
    send(fx, Kind::Release, hal::Control::Back);
}
} // namespace

void shiftTurn(snapshot::ShellFixture& fx, int detents)
{
    send(fx, Kind::Press, hal::Control::Shift);
    turn(fx, detents);
    send(fx, Kind::Release, hal::Control::Shift);
}
void tap(snapshot::ShellFixture& fx, float canvasX, float canvasY)
{
    hal::ControlEvent e;
    e.kind = Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(canvasX / gui::touch::kToCanvas);
    e.y = static_cast<std::int16_t>(canvasY / gui::touch::kToCanvas);
    e.value = gui::touch::kDown;
    fx.shell->dispatch(e, fx.now);
    e.value = gui::touch::kUp;
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}

TEST_CASE("snapshot.utility: UTILITY is a panel of categories; BACK returns to the category's tile", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    push(fx); // the first tile
    CHECK(fx.shell->current().id == "utility.playback");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility");
    turn(fx, 3); // PLAYBACK → SYNC → MIDI → PADS & STRIP
    push(fx);
    CHECK(fx.shell->current().id == "utility.pads");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility");
    push(fx); // the remembered tile
    CHECK(fx.shell->current().id == "utility.pads");
    back(fx);
    shiftTurn(fx, 1); // SHIFT + turn: the tile below (PADS & STRIP → INFORMATION)
    push(fx);
    CHECK(fx.shell->current().id == "utility.info");
    back(fx);
    turn(fx, 20); // clamps on the last tile
    push(fx);
    CHECK(fx.shell->current().id == "utility.info");
}

TEST_CASE("snapshot.utility: a tap on a tile opens its category", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    tap(fx, 16 + 1 * 316 + 150, 216 + 184 + 16 + 92); // second row, second column: DISPLAY
    CHECK(fx.shell->current().id == "utility.display");
    back(fx);
    tap(fx, 16 + 2 * 316 + 150, 216 + 92); // MIDI
    CHECK(fx.shell->current().id == "utility.midi");
    back(fx);
    tap(fx, 640, 170); // the title band: nothing
    CHECK(fx.shell->current().id == "utility");
}

TEST_CASE("snapshot.utility: push on a › row opens its page, BACK returns through the category", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.pads"));
    fx.settle();
    shiftTurn(fx, 1); // TOUCH STRIP: USER1 SETTING
    turn(fx, 1);      // USER2 SETTING
    push(fx);
    CHECK(fx.shell->current().id == "utility.touchStrip.user2");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility.pads");
    push(fx); // the remembered row (UID-879)
    CHECK(fx.shell->current().id == "utility.touchStrip.user2");
    back(fx);
    back(fx);
    CHECK(fx.shell->current().id == "utility");

    REQUIRE(fx.shell->open("utility.channelMapIn"));
    fx.settle();
    back(fx);
    CHECK(fx.shell->current().id == "utility.midi");
}

TEST_CASE("snapshot.utility: every setting is on one category page", "[snapshot]")
{
    namespace u = gui::screens::utility;
    snapshot::TableSource values;
    u::UtilityView view; // a unit with a keyboard: every platform row offered
    view.backlight = view.standby = view.touchCalibration = true;
    using List = std::vector<std::string>;
    const std::pair<std::string_view, List> pages[] = {
        {"utility.playback",
         {"PATTERN QUANTIZE", "PAD STARTS SEQUENCE", "PATTERN SWITCH", "SCENE BPM", "SONG END",
          "RESTART FX LFOS ON PLAY", "MONITOR", "VOLUME", "COUNT IN"}},
        // PRO DJ LINK's and AUDIO IN OFFSET: only while it is the source; AUDIO IN SOURCE (AUDIO INPUT BPM too) always
        {"utility.sync", {"SYNC SOURCE SELECT", "AUDIO IN SOURCE", "LINK SETTING"}},
        {"utility.midi",
         {"CLOCK", "START/STOP/CONTINUE", "NOTE/CC", "CHANNEL MAPPING", "CHANNEL MAPPING RESET", "SONG POSITION",
          "CLOCK", "START/STOP/CONTINUE", "NOTE/CC", "CHANNEL MAPPING RESET", "SONG POSITION", "CHANNEL MAPPING",
          "MIDI OUT MODE (DIN)", "MIDI OUT MODE (USB)", "MIDI PORTS", "CONTROLLERS"}},
        {"utility.pads",
         {"VELOCITY", "CURVE", "THRESHOLD", "SENSITIVITY", "MODE SELECT RESPONSE", "PAD/BUTTON BRIGHTNESS",
          "MUTE LED BRIGHTNESS", "USER1 SETTING", "USER2 SETTING", "PITCH RANGE", "STRIP ACTS ON", "REPEAT ZONES",
          "REPEAT PRIORITY"}},
        {"utility.audio",
         {"AUDIO INTERFACE", "HYBRID", "DEVICE", "SAMPLE RATE", "BUFFER SIZE", "INPUT CHANNELS", "FILTER",
          "PARITY MODE", "INPUT LATENCY", "STRETCH ENGINE", "MAIN", "ASSIGN 3/4", "ASSIGN 5/6", "ASSIGN 7/8",
          "HEADPHONES", "AFS SEND", "AFS RETURN"}},
        {"utility.display",
         {"LCD BRIGHTNESS", "SCREEN SAVER", "THEME", "UI SCALE", "AMP ENV AUTO ZOOM", "DSP / CPU USAGE",
          "TOUCH PANEL CALIBRATION"}},
        {"utility.system",
         {"AUTO STANDBY", "RESUME", "AUTOSAVE", "LIBRARY LOCATIONS", "KEYBOARD MAP", "SIXTEEN EXTENSIONS"}},
        {"utility.info", {"Version No.", "DISK SPACE"}},
    };
    for (const auto& [page, labels] : pages)
    {
        INFO(page);
        CHECK(u::rowLabels(page, values, &view) == labels);
    }
    values.set("midi.syncSource", 0, 2); // PRO DJ LINK
    CHECK(u::rowLabels("utility.sync", values, &view) ==
          List {"SYNC SOURCE SELECT", "MASTER PLAYER", "PRO DJ LINK SYNC SETTING", "AUDIO IN SOURCE", "LINK SETTING"});
    values.set("midi.syncSource", 0, 3); // AUDIO IN
    CHECK(u::rowLabels("utility.sync", values, &view) ==
          List {"SYNC SOURCE SELECT", "AUDIO IN SOURCE", "AUDIO IN OFFSET", "LINK SETTING"});
    const u::UtilityView desktop {}; // no backlight, standby or touch panel
    CHECK(u::rowLabels("utility.display", values, &desktop) ==
          List {"THEME", "UI SCALE", "AMP ENV AUTO ZOOM", "DSP / CPU USAGE"});

    // C10: HW LIMITER (IC5202) appears on utility.audio / utility.audioDevice only when filter == "ANALOG (filter loop)".
    u::UtilityView unitAudio;
    unitAudio.filter = "ANALOG (filter loop)";
    const auto unitAudioRows = u::rowLabels("utility.audio", values, &unitAudio);
    CHECK(std::find(unitAudioRows.begin(), unitAudioRows.end(), "HW LIMITER (IC5202)") != unitAudioRows.end());
    const auto unitDeviceRows = u::rowLabels("utility.audioDevice", values, &unitAudio);
    CHECK(std::find(unitDeviceRows.begin(), unitDeviceRows.end(), "HW LIMITER (IC5202)") != unitDeviceRows.end());

    const auto desktopAudioRows = u::rowLabels("utility.audio", values, &desktop);
    CHECK(std::find(desktopAudioRows.begin(), desktopAudioRows.end(), "HW LIMITER (IC5202)") == desktopAudioRows.end());
}

TEST_CASE("snapshot.utility: a preference edits live, BACK restores it and stays on the page", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.outputMap"));
    fx.settle();
    CHECK(fx.values.get("audio.out.main", 0) == 1); // 1/2
    push(fx);                                       // MAIN: edit
    turn(fx, 2);
    CHECK(fx.values.get("audio.out.main", 0) == 3); // 5/6, live
    back(fx);
    CHECK(fx.shell->current().id == "utility.outputMap");
    CHECK(fx.values.get("audio.out.main", 0) == 1);
    push(fx);
    turn(fx, 1);
    push(fx); // commit
    CHECK(fx.values.get("audio.out.main", 0) == 2);
}

TEST_CASE("snapshot.utility: project values are written on commit only", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.channelMapIn"));
    fx.settle();
    turn(fx, 2); // TRACK 3
    CHECK(fx.values.get("midi.in.channel", 2) == 3);
    push(fx);
    turn(fx, -3); // OFF, shown only
    CHECK(fx.values.get("midi.in.channel", 2) == 3);
    push(fx);
    CHECK(fx.values.get("midi.in.channel", 2) == 0);
}

TEST_CASE("snapshot.utility: PITCH RANGE steps the ribbon's symmetric range", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.pads"));
    fx.settle();
    shiftTurn(fx, 1); // TOUCH STRIP: USER1 SETTING
    turn(fx, 2);      // PITCH RANGE: its list popup opens on ±2
    push(fx);
    CHECK(fx.shell->popupDepth() == 1);
    turn(fx, 2); // ±2 → ±4
    push(fx);
    fx.settle();
    CHECK(fx.values.get("ribbon.pitchTop", 0) == 400);
    CHECK(fx.values.get("ribbon.pitchBottom", 0) == -400);
}

TEST_CASE("snapshot.utility: EXPERIMENTAL tags AUDIO IN sync, an external AUDIO INTERFACE and HYBRID on", "[snapshot]")
{
    namespace u = gui::screens::utility;
    const auto tags = [](snapshot::ShellFixture& fx) {
        int n = 0;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == "EXPERIMENTAL")
                ++n;
        return n;
    };
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.interfaces = {{"Scarlett 8i6 USB", "usb:Scarlett 8i6 USB|1235:8213", "", true}};
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.audioDevice"));
    CHECK(tags(fx) == 0); // INTERNAL, HYBRID off
    view.interfaceKey = view.interfaces[0].key;
    CHECK(tags(fx) == 1);
    fx.values.set("audio.hybrid", 0, 1);
    CHECK(tags(fx) == 2);
    view.interfaceKey.clear();
    CHECK(tags(fx) == 1); // HYBRID alone

    REQUIRE(fx.shell->open("utility.sync"));
    CHECK(tags(fx) == 0); // INTERNAL
    fx.values.set("midi.syncSource", 0, 3); // AUDIO IN
    CHECK(tags(fx) == 1);
    fx.values.set("midi.syncSource", 0, 2); // PRO DJ LINK
    CHECK(tags(fx) == 0);
}
