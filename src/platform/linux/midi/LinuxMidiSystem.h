// MIDI ports of a Linux desktop (plan §13.2):
//   seq:virtual             our ALSA sequencer client "livesp16" (ports IN / OUT) that other programs connect to
//                           (aconnect, a DAW's MIDI settings, the PipeWire MIDI bridge) — the default port
//   seq:<client>:<port>     any other sequencer port (hardware through the kernel's sequencer clients, programs)
//   raw:hw:CARD=…           every raw MIDI device of the sound cards (USB interfaces, snd-virmidi, PCI cards), the
//                           lowest-latency option
//   jack:midi               the JACK client's midi_in / midi_out, while the JACK audio device is open
// ("raw:virtual", the P1 name of the virtual port, still opens it.) Hot-plug: the kernel's "sound" uevents and the
// sequencer's announce events, merged into one pollable handle.
#pragma once

#include "hal/Midi.h"
#include "platform/shared/linux/midi/SeqMidi.h"
#include "platform/shared/linux/system/Uevent.h"

namespace platform::linux_desktop
{
class LinuxAudioSystem;

class LinuxMidiSystem final : public hal::MidiSystem
{
public:
    // `audio` (optional) provides the JACK MIDI ports of its JACK device.
    explicit LinuxMidiSystem(LinuxAudioSystem* audio = nullptr);
    ~LinuxMidiSystem() override;
    LinuxMidiSystem(const LinuxMidiSystem&) = delete;
    LinuxMidiSystem& operator= (const LinuxMidiSystem&) = delete;

    std::vector<hal::MidiPortInfo> list() override;
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string& id) override;
    // Readable when either source has an event (an epoll handle over both).
    int changeHandle() const noexcept override { return handle_; }
    std::uint64_t changeCount() noexcept override { return watch_.count() + announce_.count(); }

private:
    shared::linux_sys::HotplugWatch watch_;
    shared::linux_alsa::SeqAnnounceWatch announce_;
    [[maybe_unused]] LinuxAudioSystem* audio_;
    int handle_ = -1;
};
} // namespace platform::linux_desktop
