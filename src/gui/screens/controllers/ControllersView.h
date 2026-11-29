// What UTILITY › CONTROLLERS and UTILITY › KEYBOARD MAP show (v1 read io::controllers::hub() and keyRemap() directly):
// the views "utility.controllers" and "utility.keyboardMap", kept current by the app's controller layer. Null = no
// MIDI input port known / no key binding (CONTROLLERS: "0 connected", "No MIDI input ports").
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gui::screens::controllers
{
inline constexpr std::string_view kControllersView = "utility.controllers";
inline constexpr std::string_view kKeyboardMapView = "utility.keyboardMap";

struct ControllerPort
{
    enum class Role : std::uint8_t
    {
        Auto,
        Controller,
        Instrument
    };
    std::string name;        // the MIDI input port
    bool connected = false;  // connected now (else remembered in the controller settings)
    bool controller = false; // treated as a controller (ROLE, or AUTO's guess)
    Role role = Role::Auto;
    std::string profileName; // the profile in use
    bool profileAuto = true; // chosen by the port name (no profile saved)
    int curve = 3;           // PAD CURVE: 0–6 = HARD 3 … SOFT 3, 7 = FIXED
    int threshold = 5, sensitivity = 5, fixedVelocity = 100;
    std::array<int, base::kPads> trim {}; // PAD TRIM, −20…+20 velocity
    int lastVelocity = 0;                 // VELOCITY TEST: the last hit (0 = none)
};

struct ControllersView
{
    std::vector<ControllerPort> ports;
    int connected = 0; // connected controllers (the title band's "n connected")
    enum class Learn : std::uint8_t
    {
        Idle,
        Waiting, // MIDI LEARN armed on learnPort: "Move a control…"
        Captured // a message arrived: learnedText
    } learn = Learn::Idle;
    std::string learnPort, learnedText; // "CC 74  CH 1", "NOTE 36  CH 10", "START", …
    std::vector<std::string_view> logicalControls; // LOGICAL CONTROL's choices (the popup layer lists them)
    std::vector<std::string> profiles; // PROFILE's choices after "AUTO (by port name)" (controllers.setProfile b − 1)
    int selectedPort = -1;             // the last controllers.selectPort (the PROFILE popup's port)
};

struct KeyboardMapView
{
    struct Row
    {
        std::string_view control; // the logical control's name (hal::nameOf: "pad.1")
        std::string key;          // its key ("Z", "F1", "⌘C", "—")
    };
    std::vector<Row> rows; // one per logical control with a key, the default bindings' order (UI-120)
    int changed = 0;       // overridden bindings ("n changed")
    int capturing = -1;    // the row waiting for a key ("Press a key…"), −1 = none
};
} // namespace gui::screens::controllers
