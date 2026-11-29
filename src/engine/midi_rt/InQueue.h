// MIDI input timing (plan §9.1; ported from v1 PR #13 engine/midi/MidiInQueue): every message is stamped on arrival
// and played at arrival + a fixed latency, so the timing is jitter-free, not just fast.
//
//   reader thread  parse + monotonic stamp → MidiHub::pushIn (midi/PortManager)
//   audio thread   AudioClock maps monotonic time ↔ engine frames with the device period's anchor (a second-order DLL
//                  filters the callback's wake-up jitter, base/time/Dll's loop); InQueue drains every port, schedules
//                  each event at frameOf(arrival) + latencyFor(period) and hands out the events due in the current
//                  64-frame block with their in-block frame
//
// Fixed latency: one period rounded up to 64 (plus one block when the period is not a multiple of 64: the adapter's
// carried-over frames). An event that would land before the block (a stalled callback) plays at frame 0 and is
// counted late().
#pragma once

#include "engine/Block.h"
#include "engine/midi_rt/MidiWire.h"

#include <array>
#include <cstdint>

namespace engine::midi_rt
{
// Monotonic time ↔ engine frames (audio thread; the writers read the published anchor).
class AudioClock
{
public:
    static constexpr double kBandwidthHz = 0.25;         // DLL bandwidth: callback jitter filtered, ppm drift followed
    static constexpr std::int64_t kResyncNs = 20000000;  // a 20 ms error (xrun, device restart) re-anchors

    void prepare(double sampleRate) noexcept;
    // Once per device period: the engine frame of the period's first frame, the callback's monotonic time (0 = no
    // clock: tests and offline renders; time is then synthetic = frame · nsPerFrame), the period's frames and the
    // frames until that first frame is heard (the device's measured output delay; 0 = unknown: two periods). The
    // anchor's lead is never under one period (a message is never due before it is produced).
    void period(std::int64_t frame, std::int64_t timeNs, int frames, int outputLatencyFrames = 0) noexcept;
    const TimeAnchor& anchor() const noexcept { return anchor_; }
    double frameOf(std::int64_t timeNs) const noexcept
    {
        return static_cast<double>(anchor_.frame) + static_cast<double>(timeNs - anchor_.ns) / anchor_.nsPerFrame;
    }
    int periodFrames() const noexcept { return periodFrames_; }
    bool synthetic() const noexcept { return synthetic_; }

private:
    double nominalNsPerFrame_ = 1.0e9 / base::kEngineRate;
    TimeAnchor anchor_ {};
    double predictedNs_ = 0.0; // DLL: filtered time of anchor_.frame
    bool init_ = false, synthetic_ = true;
    int periodFrames_ = kBlockFrames;
};

// A due event: the message and its frame inside the current block.
struct DueEvent
{
    MidiInEvent event;
    double exactFrame; // scheduled engine frame, fractional, not clamped when late (the clock follower's tick time)
    int frame;         // 0…63 inside the block
};

class InQueue
{
public:
    static constexpr int kMaxPending = 512; // events scheduled for later blocks (≥ 2 periods of a busy stream)
    static constexpr int kMaxDue = 256;     // events handed out per block; the rest waits for the next block

    void prepare() noexcept { numPending_ = numDue_ = 0; }
    static int latencyFor(int periodFrames) noexcept
    {
        const int p = periodFrames < kBlockFrames ? kBlockFrames : periodFrames;
        const int up = (p + kBlockFrames - 1) / kBlockFrames * kBlockFrames;
        return p % kBlockFrames == 0 ? up : up + kBlockFrames;
    }
    // Drains the ports' queues, schedules them, and collects the events of [blockStart, blockStart + 64) in time
    // order (equal times: arrival order).
    void collect(MidiHub& hub, const AudioClock& clock, std::int64_t blockStart, int latency) noexcept;
    // Tests and the headless loopback: one event at an exact engine frame.
    void schedule(const MidiInEvent& e, double frame) noexcept;
    const DueEvent* begin() const noexcept { return due_.data(); }
    const DueEvent* end() const noexcept { return due_.data() + numDue_; }
    int count() const noexcept { return numDue_; }
    std::uint64_t late() const noexcept { return late_; }
    std::uint64_t dropped() const noexcept { return dropped_; }
    std::uint64_t received() const noexcept { return received_; }

private:
    struct Pending
    {
        MidiInEvent event;
        double at;
        std::uint32_t seq;
    };

    std::array<Pending, kMaxPending> pending_;
    std::array<DueEvent, kMaxDue> due_;
    int numPending_ = 0, numDue_ = 0;
    std::uint32_t seq_ = 0;
    std::uint64_t late_ = 0, dropped_ = 0, received_ = 0;
};
} // namespace engine::midi_rt
