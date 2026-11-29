// The unit's touch strip (hal::Strip, the board's own sensor) as control events: a new contact is Touch, a move while
// touching is Value, the lift is Release — the shape every other strip source (panel map, keyboard, MIDI) already
// delivers (hal/Controls.h, Control::Strip). UI thread.
#pragma once

#include "hal/Controls.h"
#include "hal/Input.h"

namespace app
{
class StripInput
{
public:
    // Translates one strip report; false when it says nothing new (a repeated position, a lift without a contact).
    bool translate(const hal::StripEvent& in, hal::ControlEvent& out) noexcept
    {
        using Kind = hal::ControlEvent::Kind;
        const int position = in.position > 127 ? 127 : in.position;
        if (! in.contact)
        {
            if (! contact_)
                return false;
            contact_ = false;
            return fill(out, Kind::Release, position_, in.timeNs);
        }
        if (contact_ && position == position_)
            return false;
        const Kind kind = contact_ ? Kind::Value : Kind::Touch;
        contact_ = true;
        position_ = position;
        return fill(out, kind, position, in.timeNs);
    }
    bool contact() const noexcept { return contact_; }

private:
    static bool fill(hal::ControlEvent& out, hal::ControlEvent::Kind kind, int position, std::int64_t timeNs) noexcept
    {
        out = {};
        out.kind = kind;
        out.control = hal::Control::Strip;
        out.value = static_cast<std::int16_t>(position);
        out.source = hal::kSourceStrip;
        out.timeNs = timeNs;
        return true;
    }

    bool contact_ = false;
    int position_ = 0;
};
} // namespace app
