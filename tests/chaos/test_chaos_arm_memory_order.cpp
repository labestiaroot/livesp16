// ARMv7 weak-memory litmus suite (PR-T3): the hand-offs whose correctness depends on release/acquire, run on x86_64
// (plain and under TSan) and on armel under qemu-arm. 1: WaitWord wake-ups are never lost. 2: the SPSC queue carries a
// non-atomic side payload. 3: the MPSC queue carries one non-atomic slot per producer.
#include "base/os/WaitWord.h"
#include "base/rt/MpscQueue.h"
#include "base/rt/SpscQueue.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <thread>

namespace
{
// Waits (bounded: 100 x 50 ms) until word >= target; counts real timeouts so a lost wake-up fails, not hangs.
bool waitUntilAtLeast(std::atomic<std::uint32_t>& word, std::uint32_t target, std::atomic<int>& timeouts) noexcept
{
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        const std::uint32_t seen = word.load(std::memory_order_acquire);
        if (seen >= target)
            return true;
        if (base::os::waitWhileEqual(word, seen, 50'000'000) == base::os::WaitResult::TimedOut)
            timeouts.fetch_add(1, std::memory_order_relaxed);
    }
    return word.load(std::memory_order_acquire) >= target;
}

constexpr std::uint32_t payloadOf(std::uint32_t index) noexcept
{
    return index * 2654435761u ^ 0x5A5A5A5Au;
}
} // namespace

TEST_CASE("chaos.litmus: WaitWord hand-offs lose no wakeup", "[chaos][litmus]")
{
    SECTION("2000 tight ping-pong handoffs")
    {
        std::atomic<std::uint32_t> ping{0};
        std::atomic<std::uint32_t> pong{0};
        std::atomic<int> timeouts{0};
        constexpr std::uint32_t kHandoffs = 2000;
        std::thread waiter(
            [&ping, &pong, &timeouts]
            {
                for (std::uint32_t i = 1; i <= kHandoffs; ++i)
                {
                    if (! waitUntilAtLeast(ping, i, timeouts))
                        return;
                    pong.store(i, std::memory_order_release);
                    base::os::wakeOne(pong);
                }
            });
        bool completed = true;
        for (std::uint32_t i = 1; i <= kHandoffs; ++i)
        {
            ping.store(i, std::memory_order_release);
            base::os::wakeOne(ping);
            if (! waitUntilAtLeast(pong, i, timeouts))
            {
                completed = false;
                break;
            }
        }
        if (! completed)
        {
            // Let the waiter finish its remaining (already satisfied) handoffs.
            ping.store(kHandoffs, std::memory_order_release);
            base::os::wakeAll(ping);
        }
        waiter.join();
        INFO("futex timeouts: " << timeouts.load());
        CHECK(completed);
    }

    SECTION("wakeAll releases two waiters")
    {
        std::atomic<std::uint32_t> word{0};
        std::atomic<int> timeouts{0};
        std::atomic<int> ready{0};
        std::atomic<int> done{0};
        std::array<std::thread, 2> waiters;
        for (auto& waiter : waiters)
            waiter = std::thread(
                [&word, &timeouts, &ready, &done]
                {
                    ready.fetch_add(1, std::memory_order_release);
                    if (waitUntilAtLeast(word, 1, timeouts))
                        done.fetch_add(1, std::memory_order_relaxed);
                });
        // Bounded: even if a waiter is not parked yet, the release store means it will not wait at all.
        for (int spin = 0; ready.load(std::memory_order_acquire) < 2 && spin < 1'000'000; ++spin)
            std::this_thread::yield();
        word.store(1, std::memory_order_release);
        base::os::wakeAll(word);
        for (auto& waiter : waiters)
            waiter.join();
        INFO("futex timeouts: " << timeouts.load());
        CHECK(done.load() == 2);
    }
}

TEST_CASE("chaos.litmus: SpscQueue publishes its side payload", "[chaos][litmus]")
{
    base::rt::SpscQueue<std::uint32_t, 64> queue;
    constexpr std::uint32_t kItems = 20'000;
    std::array<std::uint32_t, kItems> payload{}; // plain: ordered only by the queue's release/acquire
    std::thread producer(
        [&queue, &payload]
        {
            for (std::uint32_t i = 0; i < kItems; ++i)
            {
                payload[i] = payloadOf(i);
                while (! queue.push(i))
                    std::this_thread::yield();
            }
        });
    std::uint32_t mismatches = 0;
    std::uint32_t received = 0;
    while (received < kItems)
    {
        std::uint32_t index = 0;
        if (! queue.pop(index))
        {
            std::this_thread::yield();
            continue;
        }
        if (index >= kItems || payload[index] != payloadOf(index))
            ++mismatches;
        ++received;
    }
    producer.join();
    CHECK(mismatches == 0);
    CHECK(received == kItems);
}

TEST_CASE("chaos.litmus: MpscQueue orders every producer's payload", "[chaos][litmus]")
{
    constexpr int kProducers = 3;
    constexpr int kPerProducer = 800;
    base::rt::MpscQueue<std::uint32_t, 256> queue;
    std::array<std::array<std::uint32_t, kPerProducer>, kProducers> slots{}; // each producer writes its own row
    std::array<std::thread, kProducers> producers;
    for (int p = 0; p < kProducers; ++p)
        producers[static_cast<std::size_t>(p)] = std::thread(
            [&queue, &slots, p]
            {
                for (int i = 0; i < kPerProducer; ++i)
                {
                    const auto slot = static_cast<std::size_t>(i);
                    slots[static_cast<std::size_t>(p)][slot] =
                        static_cast<std::uint32_t>(p) * 1'000'003u + static_cast<std::uint32_t>(i) * 7919u + 0xA5A5u;
                    const auto id = static_cast<std::uint32_t>(p * kPerProducer + i);
                    while (! queue.push(id))
                        std::this_thread::yield();
                }
            });

    std::array<bool, kProducers * kPerProducer> seen{};
    int duplicates = 0;
    int mismatches = 0;
    int received = 0;
    while (received < kProducers * kPerProducer)
    {
        std::uint32_t id = 0;
        if (! queue.pop(id))
        {
            std::this_thread::yield();
            continue;
        }
        ++received;
        if (id >= static_cast<std::uint32_t>(seen.size()))
        {
            ++mismatches;
            continue;
        }
        const auto index = static_cast<std::size_t>(id);
        if (seen[index])
            ++duplicates;
        else
            seen[index] = true;
        const int p = static_cast<int>(id) / kPerProducer;
        const int i = static_cast<int>(id) % kPerProducer;
        if (slots[static_cast<std::size_t>(p)][static_cast<std::size_t>(i)] !=
            static_cast<std::uint32_t>(p) * 1'000'003u + static_cast<std::uint32_t>(i) * 7919u + 0xA5A5u)
            ++mismatches;
    }
    for (auto& producer : producers)
        producer.join();
    CHECK(received == kProducers * kPerProducer);
    CHECK(duplicates == 0);
    CHECK(mismatches == 0);
}
