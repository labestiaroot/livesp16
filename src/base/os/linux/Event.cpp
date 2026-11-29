#include "base/os/Event.h"

#include <sys/eventfd.h>
#include <unistd.h>

namespace base::os
{
Event::Event() noexcept : handle_(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}

Event::~Event()
{
    if (handle_ >= 0)
        ::close(handle_);
}

Event::Event(Event&& o) noexcept : handle_(o.handle_) { o.handle_ = -1; }

Event& Event::operator= (Event&& o) noexcept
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

void Event::signal() noexcept
{
    const std::uint64_t one = 1;
    if (handle_ < 0)
        return;
    [[maybe_unused]] const auto n = ::write(handle_, &one, sizeof one); // EAGAIN only at 2^64−1 pending: ignore
}

std::uint64_t Event::consume() noexcept
{
    std::uint64_t count = 0;
    if (handle_ < 0 || ::read(handle_, &count, sizeof count) != static_cast<ssize_t>(sizeof count))
        return 0;
    return count;
}
} // namespace base::os
