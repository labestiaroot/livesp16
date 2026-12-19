// The unit's MIDI ports (plan §9.2, §13.1): the DIN sockets ("din", slot 0: snddinmidi raw MIDI + the /dev/din_midi
// realtime queue + the /proc/midi_through OUT/THRU switch), the USB-B gadget ("usb-b", slot 1, while the port is in
// MIDI mode) and every class-compliant USB MIDI device on the USB-A port (shared raw MIDI). MASS STORAGE MODE
// switches the USB-B gadget (io/UsbGadget.h). Hot-plug: the kernel's sound uevents.
#pragma once

#include "hal/Midi.h"
#include "platform/shared/linux/system/Uevent.h"

#include <atomic>
#include <string>

namespace platform::imx6
{
class Imx6MidiSystem final : public hal::MidiSystem
{
public:
    Imx6MidiSystem() = default;
    ~Imx6MidiSystem() override; // lets a running USB-B switch finish cleanly instead of waiting for it
    std::vector<hal::MidiPortInfo> list() override;
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string& id) override;
    int changeHandle() const noexcept override { return watch_.handle(); }
    std::uint64_t changeCount() noexcept override { return watch_.count(); }
    hal::UsbDeviceMode usbDeviceMode() const override;
    base::Result<void> setUsbDeviceMode(hal::UsbDeviceMode mode) override;
    // Shutdown / cancel: the gadget script is left to finish (killing it half-way could leave the port with no gadget
    // and the internal disk unmounted), but the caller stops waiting for it.
    void cancelUsbDeviceModeSwitch() noexcept { usbSwitchCancel_.store(true, std::memory_order_release); }

private:
    shared::linux_sys::HotplugWatch watch_ {"sound"};
    std::atomic<bool> usbSwitchCancel_ {false};
};
} // namespace platform::imx6
