// Time for the platform-independent code above the engine: the UI loop, animations, coalescing windows, MIDI
// scheduling. Real platforms use the monotonic clock; the headless platform can run a virtual clock that tests
// advance explicitly. The engine itself counts frames, not nanoseconds.
#pragma once

#include <cstdint>

namespace hal
{
class Clock
{
public:
    virtual ~Clock() = default;
    virtual std::int64_t monotonicNs() const noexcept = 0;
    virtual std::int64_t wallNs() const noexcept = 0;
    // False when the wall clock is not set (the unit boots at 2016): file dates are then not meaningful.
    virtual bool wallTrusted() const noexcept { return true; }
    virtual void sleepUntilNs(std::int64_t deadline) noexcept = 0;
};

// The operating system's clocks.
class SystemClock final : public Clock
{
public:
    std::int64_t monotonicNs() const noexcept override;
    std::int64_t wallNs() const noexcept override;
    bool wallTrusted() const noexcept override;
    void sleepUntilNs(std::int64_t deadline) noexcept override;
};
} // namespace hal
