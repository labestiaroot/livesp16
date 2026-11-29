#include "platform/linux/input/X11Input.h"

#include "base/os/Time.h"
#include "platform/linux/input/XKeyMap.h"

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>

namespace platform::linux_desktop
{
X11Input::X11Input(shared::linux_x11::X11Window& window, double scale, shared::QueuedPanel& panel,
                   shared::QueuedTouch& touch)
    : window_(window), scale_(scale < 1 ? 1.0 : scale), panel_(panel), touch_(touch)
{
    events_.reserve(64);
    auto* dpy = static_cast<Display*>(window_.nativeDisplay());
    Bool supported = False;
    XkbSetDetectableAutoRepeat(dpy, True, &supported);
    // XInput 2.2 touch events on our window (every touch device).
    int opcode = 0, firstEvent = 0, firstError = 0, major = 2, minor = 2;
    if (XQueryExtension(dpy, "XInputExtension", &opcode, &firstEvent, &firstError) &&
        XIQueryVersion(dpy, &major, &minor) == Success && (major > 2 || (major == 2 && minor >= 2)))
    {
        unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {};
        XISetMask(bits, XI_TouchBegin);
        XISetMask(bits, XI_TouchUpdate);
        XISetMask(bits, XI_TouchEnd);
        XIEventMask mask {XIAllMasterDevices, static_cast<int>(sizeof bits), bits};
        if (XISelectEvents(dpy, static_cast<Window>(window_.nativeWindow()), &mask, 1) == Success)
            xiOpcode_ = opcode;
    }
}

void X11Input::touchEvent(int type, std::int64_t id, double x, double y, std::int64_t t)
{
    const int lx = static_cast<int>(x / scale_), ly = static_cast<int>(y / scale_);
    if (type == XI_TouchBegin)
    {
        if (! finger_.begin(id))
            return;
        lastX_ = lx;
        lastY_ = ly;
        touch_.inject({hal::TouchEvent::Kind::Down, lx, ly, 0, t});
    }
    else if (type == XI_TouchUpdate)
    {
        if (! finger_.update(id) || (lx == lastX_ && ly == lastY_))
            return;
        lastX_ = lx;
        lastY_ = ly;
        touch_.inject({hal::TouchEvent::Kind::Move, lx, ly, 0, t});
    }
    else if (type == XI_TouchEnd && finger_.end(id))
        touch_.inject({hal::TouchEvent::Kind::Up, lastX_, lastY_, 0, t});
}

void X11Input::flush()
{
    for (const auto& e : events_)
        panel_.inject(e);
    events_.clear();
}

bool X11Input::pump()
{
    auto* dpy = static_cast<Display*>(window_.nativeDisplay());
    const auto win = static_cast<Window>(window_.nativeWindow());
    const auto wmDelete = static_cast<Atom>(window_.wmDeleteAtom());
    while (XPending(dpy) > 0) // never blocks: only what already arrived
    {
        XEvent ev;
        XNextEvent(dpy, &ev);
        if (ev.type == GenericEvent) // XInput2 (no window field: the cookie's data names it)
        {
            if (ev.xcookie.extension == xiOpcode_ && XGetEventData(dpy, &ev.xcookie))
            {
                const auto* de = static_cast<const XIDeviceEvent*>(ev.xcookie.data);
                if (de->event == win)
                    touchEvent(ev.xcookie.evtype, de->detail, de->event_x, de->event_y, base::os::monotonicNs());
                XFreeEventData(dpy, &ev.xcookie);
            }
            continue;
        }
        if (ev.xany.window != win)
            continue;
        const auto t = base::os::monotonicNs();
        switch (ev.type)
        {
        case KeyPress:
        case KeyRelease:
        {
            const bool down = ev.type == KeyPress;
            const unsigned long ks = XLookupKeysym(&ev.xkey, 0);
            const unsigned keycode = ev.xkey.keycode & 0xFF;
            if (const unsigned bit = modifierForKeysym(ks))
            {
                mods_ = down ? (modsForState(ev.xkey.state) | bit) : (modsForState(ev.xkey.state) & ~bit);
                keyMap_.modifiers(mods_, t, events_);
                if ((mods_ & kModCtrl) == 0)
                    if (const auto lift = strip_.lift(t)) // Ctrl up: the strip is released
                        events_.push_back(*lift);
                break;
            }
            mods_ = modsForState(ev.xkey.state);
            const int code = keyCodeForKeysym(ks);
            if (code == 0)
                break;
            if (down)
            {
                const bool repeat = held_[keycode] != 0;
                held_[keycode] = code;
                keyMap_.key(code, mods_, true, repeat, t, events_);
            }
            else if (held_[keycode] != 0)
            {
                keyMap_.key(held_[keycode], mods_, false, false, t, events_);
                held_[keycode] = 0;
            }
            break;
        }
        case ButtonPress:
        case ButtonRelease:
            if (ev.xbutton.button == Button1)
            {
                const bool down = ev.type == ButtonPress;
                if (down == touching_)
                    break;
                touching_ = down;
                lastX_ = static_cast<int>(ev.xbutton.x / scale_);
                lastY_ = static_cast<int>(ev.xbutton.y / scale_);
                touch_.inject({down ? hal::TouchEvent::Kind::Down : hal::TouchEvent::Kind::Up, lastX_, lastY_, 0, t});
            }
            else if (ev.type == ButtonPress && (ev.xbutton.button == Button4 || ev.xbutton.button == Button5))
            {
                const auto detents = static_cast<std::int16_t>(ev.xbutton.button == Button4 ? 1 : -1); // up = +1
                if ((ev.xbutton.state & ControlMask) != 0) // Ctrl + wheel = the touch strip
                    events_.push_back(strip_.wheel(detents, t));
                else
                    events_.push_back(
                        {hal::ControlEvent::Kind::Turn, hal::Control::Selector, detents, hal::kSourceKeyboard, t});
            }
            break;
        case MotionNotify:
        {
            if (! touching_)
                break;
            const int x = static_cast<int>(ev.xmotion.x / scale_), y = static_cast<int>(ev.xmotion.y / scale_);
            if (x == lastX_ && y == lastY_)
                break;
            lastX_ = x;
            lastY_ = y;
            touch_.inject({hal::TouchEvent::Kind::Move, x, y, 0, t});
            break;
        }
        case FocusOut:
            keyMap_.releaseAll(t, events_);
            held_.fill(0);
            mods_ = 0;
            if (const auto lift = strip_.lift(t))
                events_.push_back(*lift);
            break;
        case Expose:
            if (ev.xexpose.count == 0)
                window_.requestFullPresent();
            break;
        case ClientMessage:
            if (wmDelete != 0 && static_cast<Atom>(ev.xclient.data.l[0]) == wmDelete)
                closed_ = true;
            break;
        case DestroyNotify: closed_ = true; break;
        default: break;
        }
    }
    flush();
    return ! closed_;
}
} // namespace platform::linux_desktop
