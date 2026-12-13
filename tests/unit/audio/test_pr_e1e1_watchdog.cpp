// PR-E1E-1 P1-1C: DeviceManager watchdog guardrails as compiled behaviour.
//
// The start-up watchdog reopens an interface whose thread runs no period, whose
// capture stays digital zero, or whose bridge never starts. PR-E1E-1 makes the
// stall timeout dynamic (max(5 s, 200 * periodNs), capped at 60 s) so large
// periods cannot trip it spuriously, gates the silent-capture arm on real
// inputs, and replaces the flat 4 s reconfiguration hold-off with exponential
// backoff capped at 64 s. These tests pin the two constexpr policies directly.
#include "audio/DeviceManager.h"

#include <catch_amalgamated.hpp>

#include <cstdint>

namespace
{
constexpr std::int64_t kS = 1'000'000'000LL;
} // namespace

static_assert(audio::DeviceManager::kHoldOffNs == 4 * kS);
static_assert(audio::DeviceManager::kMaxHoldOffNs == 64 * kS);
static_assert(audio::DeviceManager::kStallNs == 5 * kS);
static_assert(audio::DeviceManager::kMaxStallNs == 60 * kS);

TEST_CASE("devices: stallTimeoutNs floors at 5 s for small periods", "[audio][devices]")
{
    using audio::DeviceManager;
    CHECK(DeviceManager::stallTimeoutNs(44100.0, 256) == DeviceManager::kStallNs);
    CHECK(DeviceManager::stallTimeoutNs(48000.0, 128) == DeviceManager::kStallNs);
    CHECK(DeviceManager::stallTimeoutNs(192000.0, 64) == DeviceManager::kStallNs);
    // Degenerate formats fall back to the floor, never to 0 or a negative wait.
    CHECK(DeviceManager::stallTimeoutNs(0.0, 128) == DeviceManager::kStallNs);
    CHECK(DeviceManager::stallTimeoutNs(44100.0, 0) == DeviceManager::kStallNs);
    CHECK(DeviceManager::stallTimeoutNs(-48000.0, -64) == DeviceManager::kStallNs);
}

TEST_CASE("devices: stallTimeoutNs scales with 200 periods above the floor", "[audio][devices]")
{
    using audio::DeviceManager;
    // 2048 frames at 44.1 kHz: ~46.4 ms per period, 200 periods ~9.3 s.
    const std::int64_t scaled = DeviceManager::stallTimeoutNs(44100.0, 2048);
    CHECK(scaled > DeviceManager::kStallNs);
    CHECK(scaled >= 9 * kS);
    CHECK(scaled <= 10 * kS);
    CHECK(scaled < DeviceManager::kMaxStallNs);
    // Monotonic in the period: a larger period never shortens the watchdog.
    CHECK(DeviceManager::stallTimeoutNs(44100.0, 2048) >= DeviceManager::stallTimeoutNs(44100.0, 256));
    CHECK(DeviceManager::stallTimeoutNs(48000.0, 1024) >= DeviceManager::stallTimeoutNs(48000.0, 128));
}

TEST_CASE("devices: stallTimeoutNs caps at 60 s for very large periods", "[audio][devices]")
{
    using audio::DeviceManager;
    CHECK(DeviceManager::stallTimeoutNs(44100.0, 32768) == DeviceManager::kMaxStallNs);
    CHECK(DeviceManager::stallTimeoutNs(8000.0, 48000) == DeviceManager::kMaxStallNs);
}

TEST_CASE("devices: holdOffNsFor backs off exponentially to the 64 s cap", "[audio][devices]")
{
    using audio::DeviceManager;
    CHECK(DeviceManager::holdOffNsFor(0) == 4 * kS);
    CHECK(DeviceManager::holdOffNsFor(1) == 4 * kS);
    CHECK(DeviceManager::holdOffNsFor(2) == 8 * kS);
    CHECK(DeviceManager::holdOffNsFor(3) == 16 * kS);
    CHECK(DeviceManager::holdOffNsFor(4) == 32 * kS);
    CHECK(DeviceManager::holdOffNsFor(5) == 64 * kS);
    CHECK(DeviceManager::holdOffNsFor(6) == DeviceManager::kMaxHoldOffNs);
    CHECK(DeviceManager::holdOffNsFor(100) == DeviceManager::kMaxHoldOffNs);
    // A non-positive count is the base hold-off, never a zero or negative wait.
    CHECK(DeviceManager::holdOffNsFor(-3) == 4 * kS);
    CHECK(DeviceManager::kMaxHoldOffNs == 16 * DeviceManager::kHoldOffNs);
}
