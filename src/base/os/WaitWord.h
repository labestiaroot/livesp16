// Block on a 32-bit atomic word until another thread changes it and wakes it (Linux futex; reserved: macOS
// os_sync_wait_on_address, Windows WaitOnAddress). The building block of every hand-off that must sleep (fork-join
// DSP join, worker queues) — no std::atomic::wait / counting_semaphore on real-time paths (GCC's spin-yield), no
// timed condition_variable (glibc 2.13 times it on the realtime clock, which jumps on the unit).
//
// wake* is a single system call and never blocks: safe on a real-time thread.
#pragma once

#include <atomic>
#include <cstdint>

namespace base::os
{
enum class WaitResult
{
    Woken,    // woken (or the word was already different, or a spurious wake-up: re-check the word)
    TimedOut, // the timeout passed
};

// Sleeps while word == expected, at most timeoutNs (< 0 = no limit; measured on the monotonic clock).
WaitResult waitWhileEqual(std::atomic<std::uint32_t>& word, std::uint32_t expected,
                          std::int64_t timeoutNs = -1) noexcept;
void wakeOne(std::atomic<std::uint32_t>& word) noexcept;
void wakeAll(std::atomic<std::uint32_t>& word) noexcept;
} // namespace base::os
