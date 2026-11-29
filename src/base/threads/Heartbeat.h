// Liveness of the long-lived threads (plan §7.4): each role's loop calls beat() once per iteration; the watchdog
// compares the last beat time with the role's allowed lateness. Wait-free; real-time safe (one relaxed store and
// one clock read per beat).
#pragma once

#include "base/os/Time.h"
#include "base/threads/Role.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace base::threads
{
class Heartbeats
{
public:
    struct Status
    {
        bool registered = false;
        std::uint64_t beats = 0;
        std::int64_t lastNs = 0;
        std::int64_t allowedNs = 0; // late beyond this = stalled
    };

    // Message thread, before the role's thread starts. allowedNs ≤ 0 unregisters.
    void enable(Role r, std::int64_t allowedNs) noexcept
    {
        auto& e = entries_[static_cast<std::size_t>(r)];
        e.allowed.store(allowedNs, std::memory_order_relaxed);
        e.last.store(os::monotonicNs(), std::memory_order_relaxed);
    }

    // The role's thread.
    void beat(Role r) noexcept
    {
        auto& e = entries_[static_cast<std::size_t>(r)];
        e.last.store(os::monotonicNs(), std::memory_order_relaxed);
        e.count.fetch_add(1, std::memory_order_relaxed);
    }

    // Any thread (the watchdog).
    Status status(Role r) const noexcept
    {
        const auto& e = entries_[static_cast<std::size_t>(r)];
        const auto allowed = e.allowed.load(std::memory_order_relaxed);
        return {allowed > 0, e.count.load(std::memory_order_relaxed), e.last.load(std::memory_order_relaxed), allowed};
    }

    // How late the role is now (0 when on time or not registered).
    std::int64_t lateness(Role r, std::int64_t nowNs) const noexcept
    {
        const Status s = status(r);
        if (! s.registered)
            return 0;
        const auto late = nowNs - s.lastNs - s.allowedNs;
        return late > 0 ? late : 0;
    }

private:
    struct Entry
    {
        std::atomic<std::int64_t> last {0};
        std::atomic<std::int64_t> allowed {0};
        std::atomic<std::uint64_t> count {0};
    };
    std::array<Entry, kRoleCount> entries_ {};
};
} // namespace base::threads
