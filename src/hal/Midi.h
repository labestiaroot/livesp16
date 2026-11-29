// MIDI ports (plan §9.2, §13). A port is a byte stream: the platform-independent midi/ module owns the reader and
// writer threads, the parser (with SysEx), the per-port deadline queue and the DIN bandwidth budget. The platform
// only moves bytes, stamps arrivals and exposes hardware features (the unit's DIN realtime queue and OUT/THRU switch).
#pragma once

#include "base/Result.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace hal
{
enum class MidiPortKind : std::uint8_t
{
    DinUart,   // the unit's DIN sockets
    UsbGadget, // the unit's USB-B port (g_midi)
    UsbHost,   // a class-compliant USB MIDI device on a host port
    Card,      // desktop: the MIDI port of another sound card (PCI, FireWire …)
    Sequencer, // desktop: an ALSA sequencer port
    Jack,      // desktop: a JACK MIDI port
    Virtual,   // tests / loopback
};

struct MidiPortInfo
{
    std::string id;   // stable key ("din", "usb-b", "seq:<client>:<port name>",
                      // "raw:hw:CARD=<id>,DEV=0,SUBDEV=0")
    std::string name; // shown to the user
    MidiPortKind kind = MidiPortKind::Virtual;
    bool input = false;
    bool output = false;
    int fixedSlot = -1;       // the manual's ports: 0 = DIN, 1 = USB-B (the unit); −1 = none
    bool hardwareThru = false; // OUT socket can be switched to THRU in hardware
    bool realtimeQueue = false; // realtime bytes can jump the output queue
    int bytesPerSecond = 0;   // 3125 for DIN; 0 = no limit known
};

class MidiPort
{
public:
    virtual ~MidiPort() = default;
    virtual const MidiPortInfo& info() const noexcept = 0;
    // A pollable handle readable when input bytes are waiting (−1 if the port has no input). [any]
    virtual int inputHandle() const noexcept = 0;
    // Non-blocking read of raw bytes; `timeNs` = monotonic arrival time of the first byte. Returns bytes read
    // (0 = nothing, −1 = the port is gone). [the reader thread]
    virtual int read(std::span<std::uint8_t> buffer, std::int64_t& timeNs) noexcept = 0;
    // Non-blocking write; returns the bytes accepted (may be fewer), −1 = the port is gone. [the writer thread]
    virtual int write(std::span<const std::uint8_t> bytes) noexcept = 0;
    // A pollable handle writable when the port accepts more output (−1 = always writable). [any]
    virtual int outputHandle() const noexcept { return -1; }
    // One realtime byte (F8 FA FB FC FE FF) ahead of queued bytes where the hardware allows, else a normal write.
    virtual bool writeRealtime(std::uint8_t byte) noexcept { return write({&byte, 1}) == 1; }
    virtual bool setHardwareThru(bool /*on*/) { return false; }
    virtual bool lost() const noexcept = 0;
};

enum class UsbDeviceMode : std::uint8_t
{
    Midi,
    MassStorage,
    Unavailable,
};

class MidiSystem
{
public:
    virtual ~MidiSystem() = default;
    virtual std::vector<MidiPortInfo> list() = 0;                                       // [message]
    virtual base::Result<std::unique_ptr<MidiPort>> open(const std::string& id) = 0;   // [message]
    virtual int changeHandle() const noexcept { return -1; }
    virtual std::uint64_t changeCount() noexcept { return 0; }
    // The unit's USB-B port: MIDI gadget or mass storage (MASS STORAGE MODE).
    virtual UsbDeviceMode usbDeviceMode() const { return UsbDeviceMode::Unavailable; }
    virtual base::Result<void> setUsbDeviceMode(UsbDeviceMode)
    {
        return base::Result<void>::failure("Not available on this system");
    }
};
} // namespace hal
