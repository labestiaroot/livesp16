// The unit's own MIDI hardware as its kernel exposes it (ported from v1 platform/common/midi/UnitMidi; the unit's GPL
// kernel sources sound/drivers/din-midi.c, arch/arm/mach-mx6/midi_thru.c, drivers/usb/gadget2/gmidi.c):
//
//   DIN sockets  snd-din-midi on UART2 at 31,250 baud: ALSA card "snddinmidi" (name "snd-din-midi"), raw MIDI device
//                0, plus /dev/din_midi (155:0) whose ioctl DIN_MIDI_IOC_WD_SYS_RT_MES (_IOW('p', 0, __u32)) queues a
//                real-time byte ahead of the raw MIDI buffer — codes 0 F8, 1 FA, 2 FB, 3 FC, 4 FE, 5 FF; any other
//                code is −EINVAL. The raw MIDI output must be open first, else −ESRCH.
//   OUT / THRU   writing '1' to /proc/midi_through muxes the DIN OUT socket onto DIN IN in hardware (every byte, no
//                CPU); '0' gives the socket back to UART2. The state survives the stock application.
//   USB-B        the g_midi2 gadget: ALSA card "gmidi" (name "g_midi"); it and the storage gadget exclude each other.
//
// Never use /dev/ttymxc1 (the same UART), never read GPIO 1_5 through /dev/gpiodrv (a read turns MIDI PASS into an
// input): /proc/midi_through is the one switch for the socket.
#pragma once

#include <cstdint>
#include <string_view>

namespace platform::imx6::io
{
enum class UnitPort : std::uint8_t
{
    None,
    Din,
    Usb
};

// Which of the unit's ports an ALSA card is, by its id ("snddinmidi", "gmidi") or its name ("snd-din-midi", "g_midi").
UnitPort classifyMidiCard(std::string_view cardId, std::string_view cardName) noexcept;
// The manual's slots: DIN = 0 (port A, the default SYNC PORT), USB-B = 1; −1 = any other port.
constexpr int unitFixedSlot(UnitPort p) noexcept { return p == UnitPort::Din ? 0 : p == UnitPort::Usb ? 1 : -1; }
inline constexpr std::string_view kDinPortId = "din", kUsbPortId = "usb-b";
inline constexpr std::string_view kDinPortName = "MIDI DIN", kUsbPortName = "MIDI USB";
inline constexpr int kDinBytesPerSecond = 3125;

inline constexpr const char* kDinMidiDevice = "/dev/din_midi";
inline constexpr const char* kMidiThroughPath = "/proc/midi_through";
inline constexpr unsigned long kDinRealtimeIoctl = 0x40047000UL; // _IOW('p', 0, __u32)
inline constexpr unsigned kDinMidiMajor = 155u, kDinMidiMinor = 0u;

// Pure host-testable check for /dev/din_midi (char device 155:0) to prevent 0x40047000UL collision with 156:0 char devices.
constexpr bool isDinMidiCharDevice(unsigned mode, unsigned majorNum, unsigned minorNum) noexcept
{
    return (mode & 0170000u) == 0020000u && majorNum == kDinMidiMajor && minorNum == kDinMidiMinor;
}
bool verifyDinMidiFd(int fd) noexcept;

// The /dev/din_midi code of a real-time status byte (F8 0, FA 1, FB 2, FC 3, FE 4, FF 5); −1 = not one it takes.
int dinRealtimeCode(std::uint8_t status) noexcept;

// Queues `code` on /dev/din_midi through `submit` (the ioctl; 0, or −1 with errno set): an interrupted call is retried;
// a full or busy queue (EAGAIN, EBUSY, ENOBUFS) sends this byte through the raw device instead; any other error means
// the queue does not work here (Disable: everything through the raw device from now on).
enum class QueueResult : std::uint8_t
{
    Queued,
    RawThisTime,
    Disable
};
using QueueSubmit = int (*)(int fd, std::uint32_t* code) noexcept;
using FdVerify = bool (*)(int fd) noexcept;
int dinIoctlSubmit(int fd, std::uint32_t* code) noexcept;
QueueResult queueDinRealtime(int fd, int code, QueueSubmit submit = &dinIoctlSubmit) noexcept;
QueueResult queueDinRealtimeVerified(int fd, int code, QueueSubmit submit = &dinIoctlSubmit,
                                     FdVerify verify = &verifyDinMidiFd) noexcept;

// Writes '1' (hardware THRU) or '0' (the socket is UART2's) to `path`; false when it cannot.
bool setDinHardwareThru(bool on, const char* path = kMidiThroughPath) noexcept;
} // namespace platform::imx6::io
