// The linux window's input, pumped on the UI thread (Platform::pumpEvents): it drains the window's X connection
// without blocking (XPending / XNextEvent) — the renderer uses the same connection on the same thread. Ported from v1
// platform/linux/input/X11Input.
//  - keyboard: X keysyms → KeyMap codes (UI-120) → panel events; pad hits reach the engine through the panel's
//    TriggerSink. Auto-repeat is detected (XkbSetDetectableAutoRepeat: a repeat = a second press without release);
//    keys held when the window loses focus are released.
//  - mouse: button 1 = the touch screen (TouchInput) at the logical 800 × 480 point (window pixels / scale); the wheel
//    turns the Selector (up = +1 detent); Ctrl + wheel plays the touch strip, releasing Ctrl lifts it (StripWheel).
//  - touch screens: XInput2 (2.2) touch events, the first finger = the touch screen (FirstTouch); the server then
//    sends no emulated pointer events for those touches. Without XInput2 a touch arrives as button 1, as before.
//  - window: the close button (WM_DELETE_WINDOW) asks to quit; an Expose makes the next present send the whole frame.
#pragma once

#include "platform/linux/input/FirstTouch.h"
#include "platform/linux/input/KeyMap.h"
#include "platform/linux/input/StripWheel.h"
#include "platform/shared/input/QueuedPanel.h"
#include "platform/shared/input/QueuedTouch.h"
#include "platform/shared/linux/display/X11Window.h"

#include <array>
#include <vector>

namespace platform::linux_desktop
{
class X11Input
{
public:
    X11Input(shared::linux_x11::X11Window& window, double scale, shared::QueuedPanel& panel, shared::QueuedTouch& touch);
    // False when the window was closed.
    bool pump();
    KeyMap& keyMap() noexcept { return keyMap_; }
    // XInput2 touch events are selected on the window.
    bool touchSelected() const noexcept { return xiOpcode_ >= 0; }

private:
    void flush();
    void touchEvent(int type, std::int64_t id, double x, double y, std::int64_t t);

    shared::linux_x11::X11Window& window_;
    double scale_; // window pixels per 800 × 480 point
    shared::QueuedPanel& panel_;
    shared::QueuedTouch& touch_;
    KeyMap keyMap_;
    StripWheel strip_;
    std::vector<hal::ControlEvent> events_;
    std::array<int, 256> held_ {}; // X keycode → KeyMap code while the key is down (0 = up)
    unsigned mods_ = 0;
    FirstTouch finger_;
    int xiOpcode_ = -1; // the XInput extension's major opcode when touch events are selected
    bool touching_ = false, closed_ = false;
    int lastX_ = -1, lastY_ = -1;
};
} // namespace platform::linux_desktop
