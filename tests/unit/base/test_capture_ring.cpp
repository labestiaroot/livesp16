// The capture ring (base/rt/CaptureHub.h; ported from v1 test_sampling_ring): one writer, readers by absolute frame
// index, wrap-around, "already overwritten" and "not written yet" refusals, the hub's reference count, and a
// concurrent writer / reader that never returns torn data as valid.
#include "base/rt/CaptureHub.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <thread>
#include <vector>

using base::capture::CaptureRing;

namespace
{
constexpr int kBlock = 64; // lint-ok: the engine block the writer uses
// Frame value of absolute index i (L) and its negative (R).
float valueOf(std::int64_t i) { return static_cast<float>(i % 1000003) * 1e-6f; }

void writeFrames(CaptureRing& r, std::int64_t from, int n)
{
    std::vector<float> l(static_cast<std::size_t>(n)), rr(static_cast<std::size_t>(n));
    for (int k = 0; k < n; ++k)
    {
        l[static_cast<std::size_t>(k)] = valueOf(from + k);
        rr[static_cast<std::size_t>(k)] = -valueOf(from + k);
    }
    r.write(l.data(), rr.data(), n);
}
} // namespace

TEST_CASE("capture.ring: frames read back by absolute index across the wrap", "[base][capture]")
{
    CaptureRing r;
    REQUIRE(r.allocate(20000));
    CHECK(r.capacity() == 20000);
    CHECK(r.head() == 0);
    std::int64_t h = 0;
    while (h < 50000)
    {
        writeFrames(r, h, kBlock);
        h += kBlock;
    }
    CHECK(r.head() == h);
    std::vector<float> l(1000), rr(1000);
    const std::int64_t from = h - 1000;
    REQUIRE(r.read(from, 1000, l.data(), rr.data()));
    for (int k = 0; k < 1000; ++k)
    {
        REQUIRE(l[static_cast<std::size_t>(k)] == valueOf(from + k));
        REQUIRE(rr[static_cast<std::size_t>(k)] == -valueOf(from + k));
    }
    // A window that crosses the physical end of the buffer (index 40000 = 2 × capacity).
    REQUIRE(r.read(39950, 100, l.data(), nullptr));
    for (int k = 0; k < 100; ++k)
        REQUIRE(l[static_cast<std::size_t>(k)] == valueOf(39950 + k));
}

TEST_CASE("capture.ring: refuses frames not written yet or overwritten (with the write guard)", "[base][capture]")
{
    CaptureRing r;
    REQUIRE(r.allocate(20000));
    for (std::int64_t h = 0; h < 30016; h += kBlock)
        writeFrames(r, h, kBlock);
    std::vector<float> buf(kBlock);
    CHECK_FALSE(r.read(r.head() - 32, kBlock, buf.data(), buf.data())); // half not written yet
    CHECK(r.read(r.head() - kBlock, kBlock, buf.data(), nullptr));
    CHECK(r.oldest() == r.head() + CaptureRing::kMaxWrite - r.capacity());
    CHECK_FALSE(r.read(r.oldest() - 1, kBlock, buf.data(), nullptr)); // inside the guard / overwritten
    CHECK(r.read(r.oldest(), kBlock, buf.data(), nullptr));
    CHECK_FALSE(r.read(0, kBlock, buf.data(), nullptr));
    CHECK(r.read(5, 0, nullptr, nullptr));
    CHECK_FALSE(r.read(-1, 1, buf.data(), nullptr));
    // A write longer than the guard is refused (it would break read()'s validation).
    const std::int64_t before = r.head();
    std::vector<float> big(CaptureRing::kMaxWrite + 1);
    r.write(big.data(), nullptr, CaptureRing::kMaxWrite + 1);
    CHECK(r.head() == before);
}

TEST_CASE("capture.ring: a mono write fills both sides; the hub's reference count deletes it once", "[base][capture]")
{
    auto* hub = new base::capture::CaptureHub();
    REQUIRE(hub->ring.allocate(10000));
    std::vector<float> x(kBlock);
    for (int i = 0; i < kBlock; ++i)
        x[static_cast<std::size_t>(i)] = static_cast<float>(i);
    hub->ring.write(x.data(), nullptr, kBlock);
    std::vector<float> l(kBlock), r(kBlock);
    REQUIRE(hub->ring.read(0, kBlock, l.data(), r.data()));
    CHECK(l.back() == 63.0f);
    CHECK(r.back() == 63.0f);
    hub->retain();
    base::capture::releaseCaptureHub(hub); // the engine's
    CHECK(hub->refs.load() == 1);
    hub->release(); // the creator's: deleted (ASan / LSan check the rest)
}

TEST_CASE("capture.ring: a concurrent reader never accepts a torn window", "[base][capture]")
{
    CaptureRing r;
    REQUIRE(r.allocate(8192 + CaptureRing::kMaxWrite));
    std::atomic<bool> stop {false};
    std::thread writer([&] {
        std::int64_t h = 0;
        while (! stop.load(std::memory_order_relaxed) && h < 4'000'000)
        {
            writeFrames(r, h, kBlock);
            h += kBlock;
        }
        stop = true;
    });
    std::vector<float> l(2048);
    std::uint64_t accepted = 0, refused = 0;
    std::int64_t torn = -1;
    while (! stop.load(std::memory_order_relaxed) && torn < 0)
    {
        const std::int64_t h = r.head();
        const std::int64_t from = h > 6000 ? h - 6000 : 0; // close to the oldest edge: the writer races the copy
        if (r.read(from, 2048, l.data(), nullptr))
        {
            ++accepted;
            for (int k = 0; k < 2048; ++k)
                if (l[static_cast<std::size_t>(k)] != valueOf(from + k))
                {
                    torn = from + k;
                    break;
                }
        }
        else
            ++refused;
    }
    stop = true;
    writer.join();
    CHECK(torn == -1);
    INFO("accepted " << accepted << " refused " << refused);
    CHECK(accepted > 0);
}
