// A pollable "something happened" flag: signal() from any thread (one non-blocking system call, real-time safe),
// consume() on the waiting thread, which can wait on it together with device handles through a Poller.
// Linux: eventfd.
#pragma once

#include <cstdint>

namespace base::os
{
class Event
{
public:
    Event() noexcept;
    ~Event();
    Event(const Event&) = delete;
    Event& operator= (const Event&) = delete;
    Event(Event&& o) noexcept;
    Event& operator= (Event&& o) noexcept;

    bool valid() const noexcept { return handle_ >= 0; }
    void signal() noexcept;
    // Number of signals since the last consume (0 if none); never blocks.
    std::uint64_t consume() noexcept;
    int nativeHandle() const noexcept { return handle_; }

private:
    int handle_ = -1;
};
} // namespace base::os
