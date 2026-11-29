#include "platform/linux/input/WaylandInput.h"

#include "base/os/Time.h"
#include "platform/linux/input/FirstTouch.h"
#include "platform/linux/input/StripWheel.h"
#include "platform/linux/input/XKeyMap.h"

#if APP_WAYLAND_CURSOR_SHAPE
#include "cursor-shape-v1-client-protocol.h"
#endif
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <linux/input-event-codes.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <vector>

namespace platform::linux_desktop
{
namespace
{
// The KeyMap code of an xkb key: its level-0 keysym in the current layout (0 for modifiers and unmapped keys).
int codeForKey(xkb_keymap* keymap, xkb_state* state, xkb_keycode_t kc)
{
    const xkb_keysym_t* syms = nullptr;
    const auto layout = state != nullptr ? xkb_state_key_get_layout(state, kc) : 0;
    if (xkb_keymap_key_get_syms_by_level(keymap, kc, layout, 0, &syms) < 1)
        return 0;
    if (modifierForKeysym(syms[0]) != 0) // the modifiers event that follows carries the change
        return 0;
    return keyCodeForKeysym(syms[0]);
}
} // namespace

int keyCodeForEvdevKey(const std::string& layout, std::uint32_t evdevKey)
{
    xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (ctx == nullptr)
        return -1;
    xkb_rule_names names {};
    names.layout = layout.c_str();
    xkb_keymap* keymap = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    int code = -1;
    if (keymap != nullptr)
    {
        xkb_state* state = xkb_state_new(keymap);
        code = codeForKey(keymap, state, evdevKey + 8);
        xkb_state_unref(state);
        xkb_keymap_unref(keymap);
    }
    xkb_context_unref(ctx);
    return code;
}

struct WaylandInput::Impl
{
    Impl(double s, shared::QueuedPanel& p, shared::QueuedTouch& t)
        : scale(s < 1 ? 1.0 : s), toScreen(1.0 / scale), panel(p), touch(t)
    {
        events.reserve(64);
        xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    }
    ~Impl()
    {
        if (keyboard != nullptr)
            wl_keyboard_destroy(keyboard);
        dropCursorShape();
        if (pointer != nullptr)
            wl_pointer_destroy(pointer);
        if (touchDevice != nullptr)
            wl_touch_destroy(touchDevice);
        if (state != nullptr)
            xkb_state_unref(state);
        if (keymap != nullptr)
            xkb_keymap_unref(keymap);
        if (xkb != nullptr)
            xkb_context_unref(xkb);
    }

    // ---- keyboard ----
    void key(std::uint32_t key, bool down, std::int64_t t)
    {
        if (key >= held.size())
            return;
        if (! down) // the code the key went down with (the layout may have changed since)
        {
            if (held[key] != 0)
            {
                keyMap.key(held[key], mods, false, false, t, events);
                held[key] = 0;
            }
            repeater.release(static_cast<int>(key));
            return;
        }
        if (keymap == nullptr)
            return;
        const xkb_keycode_t kc = key + 8; // evdev → xkb
        const int code = codeForKey(keymap, state, kc);
        if (code == 0)
            return;
        const bool repeat = held[key] != 0;
        held[key] = code;
        keyMap.key(code, mods, true, repeat, t, events);
        if (xkb_keymap_key_repeats(keymap, kc) != 0)
            repeater.press(static_cast<int>(key), t);
    }

    void modifiers(unsigned now, std::int64_t t)
    {
        if (now == mods)
            return;
        mods = now;
        keyMap.modifiers(mods, t, events);
        if ((mods & kModCtrl) == 0)
            if (const auto lift = strip.lift(t)) // Ctrl up: the strip is released
                events.push_back(*lift);
    }

    void focusLost(std::int64_t t)
    {
        keyMap.releaseAll(t, events);
        held.fill(0);
        mods = 0;
        repeater.cancel();
        if (const auto lift = strip.lift(t))
            events.push_back(*lift);
    }

    void repeats(std::int64_t t)
    {
        const int key = repeater.key();
        if (key < 0 || held[static_cast<std::size_t>(key)] == 0)
            return;
        for (int n = repeater.due(t); n > 0; --n)
            keyMap.key(held[static_cast<std::size_t>(key)], mods, true, true, t, events);
    }

    // ---- pointer and touch ----
    // The arrow cursor over the window (the protocol leaves it undefined until the client sets one).
    void setCursor(std::uint32_t serial)
    {
#if APP_WAYLAND_CURSOR_SHAPE
        if (cursorShape == nullptr && pointer != nullptr && window != nullptr && window->cursorShapes() != nullptr)
            cursorShape = wp_cursor_shape_manager_v1_get_pointer(window->cursorShapes(), pointer);
        if (cursorShape != nullptr)
            wp_cursor_shape_device_v1_set_shape(cursorShape, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
#else
        (void) serial;
#endif
    }
    void dropCursorShape()
    {
#if APP_WAYLAND_CURSOR_SHAPE
        if (cursorShape != nullptr)
            wp_cursor_shape_device_v1_destroy(cursorShape);
        cursorShape = nullptr;
#endif
    }

    void touchAt(hal::TouchEvent::Kind kind, double sx, double sy, std::int64_t t)
    {
        const int x = static_cast<int>(sx * toScreen), y = static_cast<int>(sy * toScreen);
        if (kind == hal::TouchEvent::Kind::Move && x == lastX && y == lastY)
            return;
        lastX = x;
        lastY = y;
        touch.inject({kind, x, y, 0, t});
    }

    void wheel(int detents, std::int64_t t)
    {
        if (detents == 0)
            return;
        if ((mods & kModCtrl) != 0) // Ctrl + wheel = the touch strip
            events.push_back(strip.wheel(detents, t));
        else
            events.push_back(
                {hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(detents), hal::kSourceKeyboard, t});
    }

    void flush()
    {
        for (const auto& e : events)
            panel.inject(e);
        events.clear();
    }

    double scale; // buffer pixels per 800 × 480 point
    double toScreen; // surface units (logical) → the 800 × 480 screen: buffer / scale / logical size
    shared::QueuedPanel& panel;
    shared::QueuedTouch& touch;
    WaylandWindow* window = nullptr;
    wl_seat* seat = nullptr;
    wl_keyboard* keyboard = nullptr;
    wl_pointer* pointer = nullptr;
    wl_touch* touchDevice = nullptr;
#if APP_WAYLAND_CURSOR_SHAPE
    wp_cursor_shape_device_v1* cursorShape = nullptr;
#endif
    xkb_context* xkb = nullptr;
    xkb_keymap* keymap = nullptr;
    xkb_state* state = nullptr;
    KeyMap keyMap;
    StripWheel strip;
    WheelSteps wheelSteps;
    KeyRepeat repeater;
    std::vector<hal::ControlEvent> events;
    std::array<int, 256> held {}; // evdev key → KeyMap code while the key is down (0 = up)
    unsigned mods = 0;
    double pointerX = 0, pointerY = 0;
    bool pressing = false;        // left button down
    FirstTouch finger;            // the wl_touch point standing for the touch screen
    int lastX = -1, lastY = -1;
};

namespace
{
using Impl = WaylandInput::Impl;
Impl& self(void* data) { return *static_cast<Impl*>(data); }
std::int64_t now() { return base::os::monotonicNs(); }

// ---- keyboard ----
void onKeymap(void* data, wl_keyboard*, std::uint32_t format, std::int32_t fd, std::uint32_t size)
{
    auto& in = self(data);
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && in.xkb != nullptr)
    {
        void* text = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (text != MAP_FAILED)
        {
            xkb_keymap* map = xkb_keymap_new_from_string(in.xkb, static_cast<const char*>(text),
                                                         XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
            ::munmap(text, size);
            if (map != nullptr)
            {
                if (in.state != nullptr)
                    xkb_state_unref(in.state);
                if (in.keymap != nullptr)
                    xkb_keymap_unref(in.keymap);
                in.keymap = map;
                in.state = xkb_state_new(map);
            }
        }
    }
    ::close(fd);
}
void onKeyboardEnter(void*, wl_keyboard*, std::uint32_t, wl_surface*, wl_array*) {}
void onKeyboardLeave(void* data, wl_keyboard*, std::uint32_t, wl_surface*) { self(data).focusLost(now()); }
void onKey(void* data, wl_keyboard*, std::uint32_t, std::uint32_t, std::uint32_t key, std::uint32_t state)
{
    self(data).key(key, state == WL_KEYBOARD_KEY_STATE_PRESSED, now());
}
void onModifiers(void* data, wl_keyboard*, std::uint32_t, std::uint32_t depressed, std::uint32_t latched,
                 std::uint32_t locked, std::uint32_t group)
{
    auto& in = self(data);
    if (in.state == nullptr)
        return;
    xkb_state_update_mask(in.state, depressed, latched, locked, 0, 0, group);
    const auto active = [&](const char* name)
    { return xkb_state_mod_name_is_active(in.state, name, XKB_STATE_MODS_EFFECTIVE) > 0; };
    in.modifiers((active(XKB_MOD_NAME_SHIFT) ? kModShift : 0u) | (active(XKB_MOD_NAME_CTRL) ? kModCtrl : 0u) |
                     (active(XKB_MOD_NAME_ALT) ? kModAlt : 0u) | (active(XKB_MOD_NAME_LOGO) ? kModCmd : 0u),
                 now());
}
void onRepeatInfo(void* data, wl_keyboard*, std::int32_t rate, std::int32_t delay) { self(data).repeater.setInfo(rate, delay); }

// ---- pointer ----
void onPointerEnter(void* data, wl_pointer*, std::uint32_t serial, wl_surface*, wl_fixed_t x, wl_fixed_t y)
{
    self(data).pointerX = wl_fixed_to_double(x);
    self(data).pointerY = wl_fixed_to_double(y);
    self(data).setCursor(serial);
}
void onPointerLeave(void* data, wl_pointer*, std::uint32_t, wl_surface*)
{
    auto& in = self(data);
    in.wheelSteps.stop();
    if (in.pressing) // the drag left the window: the finger is lifted there
    {
        in.pressing = false;
        in.touchAt(hal::TouchEvent::Kind::Up, in.pointerX, in.pointerY, now());
    }
}
void onPointerMotion(void* data, wl_pointer*, std::uint32_t, wl_fixed_t x, wl_fixed_t y)
{
    auto& in = self(data);
    in.pointerX = wl_fixed_to_double(x);
    in.pointerY = wl_fixed_to_double(y);
    if (in.pressing)
        in.touchAt(hal::TouchEvent::Kind::Move, in.pointerX, in.pointerY, now());
}
void onPointerButton(void* data, wl_pointer*, std::uint32_t, std::uint32_t, std::uint32_t button, std::uint32_t state)
{
    auto& in = self(data);
    if (button != BTN_LEFT)
        return;
    const bool down = state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (down == in.pressing)
        return;
    in.pressing = down;
    in.touchAt(down ? hal::TouchEvent::Kind::Down : hal::TouchEvent::Kind::Up, in.pointerX, in.pointerY, now());
}
void onAxis(void* data, wl_pointer*, std::uint32_t, std::uint32_t axis, wl_fixed_t value)
{
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        self(data).wheel(self(data).wheelSteps.value(wl_fixed_to_double(value)), now());
}
void onAxisDiscrete(void* data, wl_pointer*, std::uint32_t axis, std::int32_t steps)
{
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        self(data).wheel(self(data).wheelSteps.discrete(steps), now());
}
void onAxisStop(void* data, wl_pointer*, std::uint32_t, std::uint32_t axis)
{
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        self(data).wheelSteps.stop();
}
void onPointerFrame(void*, wl_pointer*) {}
void onAxisSource(void*, wl_pointer*, std::uint32_t) {}

// ---- touch ----
void onTouchDown(void* data, wl_touch*, std::uint32_t, std::uint32_t, wl_surface*, std::int32_t id, wl_fixed_t x,
                 wl_fixed_t y)
{
    auto& in = self(data);
    if (in.finger.begin(id))
        in.touchAt(hal::TouchEvent::Kind::Down, wl_fixed_to_double(x), wl_fixed_to_double(y), now());
}
void onTouchUp(void* data, wl_touch*, std::uint32_t, std::uint32_t, std::int32_t id)
{
    auto& in = self(data);
    if (in.finger.end(id))
        in.touch.inject({hal::TouchEvent::Kind::Up, in.lastX, in.lastY, 0, now()});
}
void onTouchMotion(void* data, wl_touch*, std::uint32_t, std::int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    auto& in = self(data);
    if (in.finger.update(id))
        in.touchAt(hal::TouchEvent::Kind::Move, wl_fixed_to_double(x), wl_fixed_to_double(y), now());
}
void onTouchFrame(void*, wl_touch*) {}
void onTouchCancel(void* data, wl_touch*)
{
    auto& in = self(data);
    if (in.finger.cancel())
        in.touch.inject({hal::TouchEvent::Kind::Up, in.lastX, in.lastY, 0, now()});
}

const wl_keyboard_listener& keyboardListener()
{
    static const wl_keyboard_listener l = []
    {
        wl_keyboard_listener r {};
        r.keymap = onKeymap;
        r.enter = onKeyboardEnter;
        r.leave = onKeyboardLeave;
        r.key = onKey;
        r.modifiers = onModifiers;
        r.repeat_info = onRepeatInfo;
        return r;
    }();
    return l;
}

const wl_pointer_listener& pointerListener()
{
    static const wl_pointer_listener l = []
    {
        wl_pointer_listener r {};
        r.enter = onPointerEnter;
        r.leave = onPointerLeave;
        r.motion = onPointerMotion;
        r.button = onPointerButton;
        r.axis = onAxis;
        r.frame = onPointerFrame;
        r.axis_source = onAxisSource;
        r.axis_stop = onAxisStop;
        r.axis_discrete = onAxisDiscrete;
        return r;
    }();
    return l;
}

const wl_touch_listener& touchListener()
{
    static const wl_touch_listener l = []
    {
        wl_touch_listener r {};
        r.down = onTouchDown;
        r.up = onTouchUp;
        r.motion = onTouchMotion;
        r.frame = onTouchFrame;
        r.cancel = onTouchCancel;
        return r;
    }();
    return l;
}

void onCapabilities(void* data, wl_seat* seat, std::uint32_t caps)
{
    auto& in = self(data);
    const bool keyboard = (caps & WL_SEAT_CAPABILITY_KEYBOARD) != 0;
    const bool pointer = (caps & WL_SEAT_CAPABILITY_POINTER) != 0;
    const bool touch = (caps & WL_SEAT_CAPABILITY_TOUCH) != 0;
    if (keyboard && in.keyboard == nullptr)
    {
        in.keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(in.keyboard, &keyboardListener(), &in);
    }
    else if (! keyboard && in.keyboard != nullptr)
    {
        in.focusLost(now());
        wl_keyboard_destroy(in.keyboard);
        in.keyboard = nullptr;
    }
    if (pointer && in.pointer == nullptr)
    {
        in.pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(in.pointer, &pointerListener(), &in);
    }
    else if (! pointer && in.pointer != nullptr)
    {
        in.dropCursorShape();
        wl_pointer_destroy(in.pointer);
        in.pointer = nullptr;
    }
    if (touch && in.touchDevice == nullptr)
    {
        in.touchDevice = wl_seat_get_touch(seat);
        wl_touch_add_listener(in.touchDevice, &touchListener(), &in);
    }
    else if (! touch && in.touchDevice != nullptr)
    {
        wl_touch_destroy(in.touchDevice);
        in.touchDevice = nullptr;
    }
}
void onSeatName(void*, wl_seat*, const char*) {}
} // namespace

WaylandInput::WaylandInput(double scale, shared::QueuedPanel& panel, shared::QueuedTouch& touch)
    : impl_(std::make_unique<Impl>(scale, panel, touch))
{
}

WaylandInput::~WaylandInput() = default;

void WaylandInput::seatOffered(wl_seat* seat)
{
    impl_->seat = seat;
    static const wl_seat_listener l = []
    {
        wl_seat_listener r {};
        r.capabilities = onCapabilities;
        r.name = onSeatName;
        return r;
    }();
    wl_seat_add_listener(seat, &l, impl_.get());
}

void WaylandInput::attach(WaylandWindow& window) noexcept
{
    impl_->window = &window;
    const auto logical = window.logicalSize();
    if (logical.width > 0)
        impl_->toScreen = static_cast<double>(window.size().width) / impl_->scale / logical.width;
}

KeyMap& WaylandInput::keyMap() noexcept { return impl_->keyMap; }

bool WaylandInput::pump()
{
    auto& in = *impl_;
    if (in.window == nullptr)
        return true;
    const bool alive = in.window->dispatch(0); // never blocks: only what already arrived
    in.repeats(now());
    in.flush();
    return alive && ! in.window->closeRequested();
}
} // namespace platform::linux_desktop
