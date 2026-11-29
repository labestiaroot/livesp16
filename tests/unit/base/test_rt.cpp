#include "base/rt/MpscQueue.h"
#include "base/rt/ObjectSwap.h"
#include "base/rt/RealtimeContract.h"
#include "base/rt/SeqLock.h"
#include "base/rt/SequenceSignal.h"
#include "base/rt/SpscQueue.h"
#include "base/rt/TripleBuffer.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <thread>
#include <vector>

using namespace base::rt;

TEST_CASE("SpscQueue: FIFO order across threads, bounded")
{
    SpscQueue<std::uint32_t, 64> q;
    constexpr std::uint32_t kCount = 200'000;
    std::thread producer([&] {
        for (std::uint32_t i = 0; i < kCount;)
            if (q.push(i))
                ++i;
    });
    std::uint32_t next = 0, v = 0;
    while (next < kCount)
        if (q.pop(v))
        {
            REQUIRE(v == next);
            ++next;
        }
    producer.join();
    REQUIRE_FALSE(q.pop(v));
}

TEST_CASE("SpscQueue: full queue refuses")
{
    SpscQueue<int, 4> q;
    for (int i = 0; i < 4; ++i)
        REQUIRE(q.push(i));
    REQUIRE_FALSE(q.push(9));
    REQUIRE(q.sizeApprox() == 4);
}

TEST_CASE("MpscQueue: every item from every producer arrives once")
{
    MpscQueue<std::uint32_t, 256> q;
    constexpr int kProducers = 4;
    constexpr std::uint32_t kEach = 50'000;
    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p)
        producers.emplace_back([&, p] {
            for (std::uint32_t i = 0; i < kEach;)
                if (q.push(static_cast<std::uint32_t>(p) << 24 | i))
                    ++i;
        });
    std::vector<std::uint32_t> nextOf(kProducers, 0);
    std::uint32_t received = 0, v = 0;
    while (received < kProducers * kEach)
        if (q.pop(v))
        {
            const auto p = v >> 24;
            REQUIRE((v & 0xFFFFFF) == nextOf[p]); // per-producer order is kept
            ++nextOf[p];
            ++received;
        }
    for (auto& t : producers)
        t.join();
}

TEST_CASE("TripleBuffer: reader sees a complete, newest snapshot")
{
    struct Snap
    {
        std::uint64_t a = 0, b = 0;
    };
    TripleBuffer<Snap> tb;
    std::atomic<bool> done {false};
    std::thread writer([&] {
        for (std::uint64_t i = 1; i <= 100'000; ++i)
        {
            Snap& s = tb.write();
            s.a = i;
            s.b = i * 3;
            tb.publish();
        }
        done = true;
    });
    std::uint64_t last = 0;
    while (! done || tb.fresh())
    {
        const Snap& s = tb.read();
        REQUIRE(s.b == s.a * 3);
        REQUIRE(s.a >= last);
        last = s.a;
    }
    writer.join();
    REQUIRE(tb.read().a == 100'000);
}

namespace
{
struct Counted
{
    static inline std::atomic<int> alive {0};
    int value;
    explicit Counted(int v) : value(v) { ++alive; }
    ~Counted() { --alive; }
};
} // namespace

TEST_CASE("ObjectSwap: takes the newest offer, frees retired objects after the grace period")
{
    Counted::alive = 0;
    {
        ObjectSwap<Counted> swap(std::make_unique<Counted>(1));
        REQUIRE(swap.current()->value == 1);
        swap.offer(std::make_unique<Counted>(2));
        swap.offer(std::make_unique<Counted>(3)); // replaces 2 before the audio thread saw it
        REQUIRE(Counted::alive == 2);
        REQUIRE(swap.update(10)->value == 3);
        REQUIRE(swap.generation() == 1);
        REQUIRE(swap.collect(11) == 0); // 1 retired at block 10: still within the grace period
        REQUIRE(Counted::alive == 2);
        REQUIRE(swap.collect(12) == 1);
        REQUIRE(Counted::alive == 1);
        REQUIRE(swap.update(13)->value == 3); // nothing offered: unchanged
    }
    REQUIRE(Counted::alive == 0);
}

TEST_CASE("SeqLock: readers never see a torn value")
{
    struct Anchor
    {
        std::int64_t frame, ns, check;
    };
    SeqLock<Anchor> lock(Anchor {0, 0, 0});
    std::atomic<bool> done {false};
    std::thread writer([&] {
        for (std::int64_t i = 1; i < 200'000; ++i)
            lock.store({i, i * 7, i * 7 - i});
        done = true;
    });
    while (! done)
    {
        const Anchor a = lock.load();
        REQUIRE(a.ns == a.frame * 7);
        REQUIRE(a.check == a.ns - a.frame);
    }
    writer.join();
}

TEST_CASE("SequenceSignal: ping-pong between two threads with spin then sleep")
{
    SequenceSignal posted, done;
    constexpr std::uint32_t kRounds = 5'000;
    std::atomic<int> helperFailures {0}; // Catch2 assertions are not thread-safe: count on the helper, check here
    std::thread helper([&] {
        for (std::uint32_t r = 1; r <= kRounds; ++r)
        {
            if (! posted.waitFor(r, r % 2 == 0 ? 0 : 20'000))
                ++helperFailures;
            done.advance();
        }
    });
    for (std::uint32_t r = 1; r <= kRounds; ++r)
    {
        posted.advance();
        REQUIRE(done.waitFor(r, r % 3 == 0 ? 0 : 20'000));
    }
    helper.join();
    REQUIRE(helperFailures == 0);
    REQUIRE(done.value() == kRounds);
}

TEST_CASE("SequenceSignal: timeout")
{
    SequenceSignal s;
    REQUIRE_FALSE(s.waitFor(1, 0, 2'000'000));
    s.advance();
    REQUIRE(s.waitFor(1, 0, 0));
}

TEST_CASE("Realtime contract: allocations on a marked thread are seen")
{
    if (! APP_RT_CHECKS)
        SKIP("built without APP_RT_CHECKS");
    setAbortOnViolation(false);
    const auto before = violationCount();
    {
        ScopedRealtimeThread rt;
        auto* p = new int(3); // a deliberate violation
        delete p;
    }
    REQUIRE(violationCount() >= before + 2);
    {
        ScopedRealtimeThread rt;
        ScopedAllowAllocation allow;
        auto* p = new int(4);
        delete p;
    }
    REQUIRE(violationCount() >= before + 2);
    setAbortOnViolation(true);
}
