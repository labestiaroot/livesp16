// The unit's USB-B port: the g_midi2 MIDI gadget or the g_mass_storage2 storage gadget (MASS STORAGE MODE), switched
// by the unit's /root/pdj/usb_gadget.sh ("midi probe" / "mass_storage probe": each removes the other gadget first;
// mass storage unmounts /mnt/emmc and exports /dev/mmcblk0, midi mounts it again). Ported from v1 platform/common/
// midi/UsbMidiMode with the storage direction added.
//
// Never pull the disk from under a computer: while a host has the storage gadget configured (some
// /sys/class/udc/<controller>/state reads "configured") the switch back to MIDI is refused.
#pragma once

#include "hal/Midi.h"

#include <atomic>
#include <string>
#include <vector>

namespace platform::imx6::io
{
inline constexpr const char* kSysModules = "/sys/module";
inline constexpr const char* kUsbGadgetScript = "/root/pdj/usb_gadget.sh";
inline constexpr const char* kUdcClass = "/sys/class/udc";

// The gadget loaded now, from <sysModules>/g_midi2 and <sysModules>/g_mass_storage2 (Unavailable = none).
hal::UsbDeviceMode probeUsbGadget(const std::string& sysModules = kSysModules);
bool usbHostConfigured(const std::string& udcClass = kUdcClass);

// The command that takes the port from `now` to `want` (empty: nothing to do, or no way to do it).
std::vector<std::string> usbGadgetCommand(hal::UsbDeviceMode want, hal::UsbDeviceMode now, bool scriptPresent);

// Runs argv (PATH lookup) in `cwd`, in a process group of its own (a timeout kills the whole group), with none of this
// process's descriptors above 2. The exit status; −1 when it could not run, was killed or timed out; kAbandoned when
// `abandon` turned true first (the command is left to finish: killing usb_gadget.sh half-way could leave the port
// with no gadget and the internal disk unmounted).
inline constexpr int kAbandoned = -2;
int runCommand(const std::vector<std::string>& argv, const char* cwd, int timeoutMs,
               const std::atomic<bool>* abandon = nullptr);
} // namespace platform::imx6::io
