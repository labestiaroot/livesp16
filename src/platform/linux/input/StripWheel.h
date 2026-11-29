// The touch strip's desktop stand-in on the linux window (our stand-in; README "Linux desktop"): Ctrl + mouse
// wheel plays the strip. The first Ctrl + wheel detent touches it at the last position (64 = centre at start) moved by
// one step, every further detent moves it by kStep (up = towards the top, 16 detents bottom → top), and releasing Ctrl
// lifts the finger (Release at the last position). Without Ctrl the wheel stays the Selector. Events are
// Control::Strip Touch / Value / Release from kSourceKeyboard, so the strip router above the platform posts them to the
// engine (the unit strip's reader thread does that itself). Header-only and toolkit-independent (tests/unit/ribbon).
#pragma once

#include "hal/Controls.h"

#include <cstdint>
#include <optional>

namespace platform::linux_desktop
{
class StripWheel
{
public:
    static constexpr int kStep = 8;

    // One wheel detent (+1 up, −1 down) while Ctrl is held.
    hal::ControlEvent wheel(int detents, std::int64_t timeNs) noexcept
    {
        int p = position_ + detents * kStep;
        p = p < 0 ? 0 : (p > 127 ? 127 : p);
        position_ = p;
        const auto kind = touching_ ? hal::ControlEvent::Kind::Value : hal::ControlEvent::Kind::Touch;
        touching_ = true;
        return {kind, hal::Control::Strip, static_cast<std::int16_t>(p), hal::kSourceKeyboard, timeNs};
    }
    // Ctrl went up (or the window lost the focus): the finger leaves the strip.
    std::optional<hal::ControlEvent> lift(std::int64_t timeNs) noexcept
    {
        if (! touching_)
            return std::nullopt;
        touching_ = false;
        return hal::ControlEvent {hal::ControlEvent::Kind::Release, hal::Control::Strip,
                                  static_cast<std::int16_t>(position_), hal::kSourceKeyboard, timeNs};
    }
    bool touching() const noexcept { return touching_; }
    int position() const noexcept { return position_; }

private:
    int position_ = 64;
    bool touching_ = false;
};
} // namespace platform::linux_desktop
