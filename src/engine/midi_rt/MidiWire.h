// The lock-free wire between the MIDI port threads (src/midi: readers and writers) and the engine's MIDI stage (plan
// §9.1, §9.2). It lives in the engine so that both sides can include it (midi/ → engine API, never the reverse).
//
//   reader thread (one per input port)  pushIn(port, event)     parsed channel / system messages, stamped on arrival
//   audio thread                        popIn(port, event)      MidiInQueue drains every port at the block start
//   audio thread                        pushOut(port, event)    the block's messages, frame-stamped, in time order
//   writer thread (one per output port) popOut(port, event)     the port's deadline heap (midi/Writer)
//   audio thread                        publishAnchor(anchor)   frame ↔ monotonic time, read by the writers
//
// One SPSC queue per port and direction: every queue has exactly one producer and one consumer. Ports are the
// PortManager's slots 0…kMaxPorts−1 (slot 0 = DIN, slot 1 = USB-B on the unit; the desktop assigns them, §9.2).
// SysEx is not received by the engine (A.3) and is merged by the port threads themselves (midi/Merge), so the wire
// carries messages of one to three bytes only.
#pragma once

#include "base/os/Event.h"
#include "base/rt/SeqLock.h"
#include "base/rt/SpscQueue.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <type_traits>

namespace engine::midi_rt
{
inline constexpr int kMaxPorts = 8; // power of two

// A parsed message from an input port.
struct MidiInEvent
{
    std::int64_t timeNs = 0;  // monotonic arrival time of its first byte (status)
    std::uint8_t port = 0;
    std::uint8_t size = 0;    // 1–3
    std::array<std::uint8_t, 3> bytes {};
};

// Standard MIDI 1.0 Song Position Pointer (0xF2 lsb msb): 14-bit count of MIDI beats (1 beat = 6 clocks = 1/16th).
constexpr int decodeSongPositionBeats(std::uint8_t lsb, std::uint8_t msb) noexcept
{
    return static_cast<int>(lsb & 0x7Fu) | (static_cast<int>(msb & 0x7Fu) << 7);
}

constexpr double songPositionBeatsToPpq(int sppBeats) noexcept
{
    return sppBeats > 0 ? static_cast<double>(sppBeats) * 0.25 : 0.0;
}

// Ordering class at equal deadlines (plan §9.2): realtime < system < channel.
enum class OutClass : std::uint8_t { Realtime, System, Channel };

constexpr OutClass classOf(std::uint8_t status) noexcept
{
    return status >= 0xF8 ? OutClass::Realtime : (status >= 0xF0 ? OutClass::System : OutClass::Channel);
}

// The order at equal times, finer than the class where the transport needs it: Stop (FC), then Song Position and the
// other system common, then Start / Continue (FA / FB), then the clock and the other realtime, then channel messages
// — a resume is "F2, FB, first tick" on one frame (MIDI 1.0: the SPP precedes the Continue), a start's notes follow
// its FA.
constexpr std::uint8_t orderOf(std::uint8_t status) noexcept
{
    if (status < 0xF0)
        return 4;
    switch (status)
    {
        case 0xFC: return 0;
        case 0xFA:
        case 0xFB: return 2;
        default: return status >= 0xF8 ? 3 : 1;
    }
}

// A message for an output port, stamped with the engine frame it belongs to (+ a fraction, 1/65536 frame).
struct MidiOutEvent
{
    std::int64_t frame = 0;
    std::int16_t frac = 0;    // −32768…32767 = −½…+½ frame
    std::uint8_t port = 0;
    std::uint8_t size = 0;    // 1–3
    std::array<std::uint8_t, 3> bytes {};
    OutClass cls() const noexcept { return classOf(bytes[0]); }
    std::uint8_t order() const noexcept { return orderOf(bytes[0]); }
    bool clock() const noexcept { return bytes[0] == 0xF8; }
};

static_assert(std::is_trivially_copyable_v<MidiInEvent> && std::is_trivially_copyable_v<MidiOutEvent>);

// Engine frame ↔ monotonic time (plan §9.1). `frame` was rendered at `ns` (the DLL-filtered period start); it is
// heard `leadNs` later (the measured output delay of the master device). Writers send a message of frame f at
// ns + (f − frame)·nsPerFrame + leadNs + the port's offset.
struct TimeAnchor
{
    std::int64_t frame = 0;
    std::int64_t ns = 0;
    double nsPerFrame = 1.0e9 / 44100.0;
    std::int64_t leadNs = 0;
    bool valid = false;

    double nsOf(double f) const noexcept { return static_cast<double>(ns) + (f - static_cast<double>(frame)) * nsPerFrame; }
    std::int64_t deadlineNs(const MidiOutEvent& e) const noexcept
    {
        const double f = static_cast<double>(e.frame) + static_cast<double>(e.frac) * (1.0 / 65536.0);
        return static_cast<std::int64_t>(nsOf(f)) + leadNs;
    }
};

// A beat grid to follow: from PRO DJ LINK (sync/ProDjLink, MidiHub::publishGrid: the master's beat at `beatNs`) or
// from the audio input (app/AudioBeatSync, MidiHub::publishAudioGrid: the beat at engine frame `beatFrame`).
struct BeatGrid
{
    bool valid = false;
    std::int64_t beatNs = 0; // monotonic time of a beat
    int beatInBar = 1;       // 1–4 of that beat
    double bpm = 0.0;        // the master's effective tempo (pitch applied)
    enum Mode : std::uint8_t { Bpm, Beat, Bar } mode = Bar; // PRO DJ LINK SYNC SETTING (A p.73)
    double beatFrame = -1.0; // ≥ 0: the engine frame rendered on that beat (used instead of beatNs; the audio input)
    bool holding = false;    // the audio input's beats are not heard now: the grid runs on (shown as a lost sync)
};

class MidiHub
{
public:
    static constexpr std::size_t kInQueue = 1024;
    static constexpr std::size_t kOutQueue = 2048;

    // ---- reader threads (one producer per port) ----
    bool pushIn(int port, const MidiInEvent& e) noexcept
    {
        if (in_[slot(port)].push(e))
            return true;
        inDropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    // ---- audio thread ----
    bool popIn(int port, MidiInEvent& e) noexcept { return in_[slot(port)].pop(e); }
    bool pushOut(const MidiOutEvent& e) noexcept
    {
        if ((outMask_.load(std::memory_order_acquire) >> slot(e.port) & 1u) == 0)
            return false; // nobody writes this port: the caller counts it (sent_ must not be inflated)
        if (out_[slot(e.port)].push(e))
            return true;
        outDropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    void publishAnchor(const TimeAnchor& a) noexcept { anchor_.store(a); }
    // The PRO DJ LINK master's grid (audio thread: read when gridSeq() moved).
    BeatGrid grid() const noexcept { return grid_.load(); }
    std::uint32_t gridSeq() const noexcept { return gridSeq_.load(std::memory_order_acquire); }
    // The audio input's grid (AUDIO IN sync), the same way.
    BeatGrid audioGrid() const noexcept { return audioGrid_.load(); }
    std::uint32_t audioGridSeq() const noexcept { return audioGridSeq_.load(std::memory_order_acquire); }
    // Wakes the port's writer after a block queued messages for it (one eventfd write, real-time safe).
    void signalOut(int port) noexcept
    {
        if ((outMask_.load(std::memory_order_acquire) >> slot(port) & 1u) != 0)
            outReady_[slot(port)].signal();
    }
    // ---- writer threads ----
    bool popOut(int port, MidiOutEvent& e) noexcept { return out_[slot(port)].pop(e); }
    int outHandle(int port) const noexcept { return outReady_[slot(port)].nativeHandle(); } // pollable
    void consumeOut(int port) noexcept { outReady_[slot(port)].consume(); }
    TimeAnchor anchor() const noexcept { return anchor_.load(); }

    // ---- the PRO DJ LINK listener (its thread) ----
    void publishGrid(const BeatGrid& g) noexcept
    {
        grid_.store(g);
        gridSeq_.fetch_add(1, std::memory_order_release);
    }
    // ---- the audio input's beat tracker (app/AudioBeatSync's thread) ----
    void publishAudioGrid(const BeatGrid& g) noexcept
    {
        audioGrid_.store(g);
        audioGridSeq_.fetch_add(1, std::memory_order_release);
    }

    // ---- the port manager (message thread) ----
    // Output ports that have a writer (bit p): the engine only queues for those. Inputs need no mask (an empty queue).
    void setOutputMask(std::uint32_t mask) noexcept { outMask_.store(mask, std::memory_order_release); }
    std::uint32_t outputMask() const noexcept { return outMask_.load(std::memory_order_acquire); }
    // New reader / writer threads take over the port-thread sides of the slot's queues (between two threads of a port,
    // never during one); the audio thread keeps its consumer (in_) and producer (out_) sides.
    void releasePort(int port) noexcept
    {
        in_[slot(port)].releaseProducer();
        out_[slot(port)].releaseConsumer();
    }
    // A port was (re)connected or its role changed: the engine ends the port's sounding notes (hanging-note guard).
    void bumpGeneration(int port) noexcept { generation_[slot(port)].fetch_add(1, std::memory_order_release); }
    std::uint32_t generation(int port) const noexcept { return generation_[slot(port)].load(std::memory_order_acquire); }

    std::uint64_t inDropped() const noexcept { return inDropped_.load(std::memory_order_relaxed); }
    std::uint64_t outDropped() const noexcept { return outDropped_.load(std::memory_order_relaxed); }
    // Writer-side drops (buffer/SysEx full), published by PortManager so MidiStage::stats() never loses them.
    void addWriterDropped(std::uint64_t n) noexcept { writerDropped_.fetch_add(n, std::memory_order_relaxed); }
    std::uint64_t writerDropped() const noexcept { return writerDropped_.load(std::memory_order_relaxed); }

private:
    static std::size_t slot(int port) noexcept { return static_cast<std::size_t>(port & (kMaxPorts - 1)); }

    std::array<base::rt::SpscQueue<MidiInEvent, kInQueue>, kMaxPorts> in_;
    std::array<base::rt::SpscQueue<MidiOutEvent, kOutQueue>, kMaxPorts> out_;
    std::array<base::os::Event, kMaxPorts> outReady_;
    base::rt::SeqLock<TimeAnchor> anchor_;
    base::rt::SeqLock<BeatGrid> grid_, audioGrid_;
    std::atomic<std::uint32_t> gridSeq_ {0}, audioGridSeq_ {0};
    std::atomic<std::uint32_t> outMask_ {0};
    std::array<std::atomic<std::uint32_t>, kMaxPorts> generation_ {};
    std::atomic<std::uint64_t> inDropped_ {0}, outDropped_ {0}, writerDropped_ {0};
};
} // namespace engine::midi_rt
