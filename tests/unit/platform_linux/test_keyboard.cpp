// Keyboard input of the Linux desktop: X keysyms → KeyMap codes, the UI-120 map, the strip wheel. Ported from v1
// tests/unit/platform/test_linux_input.
#include "platform/linux/input/KeyMap.h"
#include "platform/linux/input/StripWheel.h"
#include "platform/linux/input/XKeyMap.h"

#include <catch_amalgamated.hpp>

// After Catch: X.h defines None, Always … as macros.
#include <X11/X.h>
#include <X11/keysym.h>

#include <vector>

using namespace platform::linux_desktop;
using Kind = hal::ControlEvent::Kind;

TEST_CASE("x keysyms map to the KeyMap codes")
{
    CHECK(keyCodeForKeysym(XK_a) == 'a');
    CHECK(keyCodeForKeysym(XK_A) == 'a');
    CHECK(keyCodeForKeysym(XK_z) == 'z');
    CHECK(keyCodeForKeysym(XK_1) == '1');
    CHECK(keyCodeForKeysym(XK_minus) == '-');
    CHECK(keyCodeForKeysym(XK_bracketleft) == '[');
    CHECK(keyCodeForKeysym(XK_grave) == '`');
    CHECK(keyCodeForKeysym(XK_space) == ' ');
    CHECK(keyCodeForKeysym(XK_F1) == kKeyF1);
    CHECK(keyCodeForKeysym(XK_F12) == kKeyF1 + 11);
    CHECK(keyCodeForKeysym(XK_Left) == kKeyLeft);
    CHECK(keyCodeForKeysym(XK_Right) == kKeyRight);
    CHECK(keyCodeForKeysym(XK_Up) == kKeyUp);
    CHECK(keyCodeForKeysym(XK_Down) == kKeyDown);
    CHECK(keyCodeForKeysym(XK_Return) == kKeyReturn);
    CHECK(keyCodeForKeysym(XK_KP_Enter) == kKeyReturn);
    CHECK(keyCodeForKeysym(XK_Escape) == kKeyEscape);
    CHECK(keyCodeForKeysym(XK_Home) == kKeyHome);
    CHECK(keyCodeForKeysym(XK_Delete) == kKeyDelete);
    CHECK(keyCodeForKeysym(XK_BackSpace) == kKeyBackspace);
    CHECK(keyCodeForKeysym(XK_Shift_L) == 0);
    CHECK(keyCodeForKeysym(XK_Tab) == 0);
    CHECK(keyCodeForKeysym(XK_eacute) == 0);

    CHECK(modsForState(0) == 0);
    CHECK(modsForState(ShiftMask) == kModShift);
    CHECK(modsForState(ControlMask | Mod1Mask) == (kModCtrl | kModAlt));
    CHECK(modsForState(Mod4Mask | LockMask | Mod2Mask) == kModCmd); // Caps/Num Lock ignored
    CHECK(modifierForKeysym(XK_Shift_R) == kModShift);
    CHECK(modifierForKeysym(XK_Control_L) == kModCtrl);
    CHECK(modifierForKeysym(XK_Alt_L) == kModAlt);
    CHECK(modifierForKeysym(XK_Super_L) == kModCmd);
    CHECK(modifierForKeysym(XK_a) == 0);

    // Through the UI-120 map: the a key is pad 5, z pad 1, space play.
    KeyMap map;
    std::vector<hal::ControlEvent> out;
    map.key(keyCodeForKeysym(XK_a), 0, true, false, 0, out);
    map.key(keyCodeForKeysym(XK_space), 0, true, false, 0, out);
    REQUIRE(out.size() == 2);
    CHECK(out[0].control == hal::pad(5));
    CHECK(out[1].control == hal::Control::Play);
}

TEST_CASE("key map: pads, repeats, accent, fine turns and releases")
{
    KeyMap map;
    std::vector<hal::ControlEvent> out;
    REQUIRE(map.key('z', 0, true, false, 10, out));
    REQUIRE(out.back().control == hal::pad(1));
    REQUIRE(out.back().value == 100);
    REQUIRE(out.back().timeNs == 10);
    REQUIRE(map.key('z', 0, true, true, 11, out)); // auto-repeat: ignored for pads
    REQUIRE(out.size() == 1);
    REQUIRE(map.key('z', 0, false, false, 12, out));
    REQUIRE(out.back().kind == Kind::Release);

    out.clear();
    map.key('k', 0, true, false, 0, out); // ext.accent held → pads at 127
    map.key('x', 0, true, false, 0, out);
    REQUIRE(out.back().control == hal::pad(2));
    REQUIRE(out.back().value == 127);

    out.clear();
    map.key(kKeyRight, 0, true, false, 0, out); // focus column 2
    map.key(kKeyUp, kModAlt, true, false, 0, out); // fine: wrapped in Shift
    REQUIRE(out.size() == 3);
    REQUIRE(out[0].control == hal::Control::Shift);
    REQUIRE(out[1].control == hal::knob(2));
    REQUIRE(out[1].value == 1);
    REQUIRE(out[2].kind == Kind::Release);

    out.clear();
    map.releaseAll(5, out); // focus lost: the held accent and pad come up
    REQUIRE(out.size() == 2);
    for (const auto& e : out)
        REQUIRE(e.kind == Kind::Release);

    out.clear();
    REQUIRE(map.key('z', kModCmd, true, false, 0, out));
    REQUIRE(out.back().control == hal::Control::ExtUndo);
    map.setTextMode(true);
    REQUIRE_FALSE(map.key('a', 0, true, false, 0, out));
    REQUIRE(map.key(kKeyEscape, 0, true, false, 0, out));
    REQUIRE(out.back().control == hal::Control::Back);
}

namespace
{
struct SwapPlay final : KeyResolver
{
    bool offer(int, unsigned) override { return false; }
    hal::Control resolve(int code, unsigned, hal::Control fallback) override
    {
        return code == ' ' ? hal::Control::Stop : fallback;
    }
};
} // namespace

TEST_CASE("key map: a resolver remaps keys")
{
    KeyMap map;
    SwapPlay remap;
    map.setResolver(&remap);
    std::vector<hal::ControlEvent> out;
    map.key(' ', 0, true, false, 0, out);
    REQUIRE(out.back().control == hal::Control::Stop);
}

TEST_CASE("strip wheel: touch, move, lift")
{
    StripWheel s;
    const auto a = s.wheel(1, 1);
    REQUIRE(a.kind == Kind::Touch);
    REQUIRE(a.value == 64 + StripWheel::kStep);
    const auto b = s.wheel(-20, 2);
    REQUIRE(b.kind == Kind::Value);
    REQUIRE(b.value == 0);
    const auto c = s.lift(3);
    REQUIRE(c.has_value());
    REQUIRE(c->kind == Kind::Release);
    REQUIRE_FALSE(s.lift(4).has_value());
}
