// The touch screen's stand-in on the desktop's touch devices (X11 XInput2, Wayland wl_touch): the unit's screen is
// single-touch, so the first finger down is the touch and every other finger is ignored until it lifts. Header-only and
// toolkit-independent (tests).
#pragma once

#include <cstdint>

namespace platform::linux_desktop
{
class FirstTouch
{
public:
    // A finger went down: true when it becomes the touch (no other finger is down).
    bool begin(std::int64_t id) noexcept
    {
        if (active_)
            return false;
        active_ = true;
        id_ = id;
        return true;
    }
    // A finger moved / lifted: true when it is the touch.
    bool update(std::int64_t id) const noexcept { return active_ && id == id_; }
    bool end(std::int64_t id) noexcept
    {
        if (! update(id))
            return false;
        active_ = false;
        return true;
    }
    // The device cancelled every touch: true when one was down.
    bool cancel() noexcept
    {
        const bool was = active_;
        active_ = false;
        return was;
    }
    bool active() const noexcept { return active_; }

private:
    std::int64_t id_ = 0;
    bool active_ = false;
};
} // namespace platform::linux_desktop
