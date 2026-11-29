// KEYBOARD MAP on the Linux desktop (platform/linux/input/KeyBindings): the default map's rows, a capture through the
// KeyMap (the next key binds; Esc cancels; reserved keys are refused), the moved control no longer answers to its old
// key and the key's previous control is left without one, reset, and the overrides as preference text.
#include "platform/linux/input/KeyBindings.h"
#include "platform/linux/input/KeyMap.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

using namespace platform::linux_desktop;
using hal::Control;

namespace
{
const hal::KeyBindings::Row& row(const std::vector<hal::KeyBindings::Row>& rows, Control c)
{
    const auto it = std::find_if(rows.begin(), rows.end(), [&](const auto& r) { return r.control == c; });
    REQUIRE(it != rows.end());
    return *it;
}

std::vector<hal::ControlEvent> tap(KeyMap& map, int code, unsigned mods = 0)
{
    std::vector<hal::ControlEvent> out;
    map.key(code, mods, true, false, 0, out);
    map.key(code, mods, false, false, 0, out);
    return out;
}
} // namespace

TEST_CASE("key bindings: capture, the moved and the robbed control, reset, save / restore")
{
    KeyBindings keys;
    KeyMap map;
    map.setResolver(&keys);
    auto rows = keys.rows();
    CHECK(row(rows, hal::pad(1)).key == "Z");
    CHECK(row(rows, Control::Play).key == "SPACE");
    CHECK(row(rows, Control::Bar1).key == "F1");
    CHECK(row(rows, Control::Back).key == "ESC");
    CHECK_FALSE(row(rows, hal::pad(1)).changed);
    CHECK(std::is_sorted(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.control < b.control; }));
    CHECK_FALSE(keys.capture(Control::Selector)); // no key row (the encoder keys are fixed)

    REQUIRE(keys.capture(hal::pad(1)));
    CHECK(keys.capturing() == hal::pad(1));
    CHECK(tap(map, kKeyLeft).empty()); // reserved: refused, still waiting
    CHECK(tap(map, 'c', kModCtrl).empty());
    CHECK(keys.capturing() == hal::pad(1));
    const auto before = keys.revision();
    CHECK(tap(map, 'p').empty()); // taken by the capture
    CHECK(keys.capturing() == Control::Count);
    CHECK(keys.revision() != before);
    rows = keys.rows();
    CHECK(row(rows, hal::pad(1)).key == "P");
    CHECK(row(rows, hal::pad(1)).changed);
    CHECK(row(rows, hal::step(14)).key == "\xE2\x80\x94"); // P was step 14's
    CHECK(row(rows, hal::step(14)).changed);

    auto e = tap(map, 'p');
    REQUIRE(e.size() == 2);
    CHECK(e[0].control == hal::pad(1));
    CHECK(e[0].value == 100); // still a pad: its velocity
    CHECK(tap(map, 'z').empty()); // the old key no longer plays it
    CHECK(tap(map, 'z', kModCmd).size() == 2); // ⌘Z: UNDO, not remappable

    // Esc cancels a capture.
    REQUIRE(keys.capture(Control::Play));
    CHECK(tap(map, kKeyEscape).empty());
    CHECK(keys.capturing() == Control::Count);
    CHECK(row(keys.rows(), Control::Play).key == "SPACE");

    // Preference text round trip.
    const auto text = keys.save();
    CHECK(text == "pad.1=112");
    KeyBindings other;
    other.restore(text + ",nonsense,play=-3,step.2=" + std::to_string(kKeyUp));
    CHECK(row(other.rows(), hal::pad(1)).key == "P");
    CHECK(row(other.rows(), Control::Play).key == "SPACE");
    CHECK(row(other.rows(), hal::step(2)).key == "6");

    keys.reset(hal::pad(1));
    rows = keys.rows();
    CHECK(row(rows, hal::pad(1)).key == "Z");
    CHECK(row(rows, hal::step(14)).key == "P");
    CHECK(keys.save().empty());
    e = tap(map, 'p');
    REQUIRE_FALSE(e.empty());
    CHECK(e[0].control == hal::step(14));
}
