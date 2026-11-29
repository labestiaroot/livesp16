#include "base/os/WaitWord.h"

#include <cerrno>
#include <climits>
#include <ctime>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace base::os
{
namespace
{
static_assert(sizeof(std::atomic<std::uint32_t>) == sizeof(std::uint32_t), "futex needs a plain 32-bit word");

long futex(std::atomic<std::uint32_t>& word, int op, std::uint32_t value, const timespec* timeout) noexcept
{
    return ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&word), op, value, timeout, nullptr, 0);
}
} // namespace

WaitResult waitWhileEqual(std::atomic<std::uint32_t>& word, std::uint32_t expected, std::int64_t timeoutNs) noexcept
{
    if (word.load(std::memory_order_acquire) != expected)
        return WaitResult::Woken;
    // FUTEX_WAIT takes a relative timeout, measured by the kernel on CLOCK_MONOTONIC.
    timespec ts {};
    const timespec* timeout = nullptr;
    if (timeoutNs >= 0)
    {
        ts.tv_sec = static_cast<time_t>(timeoutNs / 1'000'000'000);
        ts.tv_nsec = static_cast<long>(timeoutNs % 1'000'000'000);
        timeout = &ts;
    }
    if (futex(word, FUTEX_WAIT_PRIVATE, expected, timeout) != 0 && errno == ETIMEDOUT)
        return WaitResult::TimedOut;
    return WaitResult::Woken;
}

void wakeOne(std::atomic<std::uint32_t>& word) noexcept { futex(word, FUTEX_WAKE_PRIVATE, 1, nullptr); }
void wakeAll(std::atomic<std::uint32_t>& word) noexcept { futex(word, FUTEX_WAKE_PRIVATE, INT_MAX, nullptr); }
} // namespace base::os
