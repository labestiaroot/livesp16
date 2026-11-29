// The X11 window of the imx6 and linux displays (ported from v1 platform/common/display): one window, its software
// surface, the native handles EGL needs. Xlib stays inside the .cpp files (its macros — None, Bool, Status — must not
// leak into the program).
//  - imx6: an X server without a window manager: an override-redirect, borderless window covering the screen,
//    blank cursor. The Vivante user-space driver comes in window-system flavours that must never be mixed in one
//    process; gldispatch binds EGL/GLES to one.
//  - linux: a normal managed window on the desktop (title, fixed size, WM_DELETE_WINDOW, visible cursor) that also
//    receives keyboard and pointer events, pumped on the UI thread.
#pragma once

#include "base/Result.h"
#include "hal/Display.h"
#include "hal/Input.h"

#include <memory>
#include <string>

namespace platform::shared::linux_x11
{
struct X11WindowOptions
{
    bool inputOnly = false;    // an InputOnly window (gl-fb draws to the frame buffer itself)
    bool managed = false;      // false: override-redirect, borderless, covering the screen, blank cursor (imx6)
    int width = 0, height = 0; // managed: fixed client size (0 = the screen's)
    std::string title {};      // managed: WM_NAME / _NET_WM_NAME
    bool threads = false;      // XInitThreads first: another thread uses the connection (the unit's emulator shim)
};

class X11Window
{
public:
    // Opens the default display and maps the window. A managed window also selects keyboard, pointer, exposure,
    // focus and structure events, registers WM_DELETE_WINDOW and waits (up to 2 s) for the window manager to map it.
    static base::Result<std::unique_ptr<X11Window>> open(const X11WindowOptions& options);
    ~X11Window();
    X11Window(const X11Window&) = delete;
    X11Window& operator= (const X11Window&) = delete;

    hal::Size size() const noexcept;
    void* nativeDisplay() const noexcept;       // Display*
    unsigned long nativeWindow() const noexcept; // Window
    unsigned long wmDeleteAtom() const noexcept; // 0 for an unmanaged window
    int connectionHandle() const noexcept;       // pollable: readable when events are waiting
    // The next present sends the whole frame (after an Expose).
    void requestFullPresent() noexcept;
    // Unmanaged windows only (the unit under an X server, where the touch screen is the pointer): the next button-1
    // press, drag or release already received, in window pixels (never blocks; other events are dropped). False when
    // none waits. A managed window's events belong to its input reader instead. [ui]
    bool nextPointer(hal::TouchEvent& out) noexcept;

    struct Impl; // Xlib state

private:
    explicit X11Window(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    friend class X11SoftSurface;
};

// Size of the default X screen without opening a window. False when there is no display.
bool x11ScreenSize(int& w, int& h);

// Software surface: an XImage the GUI writes into directly when the visual is 24/32-bit XRGB (zero copy), otherwise an
// XRGB buffer converted to RGB565 on present. present() = XPutImage of the damaged rects + XSync.
base::Result<std::unique_ptr<hal::RenderSurface>> makeX11SoftSurface(X11Window& window);
} // namespace platform::shared::linux_x11
