// SPEC-NET-01: ProDjLinkService IPv4-only, BPM clamp [40..220], +/-15% syncGuard, 200 pkt/5ms anti-flood & STAGE_LOCK.
#include "services/net/ProDjLinkService.h"
#include "tests/fakes/FakeEngineBridge.h"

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

namespace
{
void writeBe64Double(std::uint8_t* p, double v)
{
    std::uint64_t u = 0;
    std::memcpy(&u, &v, 8);
    for (int i = 0; i < 8; ++i)
        p[i] = static_cast<std::uint8_t>((u >> (56 - 8 * i)) & 0xFFu);
}

std::vector<std::uint8_t> makeKeepalivePacket(std::uint8_t devId, const char* name)
{
    std::vector<std::uint8_t> pkt(54, 0);
    constexpr char kMagic[10] = {'Q', 's', 'p', 't', '1', 'W', 'm', 'J', 'O', 'L'};
    std::memcpy(pkt.data(), kMagic, 10);
    pkt[10] = 0x06;
    const std::size_t n = std::min<std::size_t>(std::strlen(name), 20);
    std::memcpy(pkt.data() + 0x0c, name, n);
    pkt[0x24] = devId;
    return pkt;
}

std::vector<std::uint8_t> makeStatusPacket(std::uint8_t devId, const char* name, bool isMaster, double bpm,
                                           std::uint8_t beatInBar)
{
    std::vector<std::uint8_t> pkt(168, 0);
    constexpr char kMagic[10] = {'Q', 's', 'p', 't', '1', 'W', 'm', 'J', 'O', 'L'};
    std::memcpy(pkt.data(), kMagic, 10);
    pkt[10] = 0x0a;
    const std::size_t n = std::min<std::size_t>(std::strlen(name), 20);
    std::memcpy(pkt.data() + 0x0b, name, n);
    pkt[0x21] = devId;
    pkt[0x89] = isMaster ? 0x20u : 0x00u;
    writeBe32(pkt.data() + 0x8c, 1048576u); // pitch 1.0x
    writeBe16(pkt.data() + 0x92, static_cast<std::uint16_t>(std::lround(bpm * 100.0)));
    pkt[0xa6] = beatInBar;
    return pkt;
}

std::vector<std::uint8_t> makeAbletonLinkPacket(double bpm, std::uint8_t beatInBar)
{
    std::vector<std::uint8_t> pkt(25, 0);
    constexpr char kMagic[8] = {'_', 'a', 's', 'd', 'p', '_', 'v', '1'};
    std::memcpy(pkt.data(), kMagic, 8);
    writeBe64Double(pkt.data() + 16, bpm);
    pkt[24] = beatInBar;
    return pkt;
}
} // namespace

TEST_CASE("net: ProDjLinkService covers UDP 50000/50001/50002/20808, setAllowedPeers, prunePeers, pollTransport "
          "& malformed packet non-corruption",
          "[net][fuzz][net01]")
{
    ProDjLinkConfig cfg;
    cfg.enableAbletonLink = true;
    cfg.syncGuard = true;
    ProDjLinkService svc(cfg);

    constexpr std::uint32_t kPeer1 = 0xA9FE0101u;
    constexpr std::uint32_t kPeer2 = 0xA9FE0102u;
    constexpr std::uint32_t kPeer3 = 0xA9FE0103u;
    constexpr std::uint32_t kPeer4 = 0xA9FE0104u;
    constexpr std::uint32_t kPeer5 = 0xA9FE0105u;

    // 1. Port 50000 keepalive registers peer without corrupting master BPM
    auto ka1 = makeKeepalivePacket(1, "CDJ-3000-A");
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortKeepalive, kPeer1, ka1.data(), ka1.size(), 1000.0));
    CHECK(svc.status().peerCount == 1);
    CHECK(svc.status().masterBpm == 0.0);

    // 2. Port 50002 status packet establishes master peer & BPM
    auto st1 = makeStatusPacket(1, "CDJ-3000-A", true, 124.0, 2);
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortStatus, kPeer1, st1.data(), st1.size(), 1020.0));
    CHECK(svc.status().masterPeerId == 1);
    CHECK(svc.status().masterBpm == Catch::Approx(124.0));

    // 3. Port 50001 beat updates beatInBar & beatCount
    auto bt1 = makeBeatPacket(1, 124.0, 3);
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeer1, bt1.data(), bt1.size(), 1040.0));
    CHECK(svc.status().beatInBar == 3);
    CHECK(svc.status().beatCount == 1);

    // 4. pollTransport delivers tempo to EngineBridge ONLY when syncEnabled(true)
    fakes::FakeEngineBridge bridge;
    svc.setSyncEnabled(false);
    CHECK_FALSE(svc.pollTransport(bridge));
    CHECK(bridge.posted.empty());
    svc.setSyncEnabled(true);
    CHECK(svc.pollTransport(bridge));
    REQUIRE(bridge.posted.size() == 1);
    // Second poll without new tempo update returns false
    CHECK_FALSE(svc.pollTransport(bridge));

    // 5. Port 20808 Ableton Link datagram updates tempo & marks abletonLink peer
    auto linkPkt = makeAbletonLinkPacket(126.0, 4);
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortAbletonLink, kPeer2, linkPkt.data(), linkPkt.size(), 1060.0));
    CHECK(svc.status().peerCount == 2);
    CHECK(svc.status().masterBpm == Catch::Approx(126.0));
    CHECK(svc.status().beatInBar == 4);
    CHECK(svc.status().abletonLinkActive);

    // 6. Malformed / fuzz packets MUST NOT corrupt peer table or master state!
    const auto golden = svc.status();
    const std::uint8_t shortBuf[12] = {'Q', 's', 'p', 't', '1', 'W', 'm', 'J', 'O', 'L', 0x28, 0};
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortKeepalive, kPeer1, shortBuf, 12, 1080.0));
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeer1, shortBuf, 12, 1081.0));
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortStatus, kPeer1, shortBuf, 12, 1082.0));
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortAbletonLink, kPeer2, shortBuf, 12, 1083.0));
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortBeat, 0u, bt1.data(), bt1.size(), 1084.0));
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeer1, bt1.data(), bt1.size(),
                                    std::numeric_limits<double>::quiet_NaN()));

    // Bad Ableton Link BPMs (NaN, +Inf, -Inf, 0, -120, 999) and bad beatInBar (0, 5)
    for (double badBpm : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                          -std::numeric_limits<double>::infinity(), 0.0, -120.0, 999.0})
    {
        auto badLink = makeAbletonLinkPacket(badBpm, 1);
        CHECK_FALSE(
            svc.processDatagram(ProDjLinkService::kPortAbletonLink, kPeer3, badLink.data(), badLink.size(), 1090.0));
    }
    auto badLinkBeat = makeAbletonLinkPacket(126.0, 5);
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortAbletonLink, kPeer3, badLinkBeat.data(), badLinkBeat.size(),
                                    1091.0));
    auto badBeatIdx = makeBeatPacket(1, 126.0, 0);
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortBeat, kPeer1, badBeatIdx.data(), badBeatIdx.size(), 1092.0));
    auto badStatusBeat = makeStatusPacket(9, "ROGUE", true, 126.0, 9);
    CHECK_FALSE(
        svc.processDatagram(ProDjLinkService::kPortStatus, kPeer3, badStatusBeat.data(), badStatusBeat.size(), 1093.0));

    // Verify master & peer table untouched by every single malformed packet above
    const auto afterFuzz = svc.status();
    CHECK(afterFuzz.peerCount == golden.peerCount);
    CHECK(afterFuzz.masterPeerId == golden.masterPeerId);
    CHECK(afterFuzz.masterBpm == Catch::Approx(golden.masterBpm));
    CHECK(afterFuzz.beatInBar == golden.beatInBar);
    CHECK(afterFuzz.malformedPackets > golden.malformedPackets);

    // 7. setAllowedPeers enforces IPv4 whitelist
    svc.setAllowedPeers({kPeer1});
    const auto dropsBefore = svc.status().droppedPackets;
    CHECK_FALSE(
        svc.processDatagram(ProDjLinkService::kPortAbletonLink, kPeer2, linkPkt.data(), linkPkt.size(), 1100.0));
    CHECK(svc.status().droppedPackets == dropsBefore + 1);
    CHECK(svc.processDatagram(ProDjLinkService::kPortBeat, kPeer1, bt1.data(), bt1.size(), 1105.0));
    svc.setAllowedPeers({}); // clear whitelist

    // 8. prunePeers expires stale peers after kPeerTimeoutMs (5000 ms) and enforces kMaxPeers (4)
    auto ka2 = makeKeepalivePacket(2, "CDJ-2");
    auto ka3 = makeKeepalivePacket(3, "CDJ-3");
    auto ka4 = makeKeepalivePacket(4, "CDJ-4");
    auto ka5 = makeKeepalivePacket(5, "CDJ-5");
    const double tFresh = 10000.0; // > 5000 ms after previous packets -> kPeer1 & kPeer2 pruned!
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortKeepalive, kPeer1, ka1.data(), ka1.size(), tFresh));
    CHECK(svc.status().peerCount == 1);
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortKeepalive, kPeer2, ka2.data(), ka2.size(), tFresh + 10.0));
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortKeepalive, kPeer3, ka3.data(), ka3.size(), tFresh + 20.0));
    REQUIRE(svc.processDatagram(ProDjLinkService::kPortKeepalive, kPeer4, ka4.data(), ka4.size(), tFresh + 30.0));
    CHECK(svc.status().peerCount == ProDjLinkService::kMaxPeers);
    // 5th simultaneous distinct peer (new IPv4 and new devId) rejected while all 4 are fresh
    CHECK_FALSE(svc.processDatagram(ProDjLinkService::kPortKeepalive, kPeer5, ka5.data(), ka5.size(), tFresh + 40.0));
}
