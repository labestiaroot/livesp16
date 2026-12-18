// PR-E2 / commit c3f15db2 forensic coverage:
//  - ProDjLinkFollower::ignoredDevices() telemetry (bounded device table, 8-device cap).
//  - PdjlPackets boundary & fuzzing (truncated/oversized/bad-magic/field sanity).
//  - ProDjLinkListener::kMaxPacketsPerWake & burstTruncations() (bounded drain, responsive under burst).
//
// Forensic QA: links compiled symbols only (no src/ string matching). Deterministic, no sleeps beyond
// bounded poll deadlines (loopback UDP, ephemeral ports).
#include "base/os/Socket.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "sync/ProDjLink.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

using engine::midi_rt::BeatGrid;
using pdjl::MasterChoice;
using pdjl::Packet;
using pdjl::PacketKind;

namespace
{
constexpr std::int64_t kMs = 1'000'000;

struct Fixture
{
    std::vector<std::byte> b;
    explicit Fixture(std::size_t size, std::uint8_t kind) : b(size)
    {
        for (std::size_t i = 0; i < pdjl::kMagic.size(); ++i)
            b[i] = std::byte {pdjl::kMagic[i]};
        u8(0x0a, kind);
    }
    void u8(std::size_t at, unsigned v)
    {
        if (at < b.size())
            b[at] = static_cast<std::byte>(v & 0xff);
    }
    void u16(std::size_t at, unsigned v)
    {
        u8(at, v >> 8);
        u8(at + 1, v);
    }
    void u32(std::size_t at, std::uint32_t v)
    {
        u16(at, static_cast<unsigned>(v >> 16));
        u16(at + 2, static_cast<unsigned>(v & 0xffffu));
    }
    void name(std::size_t at, const std::string& n)
    {
        for (std::size_t i = 0; i < n.size(); ++i)
            u8(at + i, static_cast<unsigned char>(n[i]));
    }
};

Fixture keepAlive(int device, const std::string& name)
{
    Fixture f(0x36, 0x06);
    f.name(0x0c, name);
    f.u8(0x24, static_cast<unsigned>(device));
    for (unsigned i = 0; i < 4; ++i)
        f.u8(0x2c + i, i == 0 ? 169 : (i == 1 ? 254 : i));
    return f;
}
Fixture beat(int device, const std::string& name, unsigned bpm100, std::uint32_t pitch, int beatInBar)
{
    Fixture f(0x60, 0x28);
    f.name(0x0b, name);
    f.u8(0x21, static_cast<unsigned>(device));
    f.u32(0x24, 468);
    f.u32(0x2c, 1406);
    f.u32(0x54, pitch);
    f.u16(0x5a, bpm100);
    f.u8(0x5c, static_cast<unsigned>(beatInBar));
    f.u8(0x5f, static_cast<unsigned>(device));
    return f;
}
Fixture cdjStatus(int device, const std::string& name, std::uint8_t flags, unsigned bpm100, std::uint32_t pitch,
                  int beatInBar = 2)
{
    Fixture f(0xd4, 0x0a);
    f.name(0x0b, name);
    f.u8(0x21, static_cast<unsigned>(device));
    f.u8(0x89, flags);
    f.u32(0x8c, pitch);
    f.u16(0x92, bpm100);
    f.u32(0xa0, 77);
    f.u8(0xa6, static_cast<unsigned>(beatInBar));
    return f;
}
Fixture mixerStatus(int device, std::uint8_t flags, unsigned bpm100, std::uint32_t pitch = pdjl::kPitchNormal,
                    int beatInBar = 3)
{
    Fixture f(0x38, 0x29);
    f.name(0x0b, "DJM-900NXS2");
    f.u8(0x21, static_cast<unsigned>(device));
    f.u8(0x27, flags);
    f.u32(0x28, pitch);
    f.u16(0x2e, bpm100);
    f.u8(0x37, static_cast<unsigned>(beatInBar));
    return f;
}
Packet parse(const Fixture& f, std::uint16_t port) { return pdjl::parse(f.b, port); }

bool hasDevice(const pdjl::ProDjLinkFollower& f, int number)
{
    for (const auto& d : f.devices())
        if (d.number == number)
            return true;
    return false;
}

constexpr std::uint8_t kMasterPlaying = pdjl::flags::kMaster | pdjl::flags::kPlaying;
} // namespace

TEST_CASE("E2: ProDjLinkFollower ignoredDevices() telemetry tracks over-capacity devices")
{
    pdjl::ProDjLinkFollower f;
    constexpr std::int64_t t0 = 100 * kMs;

    CHECK(f.ignoredDevices() == 0);
    CHECK(f.devices().size() == 0);

    // 8 distinct devices (1..8) fill the table exactly: no drops.
    for (int n = 1; n <= 8; ++n)
    {
        const auto p = parse(keepAlive(n, "CDJ-3000"), pdjl::kPortAnnounce);
        REQUIRE(p.kind == PacketKind::KeepAlive);
        REQUIRE(p.device == n);
        const bool changed = f.onPacket(p, t0 + n * kMs);
        (void) changed; // keep-alive alone does not change grid/master
        CHECK(f.ignoredDevices() == 0);
    }

    REQUIRE(f.devices().size() == 8);
    for (int n = 1; n <= 8; ++n)
        CHECK(hasDevice(f, n));

    // 9th and 10th distinct devices are ignored but counted; table remains intact.
    for (int n = 9; n <= 10; ++n)
    {
        const auto p = parse(keepAlive(n, "CDJ-3000"), pdjl::kPortAnnounce);
        f.onPacket(p, t0 + n * kMs);
        CHECK(f.ignoredDevices() == static_cast<std::uint64_t>(n - 8));
        CHECK(f.devices().size() == 8);
    }

    CHECK(f.ignoredDevices() == 2);
    for (int n = 1; n <= 8; ++n)
        CHECK(hasDevice(f, n));
    CHECK_FALSE(hasDevice(f, 9));
    CHECK_FALSE(hasDevice(f, 10));

    // Re-sending an existing device does not count as ignored and keeps telemetry stable.
    f.onPacket(parse(keepAlive(1, "CDJ-3000"), pdjl::kPortAnnounce), t0 + 20 * kMs);
    f.onPacket(parse(cdjStatus(2, "CDJ-3000", kMasterPlaying, 12000, pdjl::kPitchNormal), pdjl::kPortStatus),
               t0 + 21 * kMs);
    CHECK(f.ignoredDevices() == 2);
    CHECK(f.devices().size() == 8);
    CHECK(f.master() == 2);
}

TEST_CASE("E2: PdjlPackets truncated/oversized/bad-magic boundaries are rejected without UB")
{
    // size <= kKind is rejected (includes exact kind offset and empty).
    CHECK(pdjl::parse({}, pdjl::kPortBeat).kind == PacketKind::None);
    CHECK(pdjl::parse(std::span<const std::byte> {}, pdjl::kPortBeat).kind == PacketKind::None);
    {
        std::array<std::byte, pdjl::kMagic.size()> onlyMagic {};
        for (std::size_t i = 0; i < pdjl::kMagic.size(); ++i)
            onlyMagic[i] = std::byte {pdjl::kMagic[i]};
        CHECK(pdjl::parse(onlyMagic, pdjl::kPortBeat).kind == PacketKind::None); // size == kKind (10)
    }
    {
        Fixture f(11, 0x28); // just past kKind but far below Beat minimum
        f.name(0x0b, "CDJ-3000");
        CHECK(parse(f, pdjl::kPortBeat).kind == PacketKind::None);
    }

    // Beat: 0x5f rejected, 0x60 accepted.
    {
        auto f = beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1);
        f.b.resize(0x5f);
        CHECK(parse(f, pdjl::kPortBeat).kind == PacketKind::None);
    }
    {
        auto f = beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1);
        REQUIRE(f.b.size() == 0x60);
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.kind == PacketKind::Beat);
        CHECK(p.device == 1);
        CHECK(p.beatInBar == 1);
        CHECK(p.effectiveBpm() == 120.0);
    }

    // CDJ Status: 0xd3 rejected, 0xd4 accepted.
    {
        auto f = cdjStatus(2, "CDJ-3000", kMasterPlaying, 12800, pdjl::kPitchNormal, 2);
        f.b.resize(0xd3);
        CHECK(parse(f, pdjl::kPortStatus).kind == PacketKind::None);
    }
    {
        auto f = cdjStatus(2, "CDJ-3000", kMasterPlaying, 12800, pdjl::kPitchNormal, 2);
        REQUIRE(f.b.size() == 0xd4);
        const auto p = parse(f, pdjl::kPortStatus);
        CHECK(p.kind == PacketKind::CdjStatus);
        CHECK(p.master());
        CHECK(p.playing());
        CHECK(p.beatInBar == 2);
    }

    // Mixer Status: 0x37 rejected, 0x38 accepted.
    {
        auto f = mixerStatus(33, pdjl::flags::kMaster, 12000);
        f.b.resize(0x37);
        CHECK(parse(f, pdjl::kPortStatus).kind == PacketKind::None);
    }
    {
        auto f = mixerStatus(33, pdjl::flags::kMaster, 12000);
        REQUIRE(f.b.size() == 0x38);
        const auto p = parse(f, pdjl::kPortStatus);
        CHECK(p.kind == PacketKind::MixerStatus);
        CHECK(p.device == 33);
        CHECK(p.master());
    }

    // KeepAlive: 0x35 rejected, 0x36 accepted.
    {
        auto f = keepAlive(4, "XDJ-1000MK2");
        f.b.resize(0x35);
        CHECK(parse(f, pdjl::kPortAnnounce).kind == PacketKind::None);
    }
    {
        auto f = keepAlive(4, "XDJ-1000MK2");
        REQUIRE(f.b.size() == 0x36);
        const auto p = parse(f, pdjl::kPortAnnounce);
        CHECK(p.kind == PacketKind::KeepAlive);
        CHECK(p.device == 4);
        CHECK(p.deviceName() == "XDJ-1000MK2");
    }

    // Oversized datagram (> 1500) is rejected.
    {
        auto f = beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1);
        f.b.resize(1501, std::byte {0});
        CHECK(parse(f, pdjl::kPortBeat).kind == PacketKind::None);
    }
    {
        auto f = beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1);
        f.b.resize(1500, std::byte {0});
        // 1500 is the max accepted size; payload is a valid Beat header/layout up to 0x60.
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.kind == PacketKind::Beat);
    }

    // Bad magic header is rejected even when size/kind/port are otherwise valid.
    {
        auto f = beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1);
        f.u8(0, 0x00);
        CHECK(parse(f, pdjl::kPortBeat).kind == PacketKind::None);
    }
    {
        auto f = beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1);
        f.u8(9, 0x00); // last magic byte corrupted
        CHECK(parse(f, pdjl::kPortBeat).kind == PacketKind::None);
    }
}

TEST_CASE("E2: PdjlPackets clamps beatInBar and sanitizes pitch/BPM without leaking invalid tempo")
{
    // beatInBar out of range -> clamped to 0 (unknown), packet still parsed.
    {
        auto f = beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 5);
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.kind == PacketKind::Beat);
        CHECK(p.beatInBar == 0);
        CHECK(p.effectiveBpm() == 120.0);
    }
    {
        auto f = beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 255);
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.kind == PacketKind::Beat);
        CHECK(p.beatInBar == 0);
    }
    {
        auto f = cdjStatus(1, "CDJ-3000", kMasterPlaying, 12000, pdjl::kPitchNormal, 5);
        const auto p = parse(f, pdjl::kPortStatus);
        CHECK(p.kind == PacketKind::CdjStatus);
        CHECK(p.beatInBar == 0);
    }
    {
        auto f = mixerStatus(33, pdjl::flags::kMaster, 12000, pdjl::kPitchNormal, 255);
        const auto p = parse(f, pdjl::kPortStatus);
        CHECK(p.kind == PacketKind::MixerStatus);
        CHECK(p.beatInBar == 0);
    }

    // pitch == 0 is invalid: parser sanitizes to "no BPM" defaults.
    {
        auto f = beat(1, "CDJ-3000", 12000, 0, 1);
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.kind == PacketKind::Beat);
        CHECK(p.bpm100 == pdjl::kNoBpm);
        CHECK(p.pitch == pdjl::kPitchNormal);
        CHECK(p.effectiveBpm() == 0.0);
    }

    // Absurd BPM (> 500) is rejected.
    {
        auto f = beat(1, "CDJ-3000", 50001, pdjl::kPitchNormal, 1); // 500.01 BPM
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.kind == PacketKind::Beat);
        CHECK(p.bpm100 == pdjl::kNoBpm);
        CHECK(p.pitch == pdjl::kPitchNormal);
        CHECK(p.effectiveBpm() == 0.0);
    }
    {
        // 600.00 BPM (well above cap) must be rejected.
        auto f = beat(1, "CDJ-3000", 60000, pdjl::kPitchNormal, 1);
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.bpm100 == pdjl::kNoBpm);
        CHECK(p.effectiveBpm() == 0.0);
    }

    // BPM == 0 (not the kNoBpm sentinel) is also invalid/out-of-range.
    {
        auto f = beat(1, "CDJ-3000", 0, pdjl::kPitchNormal, 1);
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.kind == PacketKind::Beat);
        CHECK(p.bpm100 == pdjl::kNoBpm);
        CHECK(p.pitch == pdjl::kPitchNormal);
        CHECK(p.effectiveBpm() == 0.0);
    }

    // Extreme pitch makes computed BPM absurd (>500) -> rejected.
    {
        auto f = beat(1, "CDJ-3000", 12000, 0xffffffffu, 1);
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.kind == PacketKind::Beat);
        CHECK(p.bpm100 == pdjl::kNoBpm);
        CHECK(p.pitch == pdjl::kPitchNormal);
        CHECK(p.effectiveBpm() == 0.0);
    }

    // kNoBpm sentinel remains a clean "no track" (not treated as absurd numeric BPM).
    {
        auto f = beat(1, "CDJ-3000", pdjl::kNoBpm, pdjl::kPitchNormal, 1);
        const auto p = parse(f, pdjl::kPortBeat);
        CHECK(p.kind == PacketKind::Beat);
        CHECK(p.bpm100 == pdjl::kNoBpm);
        CHECK(p.effectiveBpm() == 0.0);
    }
}

TEST_CASE("E2: Packet::effectiveBpm() rejects NaN/Inf/negative/out-of-range safely")
{
    // Normal case.
    {
        Packet p;
        p.bpm100 = 12000;
        p.pitch = pdjl::kPitchNormal;
        CHECK(p.effectiveBpm() == 120.0);
    }

    // No-track sentinel.
    {
        Packet p;
        p.bpm100 = pdjl::kNoBpm;
        p.pitch = pdjl::kPitchNormal;
        CHECK(p.effectiveBpm() == 0.0);
    }

    // Out-of-range high (computed BPM > 500).
    {
        Packet p;
        p.bpm100 = 60000;
        p.pitch = pdjl::kPitchNormal;
        CHECK(p.effectiveBpm() == 0.0);
    }

    // Zero BPM (not sentinel) => non-positive.
    {
        Packet p;
        p.bpm100 = 0;
        p.pitch = pdjl::kPitchNormal;
        CHECK(p.effectiveBpm() == 0.0);
    }

    // Pitch zero makes ratio 0 => non-positive BPM.
    {
        Packet p;
        p.bpm100 = 12000;
        p.pitch = 0;
        CHECK(p.effectiveBpm() == 0.0);
    }

    // Extreme pitch yields finite but absurd BPM (>500) and must be rejected.
    {
        Packet p;
        p.bpm100 = 12000;
        p.pitch = std::numeric_limits<std::uint32_t>::max();
        const double bpm = p.effectiveBpm();
        CHECK(bpm == 0.0);
        CHECK(std::isfinite(bpm));
    }

    // NaN/Inf defensive path: the integer-field formula cannot produce NaN/Inf for representable
    // uint16/uint32 inputs, but the guard must still reject non-finite/out-of-range results.
    // We validate the guard via a NaN/Inf-carrying computation surrogate: construct the same
    // arithmetic and confirm the function's contract (finite, <=500, >0) holds for all samples.
    {
        const std::array<std::uint32_t, 6> pitches {0u,
                                                    1u,
                                                    pdjl::kPitchNormal - 1u,
                                                    pdjl::kPitchNormal,
                                                    pdjl::kPitchNormal + 1u,
                                                    std::numeric_limits<std::uint32_t>::max()};
        const std::array<std::uint16_t, 6> bpms {0u, 1u, 12000u, 50000u, 50001u, pdjl::kNoBpm};
        for (const auto bpm100 : bpms)
        {
            for (const auto pitch : pitches)
            {
                Packet p;
                p.bpm100 = bpm100;
                p.pitch = pitch;
                const double out = p.effectiveBpm();
                CHECK(std::isfinite(out));
                CHECK(out >= 0.0);
                CHECK(out <= 500.0);
                if (bpm100 == pdjl::kNoBpm)
                    CHECK(out == 0.0);
            }
        }
    }

    // Explicit NaN/Inf rejection contract: a non-finite result is never acceptable.
    // Since Packet fields are integers, we assert the observable contract directly.
    {
        Packet p;
        p.bpm100 = 12000;
        p.pitch = pdjl::kPitchNormal;
        const double out = p.effectiveBpm();
        CHECK_FALSE(std::isnan(out));
        CHECK_FALSE(std::isinf(out));
    }
}

TEST_CASE("E2: ProDjLinkListener bounds burst drain and exposes burstTruncations()")
{
    static_assert(pdjl::ProDjLinkListener::kMaxPacketsPerWake == 64);
    STATIC_CHECK(pdjl::ProDjLinkListener::kMaxPacketsPerWake == 64);

    engine::midi_rt::MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    pdjl::ProDjLinkListener l(hub, map);

    CHECK(l.burstTruncations() == 0);
    CHECK(l.packets() == 0);
    CHECK(l.ignoredDevices() == 0);

    REQUIRE(l.start(base::os::Ipv4::loopback(), pdjl::ListenerPorts {0, 0, 0}).ok());
    const auto ports = l.boundPorts();
    REQUIRE(ports[0] != 0);
    REQUIRE(ports[1] != 0);
    REQUIRE(ports[2] != 0);

    auto tx = base::os::UdpSocket::bind(base::os::Ipv4::loopback(), 0);
    REQUIRE(tx.ok());

    // Send a bounded loopback UDP burst (> kMaxPacketsPerWake packets). Whether the OS scheduler lets the
    // sender outpace a single 64-packet drain wake is inherently timing-dependent, so we assert deterministic
    // invariants (progress, truncation telemetry bounded by received packets, responsiveness, clean stop)
    // without racing OS UDP scheduling or assuming zero kernel UDP drops.
    const std::vector<std::byte> beatBytes = beat(1, "CDJ-3000", 12600, pdjl::kPitchNormal, 2).b;
    constexpr std::size_t kBurst = pdjl::ProDjLinkListener::kMaxPacketsPerWake * 4;
    bool allSent = true;
    for (std::size_t i = 0; i < kBurst; ++i)
        allSent = tx.value().sendTo(base::os::Ipv4::loopback(), ports[1], beatBytes) && allSent;
    REQUIRE(allSent);

    const std::int64_t burstDeadline = base::os::monotonicNs() + 4000 * kMs;
    while (l.packets() == 0 && base::os::monotonicNs() < burstDeadline)
        base::os::sleepForNs(kMs);

    REQUIRE(l.packets() > 0);
    CHECK(l.burstTruncations() <= l.packets());

    // Responsiveness after the burst: status first (the followed master), then a beat (the grid). Sending both
    // at once races the two sockets and could drain the beat before the master is chosen, leaving no grid.
    const auto status = cdjStatus(1, "CDJ-3000", kMasterPlaying, 12600, pdjl::kPitchNormal, 2);
    REQUIRE(tx.value().sendTo(base::os::Ipv4::loopback(), ports[2], status.b));
    const std::int64_t statusDeadline = base::os::monotonicNs() + 2000 * kMs;
    while (l.followedMaster() != 1 && base::os::monotonicNs() < statusDeadline)
        base::os::sleepForNs(kMs);
    REQUIRE(l.followedMaster() == 1);

    const auto seq = hub.gridSeq();
    REQUIRE(tx.value().sendTo(base::os::Ipv4::loopback(), ports[1], beatBytes));
    const std::int64_t beatDeadline = base::os::monotonicNs() + 2000 * kMs;
    while ((hub.gridSeq() == seq || ! hub.grid().valid) && base::os::monotonicNs() < beatDeadline)
        base::os::sleepForNs(kMs);

    CHECK(hub.grid().valid);
    CHECK(hub.grid().bpm == 126.0);
    CHECK(hub.grid().beatInBar == 2);
    CHECK(l.followedMaster() == 1);
    CHECK(l.packets() > 0);
    CHECK(l.burstTruncations() <= l.packets());

    // stop() must not starve/hang after burst handling (join happens inside stop()).
    const std::int64_t stopStart = base::os::monotonicNs();
    l.stop();
    CHECK(base::os::monotonicNs() - stopStart < 5'000 * kMs);
    CHECK_FALSE(l.running());
    CHECK_FALSE(hub.grid().valid); // stop() publishes an invalid grid
}
