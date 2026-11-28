// The Wayland window of the Linux desktop (plan §13.2 "Display and input"): an xdg-shell toplevel of fixed size
// (minimum = maximum), title and app id "livesp16", server-side decorations through xdg-decoration when the
// compositor offers them (KDE, wlroots; GNOME draws none: see keepWaylandWindow), the wl_shm software
// surface and the GLES2 surface. LinuxPlatform picks it when WAYLAND_DISPLAY is set (display=wayland forces it,
// display=x11 keeps the X11 window, which also runs under XWayland). The platform's pumpEvents() dispatches the
// connection on the UI thread without blocking; present() waits for the previous frame callback (vsync pacing, at most
// 50 ms so a hidden window or a blanked screen does not stall the loop). The libwayland types stay out of this header.
#pragma once

#include "base/Result.h"
#include "hal/Display.h"

#include <memory>
#include <string>

struct wl_display;
struct wl_seat;
struct wl_surface;
struct wp_cursor_shape_manager_v1;

namespace platform::linux_desktop
{
// Receives the seat while the registry is dispatched, before any seat event arrives (WaylandInput).
class WaylandSeatClient
{
public:
    virtual ~WaylandSeatClient() = default;
    virtual void seatOffered(wl_seat* seat) = 0;
};

struct WaylandWindowOptions
{
    int width = 0, height = 0;    // the fixed size of the window
    std::string title {};
    std::string appId {"livesp16"}; // matches the .desktop file (packaging/linux)
    std::string socket {};          // empty: $WAYLAND_DISPLAY
};

class WaylandWindow
{
public:
    // Connects, creates the toplevel and waits (up to 2 s) for its first configure.
    static base::Result<std::unique_ptr<WaylandWindow>> open(const WaylandWindowOptions& options,
                                                             WaylandSeatClient* seatClient = nullptr);
    ~WaylandWindow();
    WaylandWindow(const WaylandWindow&) = delete;
    WaylandWindow& operator= (const WaylandWindow&) = delete;

    hal::Size size() const noexcept;        // the buffers' pixels (the requested width × height)
    hal::Size logicalSize() const noexcept; // the window on the desktop: size() / fractionalScale()
    double fractionalScale() const noexcept; // 1 unless a viewport maps the buffer onto a fractionally scaled output
    wl_display* display() const noexcept;
    wl_surface* surface() const noexcept;
    // Sends what is queued, reads what arrived (waiting at most timeoutMs, 0 = never blocks) and dispatches it.
    // False once the connection is broken.
    bool dispatch(int timeoutMs = 0);
    bool closeRequested() const noexcept;     // the compositor's close (title bar button, Alt+F4)
    bool serverDecorations() const noexcept;  // the compositor draws the title bar
    // The cursor-shape manager when the compositor offers it (else null: the cursor over the window is the
    // compositor's choice).
    wp_cursor_shape_manager_v1* cursorShapes() const noexcept;

    struct Impl;

private:
    explicit WaylandWindow(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    friend class WaylandSoftSurface;
    friend class WaylandEglSurface;
};

// The first output: its mode (pixels), integer scale, logical size (xdg-output) and whether the compositor has a
// viewporter.
struct ScreenInfo
{
    hal::Size pixels;
    int integerScale = 1;
    hal::Size logical; // 0 × 0 without xdg-output
    bool viewporter = false;
    // Screen pixels per desktop unit: mode / logical size (1.25 …), else the integer scale.
    double fractional() const noexcept;
    // The window size in buffer pixels that fills the screen: its pixels with a viewport, else the logical size.
    hal::Size windowPixels() const noexcept;
};
ScreenInfo probeScreen(wl_display* display);

// ScreenInfo::windowPixels() of the first output without opening a window (the window scale is chosen from it, as from
// the X screen). False without a compositor.
bool waylandScreenSize(int& width, int& height, const std::string& socket = {});

// display=auto keeps a Wayland window only when the compositor decorates it (KDE, wlroots) or no X server could take
// over: on GNOME (no xdg-decoration) the X11 window through XWayland gets a title bar and can be moved.
// display=wayland always keeps it.
constexpr bool keepWaylandWindow(bool decorated, bool forced, bool x11Available) noexcept
{
    return forced || decorated || ! x11Available;
}

// The window's size on the desktop for a buffer of `buffer` pixels on an output of that fractional scale (pure).
hal::Size logicalWindowSize(hal::Size buffer, double fractional) noexcept;

// The software surface: three XRGB8888 wl_shm buffers in one memfd pool; backBuffer() hands out one the compositor
// released, present() attaches it, damages it whole, asks for a frame callback and commits.
base::Result<std::unique_ptr<hal::RenderSurface>> makeWaylandSoftSurface(WaylandWindow& window);
// GLES2 through EGL (Mesa, dlopen'ed as on X11) on a wl_egl_window; present() = frame callback + eglSwapBuffers,
// paced like the soft surface. The frame callbacks go to a private event queue, so present() may run on a render
// thread while the UI thread pumps the window.
base::Result<std::unique_ptr<hal::RenderSurface>> makeWaylandEglSurface(WaylandWindow& window);

class WaylandDisplay final : public hal::Display
{
public:
    WaylandDisplay(WaylandWindow& window, double scale) : window_(window), scale_(scale) {}
    hal::DisplayMode mode() const noexcept override
    {
        return {window_.size(), 60.0, scale_};
    }
    base::Result<std::unique_ptr<hal::RenderSurface>> createSurface(hal::RenderBackend backend) override;

private:
    WaylandWindow& window_;
    double scale_;
};
} // namespace platform::linux_desktop
