// The Wayland window of the Linux desktop: the wheel and key-repeat helpers, and a live window on a private headless
// KWin (kwin_wayland --virtual) when it is installed, else on the session's compositor, else skipped.
#if APP_LINUX_WAYLAND
#include "base/os/Process.h"
#include "base/os/Time.h"
#include "hal/Platform.h"
#include "platform/linux/display/WaylandWindow.h"
#include "platform/linux/input/WaylandInput.h"
#include "unit/platform_linux/WaylandCompositor.h"

#include <catch_amalgamated.hpp>

#include <linux/input-event-codes.h>

#include <signal.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <optional>

using namespace platform::linux_desktop;

TEST_CASE("the wheel: discrete steps of a mouse, 10-unit detents of a touchpad", "[wayland]")
{
    WheelSteps w;
    CHECK(w.discrete(1) == -1); // one step down = Selector −1
    CHECK(w.value(10.0) == 0);  // the value of that step is not counted twice
    CHECK(w.discrete(-2) == 2);
    CHECK(w.value(-20.0) == 0);
    // A touchpad: no discrete steps, the distance adds up.
    CHECK(w.value(4.0) == 0);
    CHECK(w.value(4.0) == 0);
    CHECK(w.value(4.0) == -1);
    CHECK(w.value(-15.0) == 1);
    w.stop(); // the rest of a gesture does not carry into the next
    CHECK(w.value(9.0) == 0);
    CHECK(w.value(-9.0) == 0);
}

TEST_CASE("fractional scales: the window is buffer / scale on the desktop, the buffer one screen pixel each",
          "[wayland]")
{
    CHECK(logicalWindowSize({1600, 960}, 1.2) == hal::Size {1333, 800});
    CHECK(logicalWindowSize({1600, 960}, 2.0) == hal::Size {800, 480}); // lint-ok: the logical screen
    CHECK(logicalWindowSize({1600, 960}, 1.0) == hal::Size {1600, 960});
    CHECK(logicalWindowSize({1600, 960}, 1.005) == hal::Size {1600, 960}); // rounding noise is no scale
    CHECK(logicalWindowSize({1600, 960}, 0.0) == hal::Size {1600, 960});

    ScreenInfo kde; // 2560 × 1440 at 120 %: wl_output says scale 2, xdg-output says 2133 × 1200
    kde.pixels = {2560, 1440};
    kde.integerScale = 2;
    kde.logical = {2133, 1200};
    kde.viewporter = true;
    CHECK(kde.fractional() == Catch::Approx(1.2).margin(0.001));
    CHECK(kde.windowPixels() == hal::Size {2560, 1440}); // with a viewport the window may use every pixel
    kde.viewporter = false;
    CHECK(kde.windowPixels() == hal::Size {2133, 1200}); // without, only the logical size
    ScreenInfo hidpi; // no xdg-output: the integer scale
    hidpi.pixels = {3840, 2160};
    hidpi.integerScale = 2;
    CHECK(hidpi.fractional() == 2.0);
    CHECK(hidpi.windowPixels() == hal::Size {1920, 1080});
}

TEST_CASE("display=auto leaves an undecorated Wayland window for XWayland's decorated one", "[wayland]")
{
    CHECK(keepWaylandWindow(true, false, true));        // KDE: decorated
    CHECK_FALSE(keepWaylandWindow(false, false, true)); // GNOME with XWayland: the X11 window
    CHECK(keepWaylandWindow(false, false, false));      // no X server: an undecorated window beats none
    CHECK(keepWaylandWindow(false, true, true));        // display=wayland
}

TEST_CASE("key repeat after the delay at the compositor's rate, never in bursts", "[wayland]")
{
    KeyRepeat r;
    r.setInfo(25, 600);
    const std::int64_t ms = 1'000'000;
    r.press(30, 0);
    CHECK(r.due(599 * ms) == 0);
    CHECK(r.due(600 * ms) == 1);
    CHECK(r.due(620 * ms) == 0);
    CHECK(r.due(640 * ms) == 1);
    CHECK(r.due(5000 * ms) == KeyRepeat::kMaxBurst); // a stalled loop
    CHECK(r.due(5000 * ms + 39 * ms) == 0);
    CHECK(r.due(5000 * ms + 40 * ms) == 1);
    r.release(31); // another key: no effect
    CHECK(r.key() == 30);
    r.release(30);
    CHECK(r.due(9000 * ms) == 0);
    r.setInfo(0, 600); // rate 0 = no repeat
    r.press(30, 0);
    CHECK(r.due(9000 * ms) == 0);
}

TEST_CASE("wayland keys: the level-0 keysym of the key position, like the X11 window", "[wayland]")
{
    if (keyCodeForEvdevKey("us", KEY_A) < 0)
        SKIP("no xkb data on this machine");
    CHECK(keyCodeForEvdevKey("us", KEY_A) == 'a');
    CHECK(keyCodeForEvdevKey("us", KEY_1) == '1');
    CHECK(keyCodeForEvdevKey("us", KEY_SPACE) == ' ');
    CHECK(keyCodeForEvdevKey("us", KEY_LEFT) == kKeyLeft);
    CHECK(keyCodeForEvdevKey("us", KEY_F12) == kKeyF1 + 11);
    CHECK(keyCodeForEvdevKey("us", KEY_ENTER) == kKeyReturn);
    CHECK(keyCodeForEvdevKey("us", KEY_LEFTSHIFT) == 0); // modifiers come with the modifiers event
    CHECK(keyCodeForEvdevKey("us", KEY_LEFTCTRL) == 0);
    // AZERTY: the key where US has Q carries 'a' (as XLookupKeysym index 0 does on X11).
    if (keyCodeForEvdevKey("fr", KEY_Q) >= 0)
        CHECK(keyCodeForEvdevKey("fr", KEY_Q) == 'a');
}

using test_wayland::Compositor;

namespace
{
struct NoSeat final : WaylandSeatClient
{
    int offered = 0;
    void seatOffered(wl_seat*) override { ++offered; }
};
} // namespace

TEST_CASE("a Wayland window: fixed size, decorations, paced soft frames, close", "[wayland]")
{
    Compositor compositor;
    if (! compositor.ok)
        SKIP("no Wayland compositor (kwin_wayland or WAYLAND_DISPLAY)");

    int sw = 0, sh = 0;
    REQUIRE(waylandScreenSize(sw, sh, compositor.socket));
    if (! compositor.socket.empty())
    {
        CHECK(sw == 1920);
        CHECK(sh == 1200);
    }

    NoSeat seat;
    WaylandWindowOptions o;
    o.width = 800;  // lint-ok: the logical screen
    o.height = 480; // lint-ok: the logical screen
    o.title = "livesp16 test";
    o.socket = compositor.socket;
    auto window = WaylandWindow::open(o, &seat);
    REQUIRE(window);
    auto& w = *window.value();
    CHECK(w.size() == hal::Size {800, 480}); // lint-ok: the logical screen
    // The session's desktop may be fractionally scaled (the private KWin is not): the window follows the output.
    {
        auto* probeDisplay = w.display();
        const auto screen = probeScreen(probeDisplay);
        CHECK(screen.pixels.width > 0);
        if (screen.viewporter)
            CHECK(w.logicalSize() == logicalWindowSize(w.size(), screen.fractional()));
        else
            CHECK(w.logicalSize() == w.size());
        INFO("fractional scale " << w.fractionalScale() << ", window " << w.logicalSize().width << "x"
                                 << w.logicalSize().height);
        CHECK(w.fractionalScale() >= 1.0);
    }
    if (! compositor.socket.empty())
    {
        CHECK(w.serverDecorations()); // KWin offers xdg-decoration
        CHECK(w.fractionalScale() == 1.0);
        CHECK(seat.offered == 1);
#if APP_WAYLAND_CURSOR_SHAPE
        CHECK(w.cursorShapes() != nullptr); // and cursor-shape
#endif
    }

    WaylandDisplay display(w, 1);
    auto surface = display.createSurface(hal::RenderBackend::Soft);
    REQUIRE(surface);
    auto& s = *surface.value();
    CHECK(s.backend() == hal::RenderBackend::Soft);
    CHECK(s.size() == hal::Size {800, 480}); // lint-ok: the logical screen

    constexpr int kFrames = 30;
    const auto start = base::os::monotonicNs();
    for (int f = 0; f < kFrames; ++f)
    {
        auto* fb = s.backBuffer();
        REQUIRE(fb != nullptr);
        REQUIRE(fb->pixels != nullptr);
        CHECK(fb->format == hal::PixelFormat::Xrgb8888);
        CHECK(fb->strideBytes >= fb->size.width * 4);
        auto* row = static_cast<std::uint32_t*>(fb->pixels);
        for (int x = 0; x < fb->size.width; ++x)
            row[x] = 0x00102030u + static_cast<std::uint32_t>(f);
        s.present({});
        REQUIRE(w.dispatch(0));
    }
    const double seconds = static_cast<double>(base::os::monotonicNs() - start) / 1e9;
    // Paced by frame callbacks: not faster than the output (≤ 240 Hz), not stuck on the 50 ms fallback (the session's
    // compositor sends none while its screen is blanked, so only the private KWin is timed).
    CHECK(seconds > kFrames / 240.0);
    if (! compositor.socket.empty())
        CHECK(seconds < kFrames * 0.045);
    CHECK_FALSE(w.closeRequested());
    surface.value().reset();
    CHECK(w.dispatch(0));
}

TEST_CASE("the platform opens a Wayland window when asked and falls back to X11 without a compositor", "[wayland]")
{
    Compositor compositor;
    if (! compositor.ok || compositor.socket.empty())
        SKIP("needs a private headless KWin");
    const auto saved = base::os::environment("WAYLAND_DISPLAY");
    ::setenv("WAYLAND_DISPLAY", compositor.socket.c_str(), 1);
    const auto data = std::filesystem::temp_directory_path() / ("livesp16-wl-" + std::to_string(base::os::processId()));
    {
        hal::PlatformSettings settings {{"display", "wayland"}, {"data_dir", data.string()}, {"rtkit", "0"},
                                        {"logind", "0"}, {"dbus_library", "off"}, {"jack", "off"}};
        auto p = hal::createPlatform(settings);
        REQUIRE(p);
        auto& platform = *p.value();
        CHECK(platform.describe().find("Wayland window") != std::string::npos);
        REQUIRE(platform.display() != nullptr);
        CHECK(platform.touch() != nullptr);
        CHECK(platform.caps().pointer);
        // 1920 × 1200: two times the logical screen fits (within 90 % × 85 %).
        CHECK(platform.display()->mode().size == hal::Size {1600, 960}); // lint-ok: the logical screen times 2
        auto surface = platform.display()->createSurface(hal::RenderBackend::Soft);
        REQUIRE(surface);
        for (int f = 0; f < 3; ++f)
        {
            REQUIRE(surface.value()->backBuffer() != nullptr);
            surface.value()->present({});
            CHECK(platform.pumpEvents());
        }
    }
    {
        // A socket nobody serves: the window falls back to X11 (or none), never throws.
        ::setenv("WAYLAND_DISPLAY", "livesp16-nobody-here", 1);
        hal::PlatformSettings settings {{"display", "wayland"}, {"data_dir", data.string()}, {"rtkit", "0"},
                                        {"logind", "0"}, {"dbus_library", "off"}, {"jack", "off"}};
        auto p = hal::createPlatform(settings);
        REQUIRE(p);
        CHECK(p.value()->describe().find("no Wayland window") != std::string::npos);
    }
    if (saved)
        ::setenv("WAYLAND_DISPLAY", saved->c_str(), 1);
    else
        ::unsetenv("WAYLAND_DISPLAY");
    std::error_code ec;
    std::filesystem::remove_all(data, ec);
}
#endif
