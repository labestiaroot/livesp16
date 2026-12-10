// Bounded single-producer / single-consumer lock-free queue. Wait-free, never allocates after construction,
// trivially-copyable payloads only. Capacity is a power of two. (Ported from v1 core/util/SpscQueue.h.)
//
// With APP_RT_CHECKS the single-producer / single-consumer contract is asserted (plan §7.2): the first thread that
// pushes (pops) owns that side; another thread doing so aborts. releaseOwnership() hands the sides over on purpose
// (e.g. after the producer thread was joined and a new one takes over).
#pragma once

#include "base/Compiler.h"
#include "base/rt/RealtimeContract.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

namespace base::rt
{
template <typename T, std::size_t Capacity>
class SpscQueue
{
    static_assert((Capacity & (Capacity - 1)) == 0 && Capacity >= 2, "capacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<T>, "payloads cross threads by copy");

public:
    // Producer thread only. False when full (the caller decides: drop, coalesce or retry next block).
    bool push(const T& value) noexcept
    {
#if APP_RT_CHECKS
        checkOwner(producer_, "push");
#endif
        const auto head = head_.load(std::memory_order_relaxed);
        if (head - tailCache_ == Capacity)
        {
            tailCache_ = tail_.load(std::memory_order_acquire);
            if (head - tailCache_ == Capacity)
                return false;
        }
        slots_[head & (Capacity - 1)] = value;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Consumer thread only.
    bool pop(T& out) noexcept
    {
#if APP_RT_CHECKS
        checkOwner(consumer_, "pop");
#endif
        const auto tail = tail_.load(std::memory_order_relaxed);
        if (tail == headCache_)
        {
            headCache_ = head_.load(std::memory_order_acquire);
            if (tail == headCache_)
                return false;
        }
        out = slots_[tail & (Capacity - 1)];
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    static constexpr std::size_t capacity() noexcept { return Capacity; }

    // Approximate number of queued items (exact when called from the producer or the consumer while the other side
    // is idle). For meters and tests.
    std::size_t sizeApprox() const noexcept
    {
        return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire);
    }

    void releaseProducer() noexcept
    {
#if APP_RT_CHECKS
        producer_.store(nullptr, std::memory_order_release);
#endif
    }

    void releaseConsumer() noexcept
    {
#if APP_RT_CHECKS
        consumer_.store(nullptr, std::memory_order_release);
#endif
    }

    void releaseOwnership() noexcept
    {
        releaseProducer();
        releaseConsumer();
    }

private:
#if APP_RT_CHECKS
    static void checkOwner(std::atomic<const void*>& owner, const char* what) noexcept
    {
        const void* me = threadToken();
        const void* cur = owner.load(std::memory_order_acquire);
        if (cur == me)
            return;
        const void* expected = nullptr;
        if (cur == nullptr &&
            owner.compare_exchange_strong(expected, me, std::memory_order_acq_rel, std::memory_order_acquire))
            return;
        std::fprintf(stderr, // rt-ok: contract violation, aborts next
                     "SpscQueue: %s from a second thread (single-producer/consumer contract)\n", what);
        std::abort();
    }
    std::atomic<const void*> producer_ {nullptr};
    std::atomic<const void*> consumer_ {nullptr};
#endif
    // Producer and consumer indices on separate cache lines (Cortex-A9: 32-byte lines; 64 is safe everywhere).
    alignas(kCacheLine) std::atomic<std::size_t> head_ {0};
    std::size_t tailCache_ = 0; // producer's view of tail_
    alignas(kCacheLine) std::atomic<std::size_t> tail_ {0};
    std::size_t headCache_ = 0; // consumer's view of head_
    alignas(kCacheLine) std::array<T, Capacity> slots_ {};
};
} // namespace base::rt
