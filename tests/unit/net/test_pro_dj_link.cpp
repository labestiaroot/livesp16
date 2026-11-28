// SPEC-NET-01: ProDjLinkService IPv4-only, BPM clamp [40..220], +/-15% syncGuard, 200 pkt/5ms anti-flood & STAGE_LOCK.
#include "services/net/ProDjLinkService.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

using namespace services::net;

namespace
{
void writeBe16(std::uint8_t* p, std::uint16_t v)
{
    p[0] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[1] = static_cast<std::uint8_t>(v & 0xFFu);
}
void writeBe32(std::uint8_t* p, std::uint32_t v)
{
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<std::uint8_t>(v & 0xFFu);
}

std::vector<std::uint8_t> makeBeatPacket(std::uint8_t devId, double bpm, std::uint8_t beatInBar)
{
    std::vector<std::uint8_t> pkt(96, 0);
    constexpr char kMagic[10] = {'Q', 's', 'p', 't', '1', 'W', 'm', 'J', 'O', 'L'};
    std::memcpy(pkt.data(), kMagic, 10);
    pkt[10] = 0x28;
    std::memcpy(pkt.data() + 0x0b, "CDJ-2000NXS2", 12);
    pkt[0x21] = devId;
    writeBe32(pkt.data() + 0x54, 1048576u); // pitch 1.0x
    writeBe16(pkt.data() + 0x5a, static_cast<std::uint16_t>(std::lround(bpm * 100.0)));
    pkt[0x5c] = beatInBar;
    return pkt;
}
} // namespace

TEST_CASE("net: ProDjLinkService validates BPM [40..220], +/-15% syncGuard, anti-flood & STAGE_LOCK",
          "[net][fuzz][soak][net01]")
{
    CHECK(ProDjLinkService::kPortKeepalive == 50000);
    CHECK(ProDjLinkService::kPortBeat == 50001);
    CHECK(ProDjLinkService::kPortStatus == 50002);
    CHECK(ProDjLinkService::isAutoIp(0xA9FE0102u));
    CHECK_FALSE(ProDjLinkService::isAutoIp(0xC0A80102u));
    CHECK(ProDjLinkService::isValidBpm(120.0));
    CHECK_FALSE(ProDjLinkService::isValidBpm(39.9));
    CHECK_FALSE(ProDjLinkService::isValidBpm(220.1));
    CHECK_FALSE(ProDjLinkService::isValidBpm(std::numeric_limits<double>::quiet_NaN()));
    CHECK_FALSE(ProDjLinkService::isValidBpm(std::numeric_limits<double>::infinity()));

    ProDjLinkConfig cfg;
    cfg.stageLock = true;
    cfg.syncGuard = true;
    ProDjLinkService svc(cfg);
    CHECK(svc.status().stageLock);
    CHECK(svc.status().syncGuard);

    constexpr std::uint32_t kPeerIp = 0xA9FE1001u; // 169.254.16.1
    // Valid beat at 120.0 BPM
    auto p120 = makeBeatPacket(1, 120.0, 1);
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeerIp, p120.data(), p120.size(), 100.0));
    CHECK(svc.status().masterBpm == Catch::Approx(120.0));
    CHECK(svc.status().beatInBar == 1);
    CHECK(svc.takeTempoUpdate().value_or(0.0) == Catch::Approx(120.0));

    // > +15% jump (120 -> 150 BPM, +25%) must be rejected by syncGuard
    auto p150 = makeBeatPacket(1, 150.0, 2);
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeerIp, p150.data(), p150.size(), 110.0));
    CHECK(svc.status().syncGuardRejects == 1);
    CHECK(svc.status().masterBpm == Catch::Approx(120.0));

    // Within +/-15% (120 -> 128 BPM) succeeds
    auto p128 = makeBeatPacket(1, 128.0, 3);
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeerIp, p128.data(), p128.size(), 120.0));
    CHECK(svc.status().masterBpm == Catch::Approx(128.0));

    // Fuzzing: out-of-range BPM (300 BPM / 10 BPM), truncated, oversized, null
    auto p300 = makeBeatPacket(1, 300.0, 1);
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeerIp, p300.data(), p300.size(), 130.0));
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeerIp, nullptr, 10, 131.0));
    std::vector<std::uint8_t> huge(ProDjLinkService::kMaxDatagramBytes + 1, 0);
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeerIp, huge.data(), huge.size(), 132.0));

    // Anti-flood: 300 packets within 1 ms (> 200 / 5 ms cap) drops excess cleanly
    for (int i = 0; i < 300; ++i)
        (void)svc.processDatagram(ProDjLinkService::kPortBeat, kPeerIp, p128.data(), p128.size(), 200.0);
    CHECK(svc.status().droppedPackets >= 100);
}
