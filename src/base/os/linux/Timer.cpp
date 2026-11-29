#include "base/os/Time.h"

#include <cerrno>
#include <cstdint>
#include <sys/timerfd.h>
#include <unistd.h>

namespace base::os
{
Timer::Timer() noexcept : handle_(::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC)) {}

Timer::~Timer()
{
    if (handle_ >= 0)
        ::close(handle_);
}

Timer::Timer(Timer&& o) noexcept : handle_(o.handle_) { o.handle_ = -1; }

Timer& Timer::operator= (Timer&& o) noexcept
{
    if (this != &o)
    {
        if (handle_ >= 0)
            ::close(handle_);
        handle_ = o.handle_;
        o.handle_ = -1;
    }
    return *this;
}

bool Timer::arm(std::int64_t firstNs, std::int64_t periodNs) noexcept
{
    if (handle_ < 0)
        return false;
    itimerspec spec {};
    const std::int64_t first = firstNs > 0 ? firstNs : 1; // 0 would disarm
    spec.it_value.tv_sec = static_cast<time_t>(first / 1'000'000'000);
    spec.it_value.tv_nsec = static_cast<long>(first % 1'000'000'000);
    spec.it_interval.tv_sec = static_cast<time_t>(periodNs / 1'000'000'000);
    spec.it_interval.tv_nsec = static_cast<long>(periodNs % 1'000'000'000);
    return ::timerfd_settime(handle_, 0, &spec, nullptr) == 0;
}

void Timer::disarm() noexcept
{
    if (handle_ < 0)
        return;
    itimerspec spec {};
    ::timerfd_settime(handle_, 0, &spec, nullptr);
}

std::uint64_t Timer::consume() noexcept
{
    std::uint64_t expirations = 0;
    if (handle_ < 0 || ::read(handle_, &expirations, sizeof expirations) != static_cast<ssize_t>(sizeof expirations))
        return 0;
    return expirations;
}
} // namespace base::os
