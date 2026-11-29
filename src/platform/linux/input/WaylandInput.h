// The Wayland window's input (plan §13.2 "Display and input"), the counterpart of X11Input with the same mapping:
//  - wl_keyboard through xkbcommon: the level-0 keysym of the key (the unshifted one, like XLookupKeysym index 0;
//    xkb keysyms are the X keysyms) → KeyMap codes (XKeyMap), modifiers from the xkb state. Wayland sends no
//    auto-repeat: KeyRepeat makes it from the compositor's repeat_info, checked at every pump. Leaving the window
//    releases the held keys.
//  - wl_pointer: the left button = the touch screen at the logical point (surface units mapped onto 800 × 480, also
//    through a fractional scale's viewport); the vertical wheel turns the Selector (WheelSteps: discrete steps, or 10
//    units per detent for touchpads), Ctrl + wheel plays the touch strip (StripWheel).
//  - wl_touch: the first finger = the touch screen.
// pump() runs on the UI thread (Platform::pumpEvents): it dispatches the connection without blocking.
#pragma once

#include "platform/linux/display/WaylandWindow.h"
#include "platform/linux/input/KeyMap.h"
#include "platform/shared/input/QueuedPanel.h"
#include "platform/shared/input/QueuedTouch.h"

#include <cstdint>
#include <memory>
#include <string>

namespace platform::linux_desktop
{
// The wheel's detents (up = +1) from the pointer's axis events. Pure (tests).
class WheelSteps
{
public:
    static constexpr double kUnitsPerDetent = 10.0; // what one mouse wheel click scrolls in libinput

    // axis_discrete: the steps of a real wheel (positive = down). The axis value that follows is then skipped.
    int discrete(int steps) noexcept
    {
        skipNext_ = true;
        return -steps;
    }
    // axis: the scroll distance (positive = down).
    int value(double v) noexcept
    {
        if (skipNext_)
        {
            skipNext_ = false;
            return 0;
        }
        accum_ += v;
        const int detents = static_cast<int>(accum_ / kUnitsPerDetent);
        accum_ -= detents * kUnitsPerDetent;
        return -detents;
    }
    // axis_stop / leave: the gesture ended.
    void stop() noexcept
    {
        accum_ = 0;
        skipNext_ = false;
    }

private:
    double accum_ = 0;
    bool skipNext_ = false;
};

// Client-side key repeat (Wayland's compositor only says how fast). Pure (tests).
class KeyRepeat
{
public:
    void setInfo(int ratePerSecond, int delayMs) noexcept
    {
        rate_ = ratePerSecond;
        delayNs_ = static_cast<std::int64_t>(delayMs) * 1'000'000;
    }
    void press(int key, std::int64_t nowNs) noexcept
    {
        key_ = key;
        nextNs_ = nowNs + delayNs_;
    }
    void release(int key) noexcept
    {
        if (key == key_)
            key_ = -1;
    }
    void cancel() noexcept { key_ = -1; }
    int key() const noexcept { return key_; }
    // The repeats due by now (at most kMaxBurst: a stalled loop does not flood).
    int due(std::int64_t nowNs) noexcept
    {
        if (key_ < 0 || rate_ <= 0 || nowNs < nextNs_)
            return 0;
        const std::int64_t period = 1'000'000'000LL / rate_;
        int n = 0;
        while (nowNs >= nextNs_ && n < kMaxBurst)
        {
            nextNs_ += period;
            ++n;
        }
        if (nowNs >= nextNs_)
            nextNs_ = nowNs + period;
        return n;
    }
    static constexpr int kMaxBurst = 4;

private:
    int key_ = -1;
    int rate_ = 25;
    std::int64_t delayNs_ = 600'000'000;
    std::int64_t nextNs_ = 0;
};

// The KeyMap code of an evdev key (KEY_A …) under an xkb layout ("us", "fr" …) the way the keyboard handler finds it:
// the key's level-0 keysym, so the code follows the key position's unshifted symbol. 0 = unmapped or a modifier,
// −1 = the layout does not compile. For tests.
int keyCodeForEvdevKey(const std::string& layout, std::uint32_t evdevKey);

class WaylandInput final : public WaylandSeatClient
{
public:
    WaylandInput(double scale, shared::QueuedPanel& panel, shared::QueuedTouch& touch);
    ~WaylandInput() override;
    WaylandInput(const WaylandInput&) = delete;
    WaylandInput& operator= (const WaylandInput&) = delete;

    void seatOffered(wl_seat* seat) override;
    // The window whose connection pump() dispatches (after WaylandWindow::open).
    void attach(WaylandWindow& window) noexcept;
    // False when the window was closed or the connection broke.
    bool pump();
    KeyMap& keyMap() noexcept;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};
} // namespace platform::linux_desktop
