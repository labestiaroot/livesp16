// MIDI OUT MODE routing and the merge filter (plan §9.2, Appendix A.2).
//
//   jack \ mode   OUT    OUT + MIDI IN       OUT + USB IN       THRU (MIDI IN)            THRU (USB IN)
//   DIN           unit   unit + DIN IN       unit + USB IN      DIN IN only (hardware)    USB IN only (software)
//   USB-B         unit   unit + DIN IN       —                  —                         —
//
// route() turns the two machine settings into what the engine and the port threads need: which ports carry the
// unit's own output (the engine's MidiStage::setUnitOutPorts) and, per output port, which input ports are forwarded
// into it and whether that forwarding is a pure THRU. THRU (MIDI IN) uses the DIN socket's hardware thru where the
// port has one (the unit's /proc/midi_through), engaged by the port manager only after the DIN queue (Note Offs
// included) has drained; elsewhere (the desktop) it is software thru.
//
// v2 additions (not specified by the manual): SysEx is forwarded atomically (midi/Writer); in a merge the incoming
// clock and transport messages (F8 FA FB FC, and F2) are filtered when the unit's own clock / START-STOP / SPP out is
// on (v1 doubled the clock downstream); active sensing (FE) is passed. A THRU forwards everything.
#pragma once

#include "engine/midi_rt/MidiWire.h"

#include <array>
#include <cstdint>

namespace midi
{
enum class DinOutMode : std::uint8_t { Out, OutMidiIn, OutUsbIn, ThruMidiIn, ThruUsbIn };
enum class UsbOutMode : std::uint8_t { Out, OutMidiIn };

struct Routing
{
    std::uint32_t unitOut = 0;                                     // ports carrying the unit's output (bit p)
    std::array<std::uint32_t, engine::midi_rt::kMaxPorts> from {}; // per output port: input ports merged in
    std::uint32_t thru = 0;                                        // output ports that are a pure THRU
    bool hardwareThru = false;                                     // DIN THRU (MIDI IN) through the socket itself
};

// dinPort / usbPort: the hub slots of the manual's DIN and USB-B ports (−1 = absent); hardwareThruAvailable: the DIN
// output port can be switched to THRU in hardware (hal::MidiPortInfo::hardwareThru). Further ports (USB host devices,
// the desktop's extra ports) carry the unit's output (our extension).
Routing route(DinOutMode din, UsbOutMode usb, int dinPort, int usbPort, bool hardwareThruAvailable,
              std::uint32_t otherOutputs = 0) noexcept;

// What the unit itself sends (the MIDI OUT enables), for the merge filter.
struct OwnOutput
{
    bool clock = false, startStop = false, songPosition = false;
};

// Whether a merged input message (status byte) is forwarded to an output that also carries the unit's output.
constexpr bool mergePasses(std::uint8_t status, const OwnOutput& own) noexcept
{
    switch (status)
    {
        case 0xF8: return ! own.clock;
        case 0xFA:
        case 0xFB:
        case 0xFC: return ! own.startStop;
        case 0xF2: return ! own.songPosition;
        default: return true;
    }
}
} // namespace midi
