#include "base/os/Poller.h"

#include <array>
#include <cerrno>
#include <limits>
#include <sys/epoll.h>
#include <unistd.h>

namespace base::os
{
namespace
{
std::uint32_t toEpoll(std::uint32_t mask) noexcept
{
    std::uint32_t e = 0;
    if ((mask & kReadable) != 0)
        e |= EPOLLIN;
    if ((mask & kWritable) != 0)
        e |= EPOLLOUT;
    return e; // EPOLLERR and EPOLLHUP are always reported
}

std::uint32_t fromEpoll(std::uint32_t e) noexcept
{
    std::uint32_t mask = 0;
    if ((e & EPOLLIN) != 0)
        mask |= kReadable;
    if ((e & EPOLLOUT) != 0)
        mask |= kWritable;
    if ((e & (EPOLLERR | EPOLLHUP)) != 0)
        mask |= kError;
    return mask;
}
} // namespace

Poller::Poller() noexcept : handle_(::epoll_create1(EPOLL_CLOEXEC)) {}

Poller::~Poller()
{
    if (handle_ >= 0)
        ::close(handle_);
}

bool Poller::add(int fd, std::uint32_t mask, std::uint64_t tag) noexcept
{
    epoll_event ev {};
    ev.events = toEpoll(mask);
    ev.data.u64 = tag;
    return ::epoll_ctl(handle_, EPOLL_CTL_ADD, fd, &ev) == 0;
}

bool Poller::modify(int fd, std::uint32_t mask, std::uint64_t tag) noexcept
{
    epoll_event ev {};
    ev.events = toEpoll(mask);
    ev.data.u64 = tag;
    return ::epoll_ctl(handle_, EPOLL_CTL_MOD, fd, &ev) == 0;
}

bool Poller::remove(int fd) noexcept
{
    epoll_event ev {}; // kernels before 2.6.9 need a non-null pointer
    return ::epoll_ctl(handle_, EPOLL_CTL_DEL, fd, &ev) == 0;
}

int Poller::wait(std::span<PollReady> ready, std::int64_t timeoutNs) noexcept
{
    constexpr int kMax = 32;
    std::array<epoll_event, kMax> events {};
    const int max = ready.size() < kMax ? static_cast<int>(ready.size()) : kMax;
    if (max == 0)
        return 0;
    // epoll_wait has millisecond resolution: round up so a short timeout never becomes a busy poll.
    constexpr std::int64_t kMaxTimeoutNs = static_cast<std::int64_t>(std::numeric_limits<int>::max()) * 1'000'000;
    int timeoutMs = -1;
    if (timeoutNs >= kMaxTimeoutNs)
        timeoutMs = std::numeric_limits<int>::max();
    else if (timeoutNs >= 0)
        timeoutMs = static_cast<int>((timeoutNs + 999'999) / 1'000'000);
    const int n = ::epoll_wait(handle_, events.data(), max, timeoutMs);
    if (n < 0)
        return errno == EINTR ? 0 : -1;
    for (int i = 0; i < n; ++i)
        ready[static_cast<std::size_t>(i)] = {events[static_cast<std::size_t>(i)].data.u64,
                                              fromEpoll(events[static_cast<std::size_t>(i)].events)};
    return n;
}
} // namespace base::os
