// The unit's power (plan §13.1): the hardware mute is the panel frame's HardMute bit; standby follows v1's order —
// HardMute, sync every file to the media, then the standby bit on every panel frame, which the panel's
// microcontroller takes as the answer to its POWER request and cuts the power. The dimmed screen of AUTO STANDBY is
// the backlight.
#pragma once

#include "hal/System.h"

namespace platform::imx6
{
namespace io
{
class PanelLink;
}
class Imx6Display;

class Imx6Power final : public hal::Power
{
public:
    Imx6Power(io::PanelLink* panel, hal::Storage& storage, Imx6Display* display)
        : panel_(panel), storage_(storage), display_(display)
    {
    }
    void muteOutputs(bool on) noexcept override;
    base::Result<void> enterStandby() override;
    void setScreenDimmed(bool on) override;

private:
    io::PanelLink* panel_; // null: no panel link (panel=0)
    hal::Storage& storage_;
    Imx6Display* display_;
};
} // namespace platform::imx6
