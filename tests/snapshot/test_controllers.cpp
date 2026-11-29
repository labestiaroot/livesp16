// UTILITY › CONTROLLERS and UTILITY › KEYBOARD MAP against v1's frames (tests/snapshot/v1/utility_controllers.dl,
// utility_keyboardMap.dl), with the data v1's capture had: no MIDI input port, the default key bindings (v1
// io/controllers/profiles/KeyRemap.cpp kDefaults, one row per logical control, none changed).
#include "snapshot/Fixture.h"

#include "gui/screens/controllers/ControllersView.h"

#include <catch_amalgamated.hpp>

namespace
{
namespace sc = gui::screens::controllers;

sc::KeyboardMapView defaultKeys()
{
    using C = hal::Control;
    struct K
    {
        C control;
        std::string_view key;
    };
    static constexpr K keys[] = {
        {C::Pad1, "Z"}, {C::Pad2, "X"}, {C::Pad3, "C"}, {C::Pad4, "V"}, {C::Pad5, "A"}, {C::Pad6, "S"},
        {C::Pad7, "D"}, {C::Pad8, "F"}, {C::Pad9, "Q"}, {C::Pad10, "W"}, {C::Pad11, "E"}, {C::Pad12, "R"},
        {C::Pad13, "1"}, {C::Pad14, "2"}, {C::Pad15, "3"}, {C::Pad16, "4"},
        {C::Step1, "5"}, {C::Step2, "6"}, {C::Step3, "7"}, {C::Step4, "8"}, {C::Step5, "9"}, {C::Step6, "0"},
        {C::Step7, "-"}, {C::Step8, "="}, {C::Step9, "T"}, {C::Step10, "Y"}, {C::Step11, "U"}, {C::Step12, "I"},
        {C::Step13, "O"}, {C::Step14, "P"}, {C::Step15, "["}, {C::Step16, "]"},
        {C::Bar1, "F1"}, {C::Bar2, "F2"}, {C::Bar3, "F3"}, {C::Bar4, "F4"},
        {C::PadModeTrack, "F5"}, {C::PadModeMute, "F6"}, {C::PadModeSlice, "F7"}, {C::PadModeScale, "F8"},
        {C::Scene, "F9"}, {C::Pattern, "F10"}, {C::StripMode, "F11"}, {C::StripHold, "F12"},
        {C::Play, "SPACE"}, {C::Stop, "B"}, {C::Rec, "G"},
        {C::SelectorPush, "RETURN"}, {C::Back, "ESC"}, {C::Home, "`"}, {C::ExtClear, "DEL"},
        {C::ExtTap, "N"}, {C::ExtCue, "M"}, {C::ExtErase, "J"}, {C::ExtAccent, "K"},
        {C::ExtNudgeDown, ";"}, {C::ExtNudgeUp, "'"},
        {C::ExtCopy, "\xE2\x8C\x98" "C"}, {C::ExtPaste, "\xE2\x8C\x98" "V"}, {C::ExtUndo, "\xE2\x8C\x98" "Z"},
        {C::ExtRedo, "\xE2\x87\xA7\xE2\x8C\x98" "Z"},
        {C::ExtMixer, "\xE2\x8C\x98" "1"}, {C::ExtBrowse, "\xE2\x8C\x98" "2"}, {C::ExtUtility, "\xE2\x8C\x98" "3"},
        {C::ExtProject, "\xE2\x8C\x98" "4"},
    };
    sc::KeyboardMapView v;
    for (const auto& k : keys)
        v.rows.push_back({hal::nameOf(k.control), std::string(k.key)});
    return v;
}
} // namespace

TEST_CASE("snapshot.controllers: CONTROLLERS is v1's frame below the breadcrumb", "[snapshot]")
{
    static const sc::ControllersView view {}; // no MIDI input port
    snapshot::ShellFixture fx;
    fx.views[std::string(sc::kControllersView)] = &view;
    REQUIRE(fx.shell->open("utility.controllers"));
    const auto d = fx.against("utility_controllers");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowStatusRow()); // the breadcrumb names the UTILITY category
}

TEST_CASE("snapshot.controllers: KEYBOARD MAP is v1's frame below the breadcrumb", "[snapshot]")
{
    static const auto view = defaultKeys();
    REQUIRE(view.rows.size() == 65); // v1's default bindings: 65 logical controls
    snapshot::ShellFixture fx;
    fx.views[std::string(sc::kKeyboardMapView)] = &view;
    REQUIRE(fx.shell->open("utility.keyboardMap"));
    const auto d = fx.against("utility_keyboardMap");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowStatusRow()); // the breadcrumb names the UTILITY category
}
