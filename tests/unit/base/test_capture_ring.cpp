// The capture ring (base/rt/CaptureHub.h; ported from v1 test_sampling_ring): one writer, readers by absolute frame
// index, wrap-around, "already overwritten" and "not written yet" refusals, the hub's reference count, and a
// concurrent writer / reader that never returns torn data as valid.
#include "base/rt/CaptureHub.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <bit>
#include <cstdint>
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

namespace
{
std::uint32_t patternBits(std::int64_t idx, bool right) noexcept
{
    switch (idx % 6)
    {
        case 0: return right ? 0x00000000u : 0x80000000u; // -0.0f on L, +0.0f on R
        case 1: return right ? 0x80000001u : 0x00000001u; // smallest subnormals (+/-)
        case 2: return right ? 0x80400001u : 0x007FFFFFu; // max / mid subnormals
        case 3: return right ? 0x80000000u : 0x80000000u; // -0.0f on both channels
        default:
        {
            const float v = valueOf(idx) * (right ? -1.0f : 1.0f);
            return std::bit_cast<std::uint32_t>(v);
        }
    }
}

void writePatternFrames(CaptureRing& r, std::int64_t from, int n)
{
    std::vector<float> l(static_cast<std::size_t>(n)), rr(static_cast<std::size_t>(n));
    for (int k = 0; k < n; ++k)
    {
        l[static_cast<std::size_t>(k)] = std::bit_cast<float>(patternBits(from + k, false));
        rr[static_cast<std::size_t>(k)] = std::bit_cast<float>(patternBits(from + k, true));
    }
    r.write(l.data(), rr.data(), n);
}
} // namespace

TEST_CASE("capture.ring: preserves -0.0f sign bit and subnormals bit-exact across wraparound", "[base][capture]")
{
    CaptureRing r;
    REQUIRE(r.allocate(2 * CaptureRing::kMaxWrite));
    const std::int64_t cap = r.capacity();
    REQUIRE(cap == 2 * CaptureRing::kMaxWrite);

    const std::int64_t wrap2 = 2 * cap + 128;
    std::int64_t h = 0;
    for (; h < wrap2; h += kBlock)
        writePatternFrames(r, h, kBlock);
    REQUIRE(r.head() == wrap2);

    std::vector<float> l(100), rr(100);
    const auto verifyWindow = [&](std::int64_t from) {
        REQUIRE(r.read(from, 100, l.data(), rr.data()));
        for (int k = 0; k < 100; ++k)
        {
            const auto lBits = std::bit_cast<std::uint32_t>(l[static_cast<std::size_t>(k)]);
            const auto rBits = std::bit_cast<std::uint32_t>(rr[static_cast<std::size_t>(k)]);
            REQUIRE(lBits == patternBits(from + k, false));
            REQUIRE(rBits == patternBits(from + k, true));
        }
    };

    verifyWindow(2 * cap - 50);

    const std::int64_t wrap3 = 3 * cap + 128;
    for (; h < wrap3; h += kBlock)
        writePatternFrames(r, h, kBlock);
    REQUIRE(r.head() == wrap3);

    verifyWindow(3 * cap - 50);

    // Tight boundaries: exact head edge vs 1 past head, exact oldest edge vs 1 inside guard.
    CHECK(r.read(r.head() - 100, 100, l.data(), rr.data()));
    CHECK_FALSE(r.read(r.head() - 100, 101, l.data(), rr.data()));
    CHECK(r.read(r.oldest(), 100, l.data(), rr.data()));
    CHECK_FALSE(r.read(r.oldest() - 1, 100, l.data(), rr.data()));
}

TEST_CASE("capture.ring: concurrent tight-boundary wraparound preserves bit-exact samples and rejects torn overwrites",
          "[base][capture]")
{
    CaptureRing r;
    REQUIRE(r.allocate(8192 + CaptureRing::kMaxWrite));
    std::atomic<bool> started {false};
    std::atomic<bool> stop {false};
    std::thread writer([&] {
        std::int64_t h = 0;
        while (! stop.load(std::memory_order_relaxed) && h < 500'000)
        {
            writePatternFrames(r, h, kBlock);
            h += kBlock;
            if (h >= 8192)
                started.store(true, std::memory_order_release);
        }
        stop.store(true, std::memory_order_release);
    });

    while (! started.load(std::memory_order_acquire) && ! stop.load(std::memory_order_acquire))
        std::this_thread::yield();

    std::vector<float> l(2048), rr(2048);
    std::uint64_t accepted = 0, refused = 0;
    std::int64_t torn = -1;
    std::uint64_t iter = 0;
    while (! stop.load(std::memory_order_acquire) && torn < 0)
    {
        const std::int64_t h = r.head();
        // Alternate between tight oldest-edge reads (races writer overwrite) and safe tail window.
        const std::int64_t guardOffset = (iter++ & 1u) == 0 ? (r.capacity() - CaptureRing::kMaxWrite) : 6000;
        const std::int64_t from = h > guardOffset ? h - guardOffset : 0;
        if (r.read(from, 2048, l.data(), rr.data()))
        {
            ++accepted;
            for (int k = 0; k < 2048; ++k)
            {
                const auto lBits = std::bit_cast<std::uint32_t>(l[static_cast<std::size_t>(k)]);
                const auto rBits = std::bit_cast<std::uint32_t>(rr[static_cast<std::size_t>(k)]);
                if (lBits != patternBits(from + k, false) || rBits != patternBits(from + k, true))
                {
                    torn = from + k;
                    break;
                }
            }
        }
        else
            ++refused;
    }
    stop.store(true, std::memory_order_release);
    writer.join();
    CHECK(torn == -1);
    INFO("accepted " << accepted << " refused " << refused);
    CHECK(accepted > 0);
}
