// A monotonically increasing counter that one thread advances and another waits on: spin for a short time, then
// sleep in the kernel (base/os WaitWord). The fork-join DSP hand-off (plan §7.3) uses two of them: "job posted"
// (audio → dsp helper) and "job done" (helper → audio). Advancing is wait-free plus at most one wake-up system call,
// and only when the other side is actually asleep.
#pragma once

#include "base/Compiler.h"
#include "base/os/Time.h"
#include "base/os/WaitWord.h"

#include <atomic>
#include <cstdint>

namespace base::rt
{
class SequenceSignal
{
public:
    // Advances the counter by one and wakes a sleeping waiter. Returns the new value.
    std::uint32_t advance() noexcept
    {
        // seq_cst on both sides (Dekker pattern with the waiter: either it sees the new value or we see it sleeping).
        const auto v = value_.fetch_add(1, std::memory_order_seq_cst) + 1;
        if (sleeping_.load(std::memory_order_seq_cst) != 0)
            os::wakeAll(value_);
        return v;
    }

    std::uint32_t value() const noexcept { return value_.load(std::memory_order_acquire); }

    // Waits until the counter is ≥ target (in wrap-around order): spins for spinNs, then sleeps. timeoutNs < 0 waits
    // for ever. True when reached, false on timeout.
    bool waitFor(std::uint32_t target, std::int64_t spinNs, std::int64_t timeoutNs = -1) noexcept
    {
        if (reached(target))
            return true;
        const std::int64_t start = os::monotonicNs();
        while (os::monotonicNs() - start < spinNs)
        {
            if (reached(target))
                return true;
            cpuRelax();
        }
        for (;;)
        {
            const auto seen = value_.load(std::memory_order_acquire);
            if (static_cast<std::int32_t>(seen - target) >= 0)
                return true;
            std::int64_t left = -1;
            if (timeoutNs >= 0)
            {
                left = timeoutNs - (os::monotonicNs() - start);
                if (left <= 0)
                    return reached(target);
            }
            sleeping_.fetch_add(1, std::memory_order_seq_cst);
            os::waitWhileEqual(value_, seen, left);
            sleeping_.fetch_sub(1, std::memory_order_acq_rel);
        }
    }

private:
    bool reached(std::uint32_t target) const noexcept
    {
        return static_cast<std::int32_t>(value_.load(std::memory_order_acquire) - target) >= 0;
    }
    static void cpuRelax() noexcept
    {
#if defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__arm__) || defined(__aarch64__)
        __asm__ volatile("yield");
#endif
    }

    alignas(kCacheLine) std::atomic<std::uint32_t> value_ {0};
    std::atomic<std::uint32_t> sleeping_ {0};
};
} // namespace base::rt
