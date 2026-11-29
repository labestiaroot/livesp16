// ALSA sequencer MIDI ports (plan §13.2 "ALSA sequencer (default)"): the desktop's default MIDI path next to raw MIDI.
//
//   seq:virtual            our own client "livesp16" with two ports other programs connect to (DAWs, aconnect, the
//                          PipeWire MIDI bridge): "IN" (they write, we read) and "OUT" (we write to its subscribers)
//   seq:<client>:<port>    any other program's or card's sequencer port, keyed by names (client numbers change from
//                          run to run): a private client of ours subscribes to it for input and sends to it directly
//                          for output
//
// A port is a byte stream as hal::MidiPort wants it: incoming events are decoded to MIDI bytes (full status bytes, no
// running status; SysEx passed through in the chunks the sequencer delivers), outgoing bytes are encoded to events
// (SysEx in 256-byte chunks) and sent with snd_seq_event_output_direct — no ALSA queue: the per-port deadline writer of
// midi/ does the timing, the same code as on the unit. Inputs are stamped with CLOCK_MONOTONIC on arrival in read().
//
// A port of another client is lost when that client or port goes (announce events seen by read(), or a send that the
// sequencer refuses). Hot-plug: SeqAnnounceWatch counts the System:Announce events (client / port start and exit).
// Every open port has its own sequencer client, so the reader and writer threads of different ports never share one.
#pragma once

#include "base/Result.h"
#include "hal/Midi.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace platform::shared::linux_alsa
{
inline constexpr const char* kSeqVirtualId = "seq:virtual";

struct SeqEndpoint
{
    hal::MidiPortInfo info;
    int client = -1;
    int port = -1;
};

// Naming (pure; tested):
//   seqPortId    "seq:<client name>:<port name>"
//   seqPortName  the port's name when it already says which client it is, else "<client>: <port>"
std::string seqPortId(std::string_view clientName, std::string_view portName);
std::string seqPortName(std::string_view clientName, std::string_view portName);
// Port capability bits → the directions a subscriber gets (input = we can read from it).
void seqDirections(unsigned capability, bool& input, bool& output) noexcept;

// Every subscribable port of every other client (System and this process's own clients left out).
std::vector<SeqEndpoint> listSequencer();
hal::MidiPortInfo seqVirtualInfo();

base::Result<std::unique_ptr<hal::MidiPort>> openSeqVirtual(const std::string& clientName = "livesp16");
// Opens a port of another client in the directions target.info asks for.
base::Result<std::unique_ptr<hal::MidiPort>> openSeqPort(const SeqEndpoint& target,
                                                         const std::string& clientName = "livesp16");

// Counts System:Announce events (clients and ports appearing or going). Without a sequencer handle() is −1.
class SeqAnnounceWatch
{
public:
    SeqAnnounceWatch();
    ~SeqAnnounceWatch();
    SeqAnnounceWatch(const SeqAnnounceWatch&) = delete;
    SeqAnnounceWatch& operator= (const SeqAnnounceWatch&) = delete;

    int handle() const noexcept { return handle_; }
    // Drains the waiting events; the count of start/exit events so far.
    std::uint64_t count() noexcept;

private:
    void* seq_ = nullptr; // snd_seq_t
    int handle_ = -1;
    std::uint64_t count_ = 0;
};
} // namespace platform::shared::linux_alsa
