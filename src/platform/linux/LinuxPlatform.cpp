#include "platform/linux/LinuxPlatform.h"

#include "base/os/Process.h"
#include "base/os/Thread.h"
#include "platform/shared/Settings.h"
#include "platform/shared/linux/display/EglSurface.h"
#include "platform/shared/system/BasicStorage.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace platform::linux_desktop
{
namespace
{
constexpr hal::BoardProfile kBoard {
    "desktop", "Linux desktop",
    hal::bit(hal::OutputPort::Main) | hal::bit(hal::OutputPort::Out34) | hal::bit(hal::OutputPort::Out56) |
        hal::bit(hal::OutputPort::Out78) | hal::bit(hal::OutputPort::Phones),
    hal::bit(hal::InputPort::LineIn), false};

constexpr int kLogicalWidth = 800, kLogicalHeight = 480;
// Window pixels per logical point. The GUI draws its 1280 × 768 canvas pixel for pixel at a scale with an offline
// glyph atlas (resources/atlas: 0.625 and 1) and letterboxes it in a larger window, so the window is one of those
// canvas sizes: 800 × 480 or 1280 × 768.
constexpr double kWindowScales[] = {1.0, 1.6};

int windowPixels(int logical, double scale) { return static_cast<int>(std::lround(logical * scale)); }

std::string scaleText(double scale)
{
    char text[16];
    std::snprintf(text, sizeof text, "%g", scale);
    return text;
}
} // namespace

hal::DisplayMode X11Display::mode() const noexcept
{
    return {window_.size(), 60.0, scale_};
}

base::Result<std::unique_ptr<hal::RenderSurface>> X11Display::createSurface(hal::RenderBackend backend)
{
    if (backend == hal::RenderBackend::Gles2)
        return shared::linux_gl::makeEglSurface(window_, shared::linux_gl::kMesa);
    return shared::linux_x11::makeX11SoftSurface(window_);
}

LinuxPlatform::LinuxPlatform(const hal::PlatformSettings& settings)
    : settings_(settings), map_(base::threads::desktopThreadMap()), audio_(map_, settings), midi_(&audio_),
      storage_(shared::xdgPaths(shared::setting(settings, "data_dir"))),
      power_(shared::setting(settings, "dbus_library"), shared::settingBool(settings, "logind", true)),
      network_(shared::setting(settings, "network_interface")),
      tuning_(settings),
      panel_(hal::PanelCaps {})
{
    // Before any thread starts (tuning().apply() reads the limit): rtkit stands in for missing rights of our own.
    if (shared::settingBool(settings, "realtime", true) && shared::settingBool(settings, "rtkit", true) &&
        ! base::os::realtimeByOwnRights())
    {
        rtkit_ = std::make_unique<RtkitBroker>(power_.api());
        if (! rtkit_->install())
            rtkit_.reset();
    }
}

LinuxPlatform::~LinuxPlatform() = default;

void LinuxPlatform::openWindow()
{
    const auto which = shared::setting(settings_, "display");
    if (which == "none")
    {
        windowNote_ = "no window (display=none)";
        return;
    }
#if APP_LINUX_WAYLAND
    const bool wayland = which == "wayland" || (which != "x11" && base::os::environment("WAYLAND_DISPLAY").has_value());
#else
    [[maybe_unused]] const bool wayland = false;
#endif
    int sw = 0, sh = 0;
    bool screen = false;
#if APP_LINUX_WAYLAND
    if (wayland)
        screen = waylandScreenSize(sw, sh);
#endif
    if (! screen)
        screen = shared::linux_x11::x11ScreenSize(sw, sh);
    // window_scale picks the nearest window size (an older integer 2 or 3 = the full canvas); by default the largest
    // that fits the screen.
    const double asked = shared::settingDouble(settings_, "window_scale", 0);
    double scale = kWindowScales[0];
    for (const double s : kWindowScales)
        if (asked > 0 ? std::abs(s - asked) < std::abs(scale - asked)
                      : screen && windowPixels(kLogicalWidth, s) <= sw * 9 / 10 &&
                            windowPixels(kLogicalHeight, s) <= sh * 85 / 100)
            scale = s;
    std::string waylandNote; // why Wayland was not used, when it was asked for
#if APP_LINUX_WAYLAND
    if (wayland)
    {
        if (openWayland(scale, which == "wayland"))
            return;
        waylandNote = windowNote_;
    }
#endif
    const bool x11 = openX11(scale);
    if (! waylandNote.empty())
        windowNote_ = x11 ? windowNote_ + "; " + waylandNote : waylandNote + "; " + windowNote_;
}

bool LinuxPlatform::openX11(double scale)
{
    shared::linux_x11::X11WindowOptions o;
    o.managed = true;
    o.width = windowPixels(kLogicalWidth, scale);
    o.height = windowPixels(kLogicalHeight, scale);
    o.title = "Live Sixteen";
    auto w = shared::linux_x11::X11Window::open(o);
    if (! w)
    {
        windowNote_ = "no window: " + w.error().message + " (" + w.error().detail + ")";
        return false;
    }
    window_ = std::move(w.value());
    scale_ = scale;
    display_ = std::make_unique<X11Display>(*window_, scale_);
    input_ = std::make_unique<X11Input>(*window_, scale_, panel_, touch_);
    input_->keyMap().setResolver(&keys_);
    windowNote_ = "X11 window " + std::to_string(o.width) + "x" + std::to_string(o.height) + " (scale " +
                  scaleText(scale_) + ")";
    return true;
}

#if APP_LINUX_WAYLAND
bool LinuxPlatform::openWayland(double scale, bool forced)
{
    WaylandWindowOptions o;
    o.width = windowPixels(kLogicalWidth, scale);
    o.height = windowPixels(kLogicalHeight, scale);
    o.title = "Live Sixteen";
    auto input = std::make_unique<WaylandInput>(scale, panel_, touch_);
    auto w = WaylandWindow::open(o, input.get());
    if (! w)
    {
        windowNote_ = "no Wayland window: " + w.error().message + " (" + w.error().detail + ")";
        return false;
    }
    if (! keepWaylandWindow(w.value()->serverDecorations(), forced, base::os::environment("DISPLAY").has_value()))
    {
        windowNote_ = "the compositor draws no window decorations: X11 window instead (display=wayland keeps it)";
        return false;
    }
    wlWindow_ = std::move(w.value());
    input->attach(*wlWindow_);
    wlInput_ = std::move(input);
    scale_ = scale;
    display_ = std::make_unique<WaylandDisplay>(*wlWindow_, scale_);
    windowNote_ = "Wayland window " + std::to_string(o.width) + "x" + std::to_string(o.height) + " (scale " +
                  scaleText(scale_);
    if (const auto logical = wlWindow_->logicalSize(); wlWindow_->fractionalScale() != 1.0)
    {
        char text[64];
        std::snprintf(text, sizeof text, ", %dx%d on a %.2fx desktop", logical.width, logical.height,
                      wlWindow_->fractionalScale());
        windowNote_ += text;
    }
    windowNote_ += wlWindow_->serverDecorations() ? ")" : ", no server decorations)";
    return true;
}
#endif

std::string LinuxPlatform::describe() const
{
    return "linux desktop: " + windowNote_ + ", data " + storage_.paths().data;
}

hal::Capabilities LinuxPlatform::caps() const noexcept
{
    hal::Capabilities c;
    c.keyboard = true;
    c.pointer = display_ != nullptr;
    c.usbHost = true;
    c.multiDevice = true;
    c.safeEject = storage_.canEject();
    c.network = true;
    return c;
}

const hal::BoardProfile& LinuxPlatform::board() const noexcept { return kBoard; }
} // namespace platform::linux_desktop

namespace hal
{
base::Result<std::unique_ptr<Platform>> createPlatform(const PlatformSettings& settings)
{
    auto p = std::make_unique<platform::linux_desktop::LinuxPlatform>(settings);
    p->openWindow();
    return std::unique_ptr<Platform>(std::move(p));
}
} // namespace hal
