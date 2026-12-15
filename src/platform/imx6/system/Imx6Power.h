// The unit's power (plan §13.1): the hardware mute is the panel frame's HardMute bit; the dimmed screen of the screen
// saver is the backlight. The standby itself is the boot menu's: the app saves, mutes the outputs and exits with the
// handoff (app/StandbyHandoff.h); the launcher unmounts the stick, then sends the panel the standby bit that its
// microcontroller takes as the answer to the POWER request. When running standalone without BOOTMENU_STANDBY_READY,
// enterStandbyStandalone() runs the safe Trap C shutdown (HardMute, sync, FAT32 MS_REMOUNT|MS_RDONLY, >= 12 ms hold).
#pragma once

#include "base/Result.h"
#include "hal/System.h"

#include <cstdint>
#include <functional>
#include <string>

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
    static constexpr std::int64_t kTrapCHoldNs = 20'000'000LL;            // >= 12 ms Trap C hold before SPI timer stop
    static constexpr std::int64_t kTrapCResendIntervalNs = 250'000'000LL; // 4 Hz resend cadence (Trap C)
    static constexpr int kTrapCResendCycles = 4;                          // bounded 4 Hz resends before SPI close

    Imx6Power(io::PanelLink* panel, Imx6Display* display, std::function<void()> drainAudio = {})
        : panel_(panel), display_(display), drainAudio_(std::move(drainAudio))
    {
    }
    void setAudioDrain(std::function<void()> drainAudio) override { drainAudio_ = std::move(drainAudio); }
    void muteOutputs(bool on) noexcept override;
    void setScreenDimmed(bool on) override;
    base::Result<void> enterStandbyStandalone() override
    {
        return enterStandbyStandalone(std::string {}, kTrapCResendCycles);
    }
    base::Result<void> enterStandbyStandalone(const std::string& stickRoot,
                                              int resendCycles = kTrapCResendCycles) noexcept;

private:
    io::PanelLink* panel_; // null: no panel link (panel=0)
    Imx6Display* display_;
    std::function<void()> drainAudio_;
};
} // namespace platform::imx6
