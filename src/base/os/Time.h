// Clocks and sleeping. All engine/MIDI timing uses the monotonic clock in nanoseconds; the wall clock is for file
// dates and logs only (on the unit it starts at 2016 every boot).
#pragma once

#include <cstdint>

namespace base::os
{
std::int64_t monotonicNs() noexcept; // never jumps; arbitrary origin
std::int64_t wallNs() noexcept;      // Unix time

// Sleep until an absolute monotonic time (no drift accumulates over repeated periods). Returns early only on a
// signal; callers re-check their own condition.
void sleepUntilNs(std::int64_t monotonicDeadline) noexcept;
void sleepForNs(std::int64_t duration) noexcept;

// A periodic or one-shot timer whose expirations are read through a pollable handle (Poller). Not for real-time
// threads' own pacing (they use sleepUntilNs): for loops that also wait on device handles.
class Timer
{
public:
    Timer() noexcept;
    ~Timer();
    Timer(const Timer&) = delete;
    Timer& operator= (const Timer&) = delete;
    Timer(Timer&& o) noexcept;
    Timer& operator= (Timer&& o) noexcept;

    bool valid() const noexcept { return handle_ >= 0; }
    // First expiry after `firstNs`, then every `periodNs` (0 = one shot). False on failure.
    bool arm(std::int64_t firstNs, std::int64_t periodNs) noexcept;
    void disarm() noexcept;
    // Number of expirations since the last call (0 if none).
    std::uint64_t consume() noexcept;
    int nativeHandle() const noexcept { return handle_; }

private:
    int handle_ = -1;
};
} // namespace base::os
