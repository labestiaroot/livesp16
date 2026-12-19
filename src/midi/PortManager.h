// The MIDI port threads (plan §9.2, §7): one reader and one writer per attached port, wired to the engine's MidiHub.
// Message thread API; the threads never allocate or lock.
//
//   reader (Role::MidiIn, FIFO 75)  waits on the port's input handle; read → stamp → Parser; each short message →
//                                   MidiHub::pushIn (the engine schedules it at arrival + the fixed latency); and, per
//                                   the routing (midi/Merge), to the writers of the outputs that merge or THRU this
//                                   input (SysEx too, in pieces, kept together by the writer)
//   writer (Role::Clock, FIFO 85)   one ordered queue per port (midi/Writer): the engine's messages (MidiHub::popOut,
//                                   deadline from the published TimeAnchor), the clock among them, and the merged input
//                                   (deadline = arrival). Waits on the hub's and the merge's events and on the port's
//                                   output handle when it is full; the final approach to a deadline is an absolute
//                                   sleep (sleepUntilNs) of at most kFinalApproachNs. The clock shares the queue with
//                                   the notes, so the writer runs at the clock role's priority (the midi_out role of
//                                   the plan's §7 table is unused: one thread per port, not two).
//   hardware THRU                   THRU (MIDI IN) on a socket that has it (hal::MidiPortInfo::hardwareThru) is
//                                   engaged by the writer once its queue — Note Offs included — has drained
//
// attach() bumps the hub's generation of the slot (the engine ends the notes it had sounding there) and sets the
// hub's output mask; detach() stops the threads and does the same.
#pragma once

#include "base/Result.h"
#include "base/os/Event.h"
#include "base/os/Thread.h"
#include "base/rt/SpscQueue.h"
#include "base/threads/ThreadMap.h"
#include "engine/midi_rt/MidiWire.h"
#include "hal/Midi.h"
#include "midi/Merge.h"
#include "midi/Parser.h"
#include "midi/Writer.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>

namespace midi
{
struct PortOptions
{
    bool input = true, output = true; // use the port's input / output (if it has one)
    std::int64_t offsetNs = 0;        // UTILITY › MIDI PORTS offset (−50…+50 ms)
    std::int64_t maxBacklogNs = 0;    // 0 = auto (Writer::defaultMaxBacklogNs: 20 ms DIN vs 5 ms USB)
    bool runningStatus = false;
    bool tap = false; // a controller port: its input goes to takeTapped() instead of the engine (merge / THRU stay)
};

// A short message of a tapped input (status first; realtime = 1 byte).
struct TapMessage
{
    std::int64_t timeNs = 0;
    std::uint8_t size = 0;
    std::array<std::uint8_t, 3> bytes {};
};

struct PortStats
{
    // inDropped: MIDI-in messages lost (engine queue full); tapDropped: a tapped input's messages lost (tap queue
    // full) — kept apart so a controller port's overflow never looks like a real MIDI-in drop.
    std::uint64_t bytesIn = 0, messagesIn = 0, parseDropped = 0, sysexAborted = 0, inDropped = 0, tapDropped = 0,
                  merged = 0, mergeDropped = 0;
    std::uint64_t written = 0, bytesOut = 0, late = 0, staleClocks = 0, writerDropped = 0;
    std::int64_t worstLatenessNs = 0;
    bool lost = false, hardwareThru = false;
};

class PortManager
{
public:
    static constexpr int kSlots = engine::midi_rt::kMaxPorts;
    static constexpr std::int64_t kFinalApproachNs = 1'500'000; // the last stretch to a deadline: an absolute sleep
    static constexpr std::size_t kMergeQueue = 512;
    static constexpr std::size_t kMergePiece = 20; // SysEx bytes per merge message

    PortManager(engine::midi_rt::MidiHub& hub, const base::threads::ThreadMap& map) noexcept;
    ~PortManager(); // detaches every port
    PortManager(const PortManager&) = delete;
    PortManager& operator= (const PortManager&) = delete;

    // Starts the threads of `port` in hub slot `slot` (0…7), replacing what was there.
    base::Result<void> attach(int slot, std::unique_ptr<hal::MidiPort> port, const PortOptions& options = {});
    void detach(int slot) noexcept;
    bool attached(int slot) const noexcept;
    hal::MidiPort* port(int slot) noexcept; // the message thread's view (info, lost); null if none

    // MIDI OUT MODE (route()) and the unit's own transport outputs (the merge filter). Takes effect at once.
    void setRouting(const Routing& r, const OwnOutput& own) noexcept;
    PortStats stats(int slot) const noexcept;
    // The messages a tapped input (PortOptions::tap) received since the last call, oldest first; at most out.size().
    // One consumer thread (the message thread).
    std::size_t takeTapped(int slot, std::span<TapMessage> out) noexcept;
    static constexpr std::size_t kTapQueue = 512;

private:
    struct MergeMsg
    {
        std::int64_t timeNs;
        std::uint8_t size; // short: 1–3; SysEx piece: bytes in this piece
        bool sysex, last, aborted;
        std::array<std::uint8_t, kMergePiece> bytes;
    };
    struct Slot;
    void readerLoop(Slot& s) noexcept;
    void writerLoop(Slot& s) noexcept;
    void forward(Slot& src, const Message& m) noexcept;
    bool pushMerge(int to, int from, const MergeMsg& m) noexcept;
    void updateMask() noexcept;

    engine::midi_rt::MidiHub& hub_;
    const base::threads::ThreadMap& map_;
    std::array<std::unique_ptr<Slot>, kSlots> slots_;
    // merge_[to][from]: input `from`'s messages for output `to` (producer: from's reader, consumer: to's writer).
    std::unique_ptr<std::array<std::array<base::rt::SpscQueue<MergeMsg, kMergeQueue>, kSlots>, kSlots>> merge_;
    std::array<base::os::Event, kSlots> mergeReady_;
    std::array<std::atomic<std::uint32_t>, kSlots> mergeFrom_ {}; // per output: the inputs forwarded into it
    std::atomic<std::uint32_t> unitOut_ {0};                      // outputs that carry the unit (merge filter applies)
    std::atomic<std::uint32_t> hardwareThru_ {0};                 // outputs to switch to hardware THRU
    std::atomic<std::uint8_t> own_ {0};                           // OwnOutput bits: clock 1, startStop 2, spp 4
};
} // namespace midi
