// Wait on several handles (device fds, Events, Timers, sockets) with a timeout. Linux: epoll.
// One Poller belongs to one thread.
#pragma once

#include <cstdint>
#include <span>

namespace base::os
{
enum PollMask : std::uint32_t
{
    kReadable = 1u << 0,
    kWritable = 1u << 1,
    kError = 1u << 2, // error or hang-up (a device that was unplugged)
};

struct PollReady
{
    std::uint64_t tag = 0;  // the caller's tag given to add()
    std::uint32_t mask = 0; // PollMask bits
};

class Poller
{
public:
    Poller() noexcept;
    ~Poller();
    Poller(const Poller&) = delete;
    Poller& operator= (const Poller&) = delete;

    bool valid() const noexcept { return handle_ >= 0; }
    bool add(int nativeHandle, std::uint32_t mask, std::uint64_t tag) noexcept;
    bool modify(int nativeHandle, std::uint32_t mask, std::uint64_t tag) noexcept;
    bool remove(int nativeHandle) noexcept;
    // Waits up to timeoutNs (< 0 = no limit, 0 = poll). Returns the number of entries filled in `ready` (0 on timeout,
    // −1 on error other than an interrupting signal).
    int wait(std::span<PollReady> ready, std::int64_t timeoutNs) noexcept;

private:
    int handle_ = -1;
};
} // namespace base::os
