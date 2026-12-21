#include "base/os/Time.h"

#include <cerrno>
#include <ctime>
#include <limits>

namespace base::os
{
namespace
{
std::int64_t read(clockid_t id) noexcept
{
    timespec ts {};
    ::clock_gettime(id, &ts);
    return static_cast<std::int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

timespec toTimespec(std::int64_t ns) noexcept
{
    if (ns <= 0)
        return timespec{};
    timespec ts {};
    const std::int64_t sec = ns / 1'000'000'000;
    if (sec > static_cast<std::int64_t>(std::numeric_limits<time_t>::max()))
    {
        ts.tv_sec = std::numeric_limits<time_t>::max();
        ts.tv_nsec = 999'999'999;
        return ts;
    }
    ts.tv_sec = static_cast<time_t>(sec);
    ts.tv_nsec = static_cast<long>(ns % 1'000'000'000);
    return ts;
}
} // namespace

std::int64_t monotonicNs() noexcept { return read(CLOCK_MONOTONIC); }
std::int64_t wallNs() noexcept { return read(CLOCK_REALTIME); }

void sleepUntilNs(std::int64_t deadline) noexcept
{
    const timespec ts = toTimespec(deadline);
    while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR)
    {
    }
}

void sleepForNs(std::int64_t duration) noexcept
{
    if (duration > 0)
    {
        const std::int64_t now = monotonicNs();
        const std::int64_t deadline = now >= 0 && duration > std::numeric_limits<std::int64_t>::max() - now
                                          ? std::numeric_limits<std::int64_t>::max()
                                          : now + duration;
        sleepUntilNs(deadline);
    }
}
} // namespace base::os
