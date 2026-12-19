// PR-C4 pass 2: the PRO DJ LINK beat time's latency compensation (bounded, never after arrival, never negative).
#include "base/threads/ThreadMap.h"
#include "sync/ProDjLink.h"

#include <catch_amalgamated.hpp>

#include <cstdint>

using engine::midi_rt::BeatGrid;
using pdjl::Packet;
using pdjl::PacketKind;
using pdjl::ProDjLinkFollower;

namespace
{
constexpr std::int64_t kMs = 1'000'000;

Packet beat(int device = 1, unsigned bpm100 = 12000, int inBar = 1)
{
    Packet p;
    p.kind = PacketKind::Beat;
    p.device = device;
    p.bpm100 = static_cast<std::uint16_t>(bpm100);
    p.pitch = pdjl::kPitchNormal;
    p.beatInBar = inBar;
    return p;
}

Packet cdjStatus(int device = 1, unsigned bpm100 = 12000)
{
    Packet p;
    p.kind = PacketKind::CdjStatus;
    p.device = device;
    p.flags = pdjl::flags::kMaster | pdjl::flags::kPlaying;
    p.bpm100 = static_cast<std::uint16_t>(bpm100);
    p.pitch = pdjl::kPitchNormal;
    return p;
}
} // namespace

TEST_CASE("pr_c4.pdjl: latency is clamped to [0, kMaxLatencyNs] and to one beat period", "[pr_c4]")
{
    ProDjLinkFollower f;
    f.setMaster(pdjl::MasterChoice::Player1);
    const std::int64_t t = 10'000 * kMs;

    // 120 BPM: one beat is 500 ms. A negative setting is 0: the beat is never after its arrival.
    f.setLatencyNs(-50 * kMs);
    REQUIRE(f.onPacket(beat(), t));
    CHECK(f.grid().beatNs == t);

    f.setLatencyNs(200 * kMs);
    REQUIRE(f.onPacket(beat(), t + 500 * kMs));
    CHECK(f.grid().beatNs == t + 300 * kMs);

    // Beyond kMaxLatencyNs: clamped to 1 s... and the compensation itself to the beat period (500 ms here).
    f.setLatencyNs(ProDjLinkFollower::kMaxLatencyNs + 250 * kMs);
    REQUIRE(f.onPacket(beat(), t + 1000 * kMs));
    CHECK(f.grid().beatNs == t + 500 * kMs);

    // A slow beat (2 s period) separates the two bounds: only 1 s is compensated, not a whole period.
    f.setLatencyNs(5 * ProDjLinkFollower::kMaxLatencyNs);
    REQUIRE(f.onPacket(beat(1, 3000), t + 4000 * kMs)); // 30 BPM
    CHECK(f.grid().beatNs == t + 3000 * kMs);

    // A bogus early arrival: at < latency must not underflow to a negative monotonic time.
    f.setLatencyNs(ProDjLinkFollower::kMaxLatencyNs);
    REQUIRE(f.onPacket(beat(), 100 * kMs));
    CHECK(f.grid().beatNs == 0);

    // A fast tempo shortens the period cap: 240 BPM → 250 ms.
    REQUIRE(f.onPacket(beat(1, 24000), t + 2000 * kMs));
    CHECK(f.grid().beatNs == t + 1750 * kMs);
}

TEST_CASE("pr_c4.pdjl: BPM SYNC from status alone uses the same bounded compensation", "[pr_c4]")
{
    ProDjLinkFollower f;
    f.setMaster(pdjl::MasterChoice::Player1);
    f.setMode(BeatGrid::Bpm);
    f.setLatencyNs(100 * kMs);
    const std::int64_t t = 5'000 * kMs;
    REQUIRE(f.onPacket(cdjStatus(), t));
    CHECK(f.grid().valid);
    CHECK(f.grid().mode == BeatGrid::Bpm);
    CHECK(f.grid().beatNs == t - 100 * kMs);
    CHECK(f.grid().beatNs <= t);
}

TEST_CASE("pr_c4.pdjl: the listener exports its burst truncations", "[pr_c4]")
{
    engine::midi_rt::MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    pdjl::ProDjLinkListener l(hub, map);
    CHECK(l.burstTruncations() == 0); // no packets yet, no truncation
}
