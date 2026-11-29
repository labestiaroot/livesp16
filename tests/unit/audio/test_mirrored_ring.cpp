// audio/bridge/MirroredRing: contiguous windows across the wrap, the writer's room bounded by what the reader still
// needs, commit stamps and the burst statistics, and a two-thread run that sees every frame in order.
#include "audio/bridge/MirroredRing.h"
#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

using audio::bridge::MirroredRing;

TEST_CASE("ring: windows are contiguous across the wrap", "[audio][ring]")
{
    MirroredRing r;
    r.allocate(2, 100); // rounded up to 128
    REQUIRE(r.capacity() == 128);
    std::vector<float> a(50), b(50);
    std::uint64_t base = 0;
    float next = 0.0f;
    for (int round = 0; round < 10; ++round)
    {
        for (int i = 0; i < 50; ++i)
        {
            a[static_cast<std::size_t>(i)] = next + static_cast<float>(i);
            b[static_cast<std::size_t>(i)] = -(next + static_cast<float>(i));
        }
        REQUIRE(r.writable() >= 50);
        r.write(0, a.data(), 50);
        r.write(1, b.data(), 50);
        r.commit(50, 2000000 * (round + 1));
        next += 50.0f;
        // Read everything from base as one window.
        const auto w = r.written();
        const float* pa = r.at(0, base);
        const float* pb = r.at(1, base);
        for (std::uint64_t i = 0; i < w - base; ++i)
        {
            CHECK(pa[i] == static_cast<float>(base + i));
            CHECK(pb[i] == -static_cast<float>(base + i));
        }
        base = w - 10; // keep 10 frames of history
        r.release(base);
    }
    CHECK(r.lastCommitNs() == 20000000);
    CHECK(r.maxCommit() == 50);
    CHECK(r.commits() == 10);
    // Commits less than 1 ms apart are one burst (a device thread reading three periods at once).
    r.clearMaxCommit();
    for (int i = 0; i < 3; ++i)
    {
        r.release(r.written());
        r.write(0, a.data(), 20);
        r.write(1, b.data(), 20);
        r.commit(20, 50000000 + 1000 * i);
    }
    CHECK(r.maxCommit() == 60);
}

TEST_CASE("ring: the writer's room is what the reader released", "[audio][ring]")
{
    MirroredRing r;
    r.allocate(1, 64);
    std::vector<float> x(64, 1.0f);
    CHECK(r.writable() == 64);
    r.write(0, x.data(), 40);
    r.commit(40, 0);
    CHECK(r.writable() == 24);
    r.release(30);
    CHECK(r.writable() == 54);
    // A ramp writes g0 → g1, the last sample at g1; null source = silence.
    r.writeRamp(0, x.data(), 4, 0.0f, 1.0f);
    r.commit(4, 0);
    const float* p = r.at(0, 40);
    CHECK(p[0] == Catch::Approx(0.25f));
    CHECK(p[3] == Catch::Approx(1.0f));
    r.writeRamp(0, nullptr, 2, 1.0f, 1.0f);
    r.commit(2, 0);
    CHECK(r.at(0, 44)[0] == 0.0f);
}

TEST_CASE("ring: one writer and one reader thread see every frame in order", "[audio][ring][threads]")
{
    MirroredRing r;
    r.allocate(1, 256);
    constexpr int kTotal = 200000;
    std::atomic<bool> bad {false};
    std::thread writer([&] {
        base::rt::ScopedRealtimeThread rt;
        float chunk[37];
        int sent = 0;
        while (sent < kTotal)
        {
            const int n = std::min({37, kTotal - sent, r.writable()});
            if (n <= 0)
            {
                std::this_thread::yield();
                continue;
            }
            for (int i = 0; i < n; ++i)
                chunk[i] = static_cast<float>(sent + i);
            r.write(0, chunk, n);
            r.commit(n, 0);
            sent += n;
        }
    });
    {
        base::rt::ScopedRealtimeThread rt;
        std::uint64_t base = 0;
        while (base < kTotal)
        {
            const auto w = r.written();
            const float* p = r.at(0, base);
            for (std::uint64_t i = 0; i < w - base; ++i)
                if (p[i] != static_cast<float>(base + i))
                    bad = true;
            base = w;
            // The contract: release base minus the history at() keeps before it, so the unread frames never exceed
            // the contiguous window (capacity - kHistory).
            r.release(base - std::min<std::uint64_t>(base, MirroredRing::kHistory));
        }
    }
    writer.join();
    CHECK_FALSE(bad.load());
}

TEST_CASE("ring: the history before a position is readable at the wrap", "[audio][ring]")
{
    MirroredRing r;
    r.allocate(1, 64);
    std::vector<float> x(64);
    for (int i = 0; i < 64; ++i)
        x[static_cast<std::size_t>(i)] = static_cast<float>(i);
    r.write(0, x.data(), 64);
    r.commit(64, 0);
    r.release(64);
    r.write(0, x.data(), 3); // frames 64, 65, 66 = 0, 1, 2
    r.commit(3, 0);
    const float* p = r.at(0, 65); // frame 65 sits at ring index 1: its history wraps
    for (int k = -MirroredRing::kHistory + 1; k <= 1; ++k)
        CHECK(p[k] == static_cast<float>(65 + k < 64 ? 65 + k : 65 + k - 64)); // frame 65 + k
}

TEST_CASE("ring: skipped frames are counted with their stamp", "[audio][ring]")
{
    MirroredRing ring;
    ring.allocate(1, 64);
    const float x[16] = {};
    ring.write(0, x, 16);
    ring.commit(16, 1000);
    ring.skip(32, 5000000);
    std::int64_t stamp = 0;
    std::uint64_t skipped = 0;
    CHECK(ring.snapshot(stamp, &skipped) == 16);
    CHECK(stamp == 5000000);
    CHECK(skipped == 32);
    ring.reset();
    CHECK(ring.snapshot(stamp, &skipped) == 0);
    CHECK(skipped == 0);
}
