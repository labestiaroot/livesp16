// The touch strip as the input last reported it (any device: the unit's strip, a controller's pitch bend, the
// desktop's wheel): a finger on it and its position, for TOUCH STRIP SETTING's live marker. Fed with every control
// event on its way to the GUI. UI thread.
#pragma once

#include "hal/Controls.h"

namespace app
{
struct StripLive
{
    bool contact = false;
    int position = 0; // 0 (bottom) … 127 (top)

    void observe(const hal::ControlEvent& e) noexcept
    {
        if (e.control != hal::Control::Strip)
            return;
        using Kind = hal::ControlEvent::Kind;
        if (e.kind == Kind::Touch || e.kind == Kind::Value)
        {
            contact = true;
            position = e.value < 0 ? 0 : (e.value > 127 ? 127 : e.value);
        }
        else if (e.kind == Kind::Release)
            contact = false;
    }
};
} // namespace app
