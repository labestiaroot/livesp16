// ALSA raw MIDI ports (plan §9.2, §13): the sound cards' MIDI devices as hal::MidiPorts. Shared by platform/linux
// (every USB interface, snd-virmidi, PCI cards) and platform/imx6, which wraps the unit's two cards (DIN: the
// /dev/din_midi realtime queue and the OUT/THRU switch; USB-B: the gadget mode) around the same port.
//
// A port is one subdevice, keyed by the card's id, not its number (numbers change when a card is plugged again):
// id "raw:hw:CARD=<id>,DEV=<d>,SUBDEV=<s>". Input and output of one subdevice are one port. Reads and writes never
// block; a port whose card is gone reports lost(). ALSA raw MIDI of the unit's libasound has no byte timestamps, so a
// read is stamped with the monotonic time it returns (the reader thread polls inputHandle(), so that is µs late).
#pragma once

#include "base/Result.h"
#include "hal/Midi.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace platform::shared::linux_alsa
{
struct RawMidiEndpoint
{
    hal::MidiPortInfo info;
    std::string device; // the ALSA name: "hw:CARD=<id>,DEV=<d>,SUBDEV=<s>"
};

// What a port is called, from what the card reports (pure; tested):
//   rawMidiDevice   "hw:CARD=<id>,DEV=<d>,SUBDEV=<s>"
//   rawMidiName     the card name when it has one port, else the subdevice's name when it has one, else
//                   "<card name> <d+1>-<s+1>"
//   rawMidiKind     the card driver: "USB-Audio" → UsbHost, "VirMIDI" → Virtual, anything else → Card
std::string rawMidiDevice(std::string_view cardId, int device, int subdevice);
std::string rawMidiName(std::string_view cardName, int portsOnCard, int device, int subdevice,
                        std::string_view subdeviceName);
hal::MidiPortKind rawMidiKind(std::string_view driver);

// Every raw MIDI subdevice of every card, input and output merged.
std::vector<RawMidiEndpoint> listRawMidi();

// Opens `alsaName` ("hw:…", or "virtual" for a sequencer-backed port) in the directions `info` asks for.
base::Result<std::unique_ptr<hal::MidiPort>> openRawMidi(const hal::MidiPortInfo& info, const std::string& alsaName);
} // namespace platform::shared::linux_alsa
