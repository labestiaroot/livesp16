// UTILITY's list pages against v1's frames (tests/snapshot/v1/utility*.dl): the SettingsList body with v1's rows, the
// UTILITY settings' defaults (gui/screens/utility/SettingsColumns.h) and the device data v1's capture had (no
// providers: no audio device, no MIDI port, no library location — the UtilityView below is empty). The breadcrumb
// differs: a sub-page's parent is now its category (UTILITY › MIDI › MIDI PORTS). UTILITY itself is the category panel
// (SettingsHub.cpp), not v1's single list, so its v1 frame (utility.dl) is not compared; the behaviour cases below
// cover it.
#include "snapshot/Fixture.h"

#include "gui/core/Touch.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <catch_amalgamated.hpp>

namespace
{
void checkPage(std::string_view id, std::string_view golden)
{
    static const gui::screens::utility::UtilityView view{}; // v1's capture: every provider empty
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
TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI IN) renders PR-B3B Two-Layer rows deterministically",
          "[snapshot][b3b]")
{
    static const gui::screens::utility::UtilityView view{};
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    fx.views[std::string(gui::screens::utility::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.channelMapIn"));
    const auto& dl = fx.settle();
    std::vector<std::string> texts;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("MAPPING MODE"));
    CHECK(has("BY TRACK"));
    CHECK(has("RACK SELECTOR"));
    CHECK(has("TRACK 01"));
    CHECK(has("RESET"));
    const auto img = snapshot::render(dl, 1280, 768);
    CHECK(snapshot::compare(img, snapshot::render(dl, 1280, 768), "utility-channelMapIn-b3b").same());
}
TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI OUT) renders PR-B3B Two-Layer rows deterministically",
          "[snapshot][b3b]")
{
    static const gui::screens::utility::UtilityView view{};
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    fx.views[std::string(gui::screens::utility::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.channelMapOut"));
    const auto& dl = fx.settle();
    std::vector<std::string> texts;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("MAPPING MODE"));
    CHECK(has("BY TRACK"));
    CHECK(has("RACK SELECTOR"));
    CHECK(has("TRACK 01"));
    CHECK(has("RESET"));
    const auto img = snapshot::render(dl, 1280, 768);
    CHECK(snapshot::compare(img, snapshot::render(dl, 1280, 768), "utility-channelMapOut-b3b").same());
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

TEST_CASE(
    "snapshot.utility: UTILITY is a 2-pane modal; SHIFT+turn switches categories live and remembers active category",
    "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    const auto drew = [&](std::string_view text)
    {
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text)
                return true;
        return false;
    };
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    CHECK(fx.shell->current().modal);
    CHECK(drew("SEQUENCE FOLLOW")); // Category 0 (PLAYBACK) live immediately on right pane
    shiftTurn(fx, 1);               // SYNC
    CHECK(drew("SYNC SOURCE SELECT"));
    shiftTurn(fx, 1); // MIDI
    CHECK(drew("CHANNEL MAPPING"));
    shiftTurn(fx, 1); // PADS
    CHECK(drew("VELOCITY"));
    // Leaving and re-entering utility remembers category 3 (PADS).
    back(fx);
    REQUIRE(fx.shell->current().id == "home");
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    CHECK(drew("VELOCITY"));
    for (int i = 0; i < 6; ++i)
        shiftTurn(fx, 1); // steps through AUDIO -> DISPLAY -> SYSTEM -> INFO and clamps at category 7 (INFO)
    CHECK(drew("Version No."));
}

TEST_CASE("snapshot.utility: a tap on a sidebar category switches the right pane live without leaving utility",
          "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    const auto drew = [&](std::string_view text)
    {
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text)
                return true;
        return false;
    };
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    // Sidebar item 5 (DISPLAY): {104, 136 + 68*5 = 476, 240, 64} -> center (224, 508).
    tap(fx, 224, 508);
    CHECK(fx.shell->current().id == "utility");
    CHECK(drew("THEME"));
    // Sidebar item 2 (MIDI): {104, 136 + 68*2 = 272, 240, 64} -> center (224, 304).
    tap(fx, 224, 304);
    CHECK(fx.shell->current().id == "utility");
    CHECK(drew("CHANNEL MAPPING"));
    // Title band tap inside modal (y = 90, x = 640): absorbed, stays in utility.
    tap(fx, 640, 90);
    CHECK(fx.shell->current().id == "utility");
}

TEST_CASE("snapshot.utility: push on a › row opens its page, BACK returns through the category", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility"));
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

    REQUIRE(fx.shell->open("utility.midi"));
    REQUIRE(fx.shell->open("utility.channelMapIn"));
    fx.settle();
    back(fx);
    CHECK(fx.shell->current().id == "utility.midi");
}

TEST_CASE("snapshot.utility: every setting is on one category page (Plug-and-Play default + Developer Mode gating)",
          "[snapshot]")
{
    namespace u = gui::screens::utility;
    snapshot::TableSource values;
    u::UtilityView view; // a unit with a keyboard: every platform row offered
    view.backlight = view.standby = view.touchCalibration = true;
    using List = std::vector<std::string>;
    // PR-D2 D-16 Plug-and-Play defaults (developerMode == false): dev/desktop rows hidden.
    const std::pair<std::string_view, List> pages[] = {
        {"utility.playback",
         {"SEQUENCE FOLLOW", "PATTERN QUANTIZE", "PAD STARTS SEQUENCE", "PATTERN SWITCH", "SCENE BPM", "SONG END",
          "RESTART FX LFOS ON PLAY", "NUDGE AMOUNT", "MONITOR", "VOLUME",
          "COUNT IN"}}, // PR-C0b: MASTER LIMITER moved to AUDIO
        // PRO DJ LINK's and AUDIO IN OFFSET: only while it is the source; AUDIO IN SOURCE (AUDIO INPUT BPM too) always
        {"utility.sync", {"SYNC SOURCE SELECT", "AUDIO IN SOURCE", "LINK SETTING"}},
        {"utility.midi",
         {"CLOCK", "START/STOP/CONTINUE", "NOTE/CC", "CHANNEL MAPPING", "CHANNEL MAPPING RESET", "SONG POSITION",
          "CLOCK", "START/STOP/CONTINUE", "NOTE/CC", "CHANNEL MAPPING RESET", "SONG POSITION", "CHANNEL MAPPING",
          "MIDI OUT MODE (DIN)", "MIDI OUT MODE (USB)", "CC RESEND", "MIDI PORTS", "CONTROLLERS"}},
        {"utility.pads",
         {"VELOCITY", "CURVE", "THRESHOLD", "SENSITIVITY", "MODE SELECT RESPONSE", "PAD/BUTTON BRIGHTNESS",
          "MUTE LED BRIGHTNESS", "TOUCH PICKUP", "USER1 SETTING", "USER2 SETTING", "PITCH RANGE", "STRIP ACTS ON",
          "REPEAT ZONES", "REPEAT PRIORITY"}},
        {"utility.audio", // PR-C0b: ENGINE + LIMITERS (musician names) + ROUTING, always shown; ANALOG INPUT LIMITER
                          // only with the analog filter loop; MAIN..HEADPHONES shown but honestly disabled
         {"BUFFER SIZE", "AUDIO INTERFACE", "STRETCH ENGINE", "INPUT LATENCY", "MASTER LIMITER", "SOFT LIMITER",
          "AFS SEND", "AFS RETURN", "MAIN", "ASSIGN 3/4", "ASSIGN 5/6", "ASSIGN 7/8", "HEADPHONES"}},
        {"utility.display",
         {"LCD BRIGHTNESS", "SCREEN SAVER", "AMP ENV AUTO ZOOM", "DSP / CPU USAGE", "TOUCH PANEL CALIBRATION",
          "THEME"}},
        {"utility.system", {"AUTO STANDBY", "LIBRARY LOCATIONS", "DEVELOPER MODE", "RESUME", "AUTOSAVE"}},
        {"utility.info", {"Version No.", "DISK SPACE"}},
    };
    for (const auto& [page, labels] : pages)
    {
        INFO(page);
        CHECK(u::rowLabels(page, values, &view) == labels);
    }
    values.set("midi.syncSource", 0, 2); // PRO DJ LINK
    CHECK(u::rowLabels("utility.sync", values, &view) == List{"SYNC SOURCE SELECT", "MASTER PLAYER",
                                                              "PRO DJ LINK SYNC SETTING", "ALLOW ALL PLAYERS",
                                                              "AUDIO IN SOURCE", "LINK SETTING"});
    values.set("midi.syncSource", 0, 3); // AUDIO IN
    CHECK(u::rowLabels("utility.sync", values, &view) ==
          List{"SYNC SOURCE SELECT", "AUDIO IN SOURCE", "AUDIO IN OFFSET", "LINK SETTING"});
    const u::UtilityView desktop{}; // no backlight, standby or touch panel
    CHECK(u::rowLabels("utility.display", values, &desktop) == List{"AMP ENV AUTO ZOOM", "DSP / CPU USAGE", "THEME"});

    // PR-C0b: ANALOG INPUT LIMITER (formerly "HW LIMITER (IC5202)", developer-gated) is promoted out of Developer
    // Mode: it appears on utility.audio / utility.audioDevice whenever filter == "ANALOG (filter loop)", even with
    // developerMode == false, and never without the analog loop. The old names are gone for good.
    u::UtilityView unitAudio;
    unitAudio.filter = "ANALOG (filter loop)";
    const auto unitAudioRowsNoDev = u::rowLabels("utility.audio", values, &unitAudio);
    CHECK(std::find(unitAudioRowsNoDev.begin(), unitAudioRowsNoDev.end(), "ANALOG INPUT LIMITER") !=
          unitAudioRowsNoDev.end());
    CHECK(std::find(unitAudioRowsNoDev.begin(), unitAudioRowsNoDev.end(), "HW LIMITER (IC5202)") ==
          unitAudioRowsNoDev.end());
    CHECK(std::find(unitAudioRowsNoDev.begin(), unitAudioRowsNoDev.end(), "ANALOG LIMITER") ==
          unitAudioRowsNoDev.end());
    const auto unitDeviceRowsNoDev = u::rowLabels("utility.audioDevice", values, &unitAudio);
    CHECK(std::find(unitDeviceRowsNoDev.begin(), unitDeviceRowsNoDev.end(), "ANALOG INPUT LIMITER") !=
          unitDeviceRowsNoDev.end());
    const auto desktopAudioRowsNoDev = u::rowLabels("utility.audio", values, &desktop);
    CHECK(std::find(desktopAudioRowsNoDev.begin(), desktopAudioRowsNoDev.end(), "ANALOG INPUT LIMITER") ==
          desktopAudioRowsNoDev.end());

    // PR-D2 D-16: enabling system.developerMode reveals UI SCALE (shown but honestly disabled, PR-C0b), KEYBOARD MAP,
    // SIXTEEN EXTENSIONS & the audio dev rows (HYBRID / PARITY MODE under DEVELOPER, also disabled).
    values.set("system.developerMode", 0, 1.0f);
    CHECK(u::rowLabels("utility.display", values, &desktop) ==
          List{"AMP ENV AUTO ZOOM", "DSP / CPU USAGE", "THEME", "UI SCALE"});
    const auto unitAudioRows = u::rowLabels("utility.audio", values, &unitAudio);
    CHECK(std::find(unitAudioRows.begin(), unitAudioRows.end(), "ANALOG INPUT LIMITER") != unitAudioRows.end());
    CHECK(std::find(unitAudioRows.begin(), unitAudioRows.end(), "HYBRID") != unitAudioRows.end());
    CHECK(std::find(unitAudioRows.begin(), unitAudioRows.end(), "PARITY MODE") != unitAudioRows.end());
    const auto unitDeviceRows = u::rowLabels("utility.audioDevice", values, &unitAudio);
    CHECK(std::find(unitDeviceRows.begin(), unitDeviceRows.end(), "ANALOG INPUT LIMITER") != unitDeviceRows.end());
    CHECK(std::find(unitDeviceRows.begin(), unitDeviceRows.end(), "HYBRID") != unitDeviceRows.end());

    const auto desktopAudioRows = u::rowLabels("utility.audio", values, &desktop);
    CHECK(std::find(desktopAudioRows.begin(), desktopAudioRows.end(), "ANALOG INPUT LIMITER") ==
          desktopAudioRows.end());
    CHECK(std::find(desktopAudioRows.begin(), desktopAudioRows.end(), "HW LIMITER (IC5202)") == desktopAudioRows.end());
}

TEST_CASE("snapshot.utility: a preference edits live, BACK restores it and stays on the page", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    fx.shell->state().developerMode = true;
    fx.values.set("system.developerMode", 0, 1.0f);
    REQUIRE(fx.shell->open("utility.outputMap"));
    fx.settle();
    // PR-C0b: MAIN..HEADPHONES are honestly disabled now; the live preference exercised here is the enabled
    // first row, AFS SEND (audio.out.afsSend, default OFF).
    CHECK(fx.values.get("audio.out.afsSend", 0) == 0); // OFF
    push(fx);                                          // AFS SEND: edit
    turn(fx, 2);
    CHECK(fx.values.get("audio.out.afsSend", 0) == 2); // 3/4, live
    back(fx);
    CHECK(fx.shell->current().id == "utility.outputMap");
    CHECK(fx.values.get("audio.out.afsSend", 0) == 0);
    push(fx);
    turn(fx, 1);
    push(fx);                                          // commit
    CHECK(fx.values.get("audio.out.afsSend", 0) == 1); // 1/2
}

TEST_CASE("snapshot.utility: project values are written on commit only", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.channelMapIn"));
    fx.settle();
    turn(fx, 4); // MAPPING MODE (0) -> RACK SELECTOR (1) -> TRACK 01 (2) -> TRACK 02 (3) -> TRACK 03 (4)
    CHECK(fx.values.get("midi.in.rackTrackChannel", 2) == 3);
    push(fx);
    turn(fx, -3); // OFF, shown only
    CHECK(fx.values.get("midi.in.rackTrackChannel", 2) == 3);
    push(fx);
    CHECK(fx.values.get("midi.in.rackTrackChannel", 2) == 0);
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
    const auto tags = [](snapshot::ShellFixture& fx)
    {
        int n = 0;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == "EXPERIMENTAL")
                ++n;
        return n;
    };
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    fx.shell->state().developerMode = true;
    fx.values.set("system.developerMode", 0, 1.0f);
    u::UtilityView view;
    view.interfaces = {{"Scarlett 8i6 USB", "usb:Scarlett 8i6 USB|1235:8213", "", true}};
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.audioDevice"));
    CHECK(tags(fx) == 0); // INTERNAL, HYBRID off
    view.interfaceKey = view.interfaces[0].key;
    CHECK(tags(fx) == 1);
    // PR-C0b: HYBRID moved under the DEVELOPER section (and is honestly disabled): its row sits below the first
    // screenful of AUDIO DEVICE, so turning it on no longer adds a drawn EXPERIMENTAL tag on the opening screen.
    // (Its presence under DEVELOPER is asserted via rowLabels in the category-page case above.)
    fx.values.set("audio.hybrid", 0, 1);
    CHECK(tags(fx) == 1);
    view.interfaceKey.clear();
    CHECK(tags(fx) == 0); // HYBRID alone: still below the first screenful, no tag drawn

    REQUIRE(fx.shell->open("utility.sync"));
    CHECK(tags(fx) == 0);                   // INTERNAL
    fx.values.set("midi.syncSource", 0, 3); // AUDIO IN
    CHECK(tags(fx) == 1);
    fx.values.set("midi.syncSource", 0, 2); // PRO DJ LINK
    CHECK(tags(fx) == 0);
}
