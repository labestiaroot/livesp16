// A clock tests drive: monotonicNs() only moves when advance() is called or something sleeps (sleepUntilNs jumps
// straight to the deadline), so a UI loop at "60 Hz" runs as fast as the machine can. Thread-safe.
#pragma once

#include "hal/Clock.h"

#include <atomic>

namespace platform::shared
{
class VirtualClock final : public hal::Clock
{
public:
    explicit VirtualClock(std::int64_t startNs = 1'000'000'000) : now_(startNs) {}

    std::int64_t monotonicNs() const noexcept override { return now_.load(std::memory_order_acquire); }
    std::int64_t wallNs() const noexcept override { return kWallOrigin + monotonicNs(); }
    void sleepUntilNs(std::int64_t deadline) noexcept override
    {
        auto now = now_.load(std::memory_order_relaxed);
        while (now < deadline && ! now_.compare_exchange_weak(now, deadline, std::memory_order_acq_rel))
        {
        }
    }
    void advance(std::int64_t ns) noexcept { now_.fetch_add(ns, std::memory_order_acq_rel); }

    static constexpr std::int64_t kWallOrigin = 1'735'689'600'000'000'000LL; // 2025-01-01

private:
    std::atomic<std::int64_t> now_;
};
} // namespace platform::shared
