// One output port's writer (plan §9.2): every message for the port — the engine's notes, CCs, bank / program and
// clock (FA / FB / FC / F2 / F8), and the input merged into it (midi/Merge) — goes through one deadline min-heap keyed
// (deadline, order: transport / clock before channel, arrival), so nothing overtakes what was due first. The port thread
// (PortManager) calls service(now) when the next message is due; service never blocks:
//
//   deadline     engine messages: TimeAnchor::deadlineNs(frame) (+ lead, the master device's measured delay) + the
//                port's offset; merged input: its arrival time (as soon as possible)
//   pre-roll     a byte-rate port (DIN, 3,125 B/s) writes a message bytes × 320 µs before its deadline (DinBudget) and
//                holds back while the driver already has more than maxBacklog queued
//   partial      the port took fewer bytes: the rest goes first on the next call (POLLOUT wait in the thread)
//   stale clock  a clock tick more than 50 ms late is dropped (a late tick is worse than none); notes are still sent
//   SysEx        merged SysEx chunks are written in order and atomically: while one is open on the wire only
//                realtime bytes may cut in (MIDI allows that); an aborted SysEx is closed with F7
//   running      optional running status for channel messages (system common and SysEx cancel it)
//   realtime     single realtime bytes use the port's realtime queue where it has one (the unit's DIN driver)
//
// No allocation after construction; one writer per port, used by its thread only (push from the same thread).
#pragma once

#include "engine/midi_rt/MidiWire.h"
#include "hal/Midi.h"
#include "midi/DinBudget.h"

#include <array>
#include <cstdint>
#include <limits>
#include <span>

namespace midi
{
class Writer
{
public:
    static constexpr int kCapacity = 4096;           // messages in the heap
    static constexpr std::size_t kSysexBytes = 8192; // merged SysEx bytes waiting
    static constexpr std::int64_t kNever = std::numeric_limits<std::int64_t>::max();
    static constexpr std::int64_t kDinMaxBacklogNs = 20'000'000; // 20 ms (~62 bytes at 3,125 B/s DIN)
    static constexpr std::int64_t kUsbMaxBacklogNs = 5'000'000;  // 5 ms for USB MIDI ports

    static constexpr std::int64_t defaultMaxBacklogNs(int bytesPerSecond) noexcept
    {
        return bytesPerSecond > 0 ? kDinMaxBacklogNs : kUsbMaxBacklogNs;
    }

    struct Config
    {
        std::int64_t offsetNs = 0;        // the port's offset (UTILITY › MIDI PORTS, −50…+50 ms)
        int bytesPerSecond = 0;           // 3125 for DIN, 0 = no limit
        bool runningStatus = false;
        bool realtimeQueue = false;       // the port can send realtime bytes ahead of its queue
        std::int64_t staleClockNs = 50'000'000;
        std::int64_t maxBacklogNs = kDinMaxBacklogNs;
        std::int64_t lateNs = 1'000'000;  // later than this past the deadline counts as late()
    };

    void configure(const Config& c) noexcept;
    const Config& config() const noexcept { return config_; }

    // ---- input ----
    bool push(const engine::midi_rt::MidiOutEvent& e, const engine::midi_rt::TimeAnchor& a) noexcept;
    bool pushAt(std::int64_t deadlineNs, std::span<const std::uint8_t> bytes) noexcept; // 1–3 bytes
    // Merged input (deadline = arrival): kept in arrival order among itself, whatever the status (a merge forwards,
    // it does not re-sort a device's stream).
    bool pushMerged(std::int64_t arrivalNs, std::span<const std::uint8_t> bytes) noexcept;
    bool pushSysex(std::span<const std::uint8_t> chunk, bool last, bool aborted) noexcept;
    void clear() noexcept; // drop everything waiting (port closed)

    // ---- output ----
    // Writes everything due at `nowNs` that the port takes; returns when to call again (kNever = nothing waits, the
    // thread sleeps until new input; a time ≤ now = the port is full: wait for POLLOUT).
    std::int64_t service(std::int64_t nowNs, hal::MidiPort& port) noexcept;

    bool empty() const noexcept { return size_ == 0 && sysexLen_ == 0 && partialLen_ == 0 && ! sysexForceClose_; }
    int size() const noexcept { return size_; }
    std::uint64_t written() const noexcept { return written_; }
    std::uint64_t bytesWritten() const noexcept { return bytes_; }
    std::uint64_t late() const noexcept { return late_; }
    std::uint64_t staleClocks() const noexcept { return stale_; }
    std::uint64_t dropped() const noexcept { return dropped_; } // heap / SysEx buffer full
    std::uint64_t lostPortDrops() const noexcept { return lostPortDrops_; }       // port.write() < 0 (port lost)
    std::uint64_t backpressureRetries() const noexcept { return backpressure_; }  // port.write() == 0 (full, retry)
    std::int64_t worstLatenessNs() const noexcept { return worstLate_; }

private:
    static constexpr std::uint8_t kMergedOrder = 2; // between the engine's Start / Continue and its clock
    struct Entry
    {
        std::int64_t deadline;
        std::uint32_t seq;
        std::uint8_t cls, order, size; // order: engine::midi_rt::orderOf (FC < F2 < FA / FB < F8 < channel)
        std::array<std::uint8_t, 3> bytes;
    };
    static bool before(const Entry& a, const Entry& b) noexcept
    {
        if (a.deadline != b.deadline)
            return a.deadline < b.deadline;
        if (a.order != b.order)
            return a.order < b.order;
        return a.seq < b.seq;
    }
    bool insert(const Entry& e) noexcept;
    void popTop() noexcept;
    bool writeBytes(std::span<const std::uint8_t> b, std::int64_t now, hal::MidiPort& port) noexcept; // false = full
    bool writeSysex(std::int64_t now, hal::MidiPort& port) noexcept;

    Config config_ {};
    DinBudget budget_ {};
    std::array<Entry, kCapacity> heap_ {};
    int size_ = 0;
    std::uint32_t seq_ = 0;
    std::array<std::uint8_t, kSysexBytes> sysex_ {}; // ring of merged SysEx bytes
    std::size_t sysexHead_ = 0, sysexLen_ = 0, sysexEnd_ = 0; // sysexEnd_: bytes of complete SysEx ready (≤ len)
    bool sysexOpen_ = false;                                  // a SysEx is half written on the wire
    bool sysexForceClose_ = false; // emit a closing 0xF7 once ready bytes drain (overflow recovery)
    std::array<std::uint8_t, 4> partial_ {};
    std::size_t partialLen_ = 0;
    std::uint8_t running_ = 0;
    std::uint64_t written_ = 0, bytes_ = 0, late_ = 0, stale_ = 0, dropped_ = 0;
    std::uint64_t lostPortDrops_ = 0, backpressure_ = 0;
    std::int64_t worstLate_ = 0;
};
} // namespace midi
