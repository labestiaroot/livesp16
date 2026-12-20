// Frame-stamped MIDI output of one engine block (plan §9.2, §9.5; ported from v1 PR #13 engine/midi/MidiOutScheduler).
// Audio thread only, no allocation. Every message carries the engine frame it belongs to (+ a 1/65536 fraction for
// clock ticks); endBlock() hands the block's messages, in time order (equal times: system before channel), to the
// hub's per-port queues. The port's writer thread (midi/Writer) turns frames into deadlines (TimeAnchor) and keeps
// notes, CCs, clock and merged input in one ordered queue.
//
// Notes: note() sends Note On now and keeps the Note Off for frame + length (a per-port pending-off list). A
// 128-bit sounding table per (port, channel) is the hanging-note guard: allNotesOff(port) / allNotesOff() send a Note
// Off for every sounding note (stop, port change) and drop their pending offs; trackNotesOff(t) ends the notes a
// track started (its type left MIDI / AS-1, ALL NOTE OFF). A note still sounding when the same note starts again is
// ended first (Note Off, then Note On, same frame).
#pragma once

#include "base/Limits.h"
#include "engine/Block.h"
#include "engine/midi_rt/MidiWire.h"

#include <array>
#include <cstdint>

namespace engine::midi_rt
{
inline constexpr int kChannels = base::kMidiChannels;
constexpr int channelOf(std::uint8_t status) noexcept { return status & (kChannels - 1); }

class OutScheduler
{
public:
    static constexpr int kMaxBlockEvents = 1024; // per block: 16 tracks × (12 CC + PB + AT + 4 notes) × 2 ports, offs
    static constexpr int kMaxPendingOffs = 1024;

    void attach(MidiHub* hub) noexcept { hub_ = hub; }
    void reset() noexcept; // forget everything (prepare)
    void setLatencyFrames(int frames) noexcept { latencyFrames_ = frames < 0 ? 0 : frames; }

    // The block whose messages are collected: [blockStart, blockStart + 64).
    void beginBlock(std::int64_t blockStart) noexcept { blockStart_ = blockStart; }
    // owner = the track that plays the note (its notes end with trackNotesOff / rackTrackNotesOff), −1 = none.
    void note(int port, int ch, int note, int vel, std::int64_t frame, std::int64_t lengthFrames, int owner = -1,
              int rack = 0) noexcept;
    void noteOff(int port, int ch, int note, std::int64_t frame) noexcept;
    void cc(int port, int ch, int cc, int value, std::int64_t frame) noexcept;
    // `frac` = exact time − frame in 1/65536 frame (clock ticks keep their exact time).
    void message(int port, std::uint8_t b0, std::uint8_t b1, std::uint8_t b2, int size, std::int64_t frame,
                 std::int16_t frac = 0) noexcept;
    void allNotesOff(int port) noexcept; // every sounding note of the port, at the block start
    void allNotesOff() noexcept;         // every port
    void trackNotesOff(int track) noexcept;
    void rackNotesOff(int rack) noexcept;
    void rackTrackNotesOff(int rack, int track) noexcept;
    // The pending Note Offs due in this block, then the block's messages sorted by time → the hub.
    void endBlock() noexcept;

    bool sounding(int port, int ch, int note) const noexcept
    {
        return (sounding_[idx(port, ch)][static_cast<std::size_t>((note >> 5) & 3)] >> (note & 31) & 1u) != 0;
    }
    int soundingCount() const noexcept;
    std::uint64_t dropped() const noexcept { return dropped_; } // block full / hub full
    std::uint64_t burstTruncations() const noexcept { return burstTruncations_; } // a burst that did not fit the block
    std::uint64_t sent() const noexcept { return sent_; }
    int pendingCount() const noexcept { return numEvents_; } // the block's messages before endBlock() (tests)
    const MidiOutEvent* pendingBegin() const noexcept { return events_.data(); }

private:
    static std::size_t idx(int port, int ch) noexcept
    {
        return static_cast<std::size_t>((port & (kMaxPorts - 1)) * kChannels + (ch & (kChannels - 1)));
    }
    void push(const MidiOutEvent& e) noexcept;
    void setSounding(int port, int ch, int note, bool on) noexcept;
    void removePendingOff(int port, int ch, int note) noexcept;

    struct PendingOff
    {
        std::int64_t at;
        std::uint8_t port, ch, note;
        std::int8_t owner;
        std::int8_t rack = 0;
    };
    MidiHub* hub_ = nullptr;
    std::int64_t blockStart_ = 0;
    std::array<MidiOutEvent, kMaxBlockEvents> events_;
    std::array<PendingOff, kMaxPendingOffs> offs_;
    int numEvents_ = 0, numOffs_ = 0;
    std::array<std::array<std::uint32_t, 4>, kMaxPorts * kChannels> sounding_ {};
    std::uint64_t dropped_ = 0, sent_ = 0, burstTruncations_ = 0;
    int latencyFrames_ = 0;
};
} // namespace engine::midi_rt
