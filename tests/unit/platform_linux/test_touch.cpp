// Touch devices on the desktop: the first finger is the unit's single-touch screen (FirstTouch, used by the X11
// XInput2 and the Wayland wl_touch readers), and the X11 window selects XInput2 touch events where the server has 2.2.
#include "base/os/Process.h"
#include "platform/linux/input/FirstTouch.h"
#include "platform/linux/input/X11Input.h"
#include "platform/shared/linux/display/X11Window.h"

#include <catch_amalgamated.hpp>

using platform::linux_desktop::FirstTouch;

TEST_CASE("the first finger is the touch screen, the others wait until it lifts", "[platform_linux][touch]")
{
    FirstTouch t;
    CHECK_FALSE(t.active());
    CHECK(t.begin(7));
    CHECK_FALSE(t.begin(8)); // a second finger is ignored
    CHECK(t.update(7));
    CHECK_FALSE(t.update(8));
    CHECK_FALSE(t.end(8));
    CHECK(t.active());
    CHECK(t.end(7));
    CHECK_FALSE(t.active());
    CHECK_FALSE(t.update(7)); // lifted
    CHECK(t.begin(8));        // now the next finger may touch
    CHECK(t.cancel());
    CHECK_FALSE(t.cancel());
    CHECK_FALSE(t.end(8));
}

TEST_CASE("the X11 window selects XInput2 touch events", "[platform_linux][touch]")
{
    if (! base::os::environment("DISPLAY"))
        SKIP("no X display");
    platform::shared::linux_x11::X11WindowOptions o;
    o.managed = true;
    o.width = 160;
    o.height = 96;
    o.title = "livesp16 touch test";
    auto window = platform::shared::linux_x11::X11Window::open(o);
    if (! window)
        SKIP("no X display: " + window.error().detail);
    platform::shared::QueuedPanel panel {hal::PanelCaps {}};
    platform::shared::QueuedTouch touch;
    platform::linux_desktop::X11Input input(*window.value(), 1, panel, touch);
    CHECK(input.touchSelected()); // XInput 2.2 is in every X server since 2012 (Xorg 1.12, XWayland, Xvfb)
    CHECK(input.pump());
}
