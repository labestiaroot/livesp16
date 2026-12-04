// sync/ProDjLink (plan §9.3, A p.71–73): packet parsing on synthetic fixtures built from the documented layout
// (sync/PdjlPackets.h; no captured device data), master selection, the beat grid, the listener over UDP loopback and
// the engine following the published grid.
#include "base/os/Socket.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "sync/ProDjLink.h"
#include "unit/midi/MidiRig.h"

#include <catch_amalgamated.hpp>

#include <cmath>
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
    void u8(std::size_t at, unsigned v) { b[at] = static_cast<std::byte>(v & 0xff); }
    void u16(std::size_t at, unsigned v)
    {
        u8(at, v >> 8);
        u8(at + 1, v);
    }
    void u32(std::size_t at, std::uint32_t v)
    {
        u16(at, v >> 16);
        u16(at + 2, v & 0xffff);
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
Fixture cdjStatus(int device, const std::string& name, std::uint8_t flags, unsigned bpm100, std::uint32_t pitch)
{
    Fixture f(0xd4, 0x0a);
    f.name(0x0b, name);
    f.u8(0x21, static_cast<unsigned>(device));
    f.u8(0x89, flags);
    f.u32(0x8c, pitch);
    f.u16(0x92, bpm100);
    f.u32(0xa0, 77);
    f.u8(0xa6, 2);
    return f;
}
Fixture mixerStatus(int device, std::uint8_t flags, unsigned bpm100)
{
    Fixture f(0x38, 0x29);
    f.name(0x0b, "DJM-900NXS2");
    f.u8(0x21, static_cast<unsigned>(device));
    f.u8(0x27, flags);
    f.u32(0x28, pdjl::kPitchNormal);
    f.u16(0x2e, bpm100);
    f.u8(0x37, 3);
    return f;
}
Packet parse(const Fixture& f, std::uint16_t port) { return pdjl::parse(f.b, port); }

constexpr std::uint8_t kMasterPlaying = pdjl::flags::kMaster | pdjl::flags::kPlaying;
} // namespace

TEST_CASE("pdjl packets: keep-alive, beat, CDJ status, mixer status")
{
    auto p = parse(keepAlive(2, "CDJ-2000NXS2"), pdjl::kPortAnnounce);
    CHECK(p.kind == PacketKind::KeepAlive);
    CHECK(p.device == 2);
    CHECK(p.deviceName() == "CDJ-2000NXS2");
    CHECK(p.ip[0] == 169);
    CHECK(p.ip[1] == 254);

    p = parse(beat(3, "CDJ-3000", 12800, pdjl::kPitchNormal + pdjl::kPitchNormal / 50, 4), pdjl::kPortBeat);
    CHECK(p.kind == PacketKind::Beat);
    CHECK(p.device == 3);
    CHECK(p.beatInBar == 4);
    CHECK(p.nextBeatMs == 468);
    CHECK(p.nextBarMs == 1406);
    CHECK(p.bpm100 == 12800);
    CHECK(std::fabs(p.effectiveBpm() - 128.0 * 1.02) < 1e-3); // +2 % pitch (the integer pitch rounds)

    p = parse(cdjStatus(1, "XDJ-1000MK2", kMasterPlaying, 17400, pdjl::kPitchNormal), pdjl::kPortStatus);
    CHECK(p.kind == PacketKind::CdjStatus);
    CHECK(p.master());
    CHECK(p.playing());
    CHECK(p.beatNumber == 77);
    CHECK(p.beatInBar == 2);
    CHECK(p.effectiveBpm() == 174.0);

    p = parse(mixerStatus(33, pdjl::flags::kMaster, 12000), pdjl::kPortStatus);
    CHECK(p.kind == PacketKind::MixerStatus);
    CHECK(p.device == 33);
    CHECK(p.master());
    CHECK(p.beatInBar == 3);
}

TEST_CASE("pdjl packets: wrong magic, short, wrong port, no track")
{
    auto f = beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1);
    CHECK(parse(f, pdjl::kPortStatus).kind == PacketKind::None); // a beat is only a beat on 50001
    auto bad = f;
    bad.u8(0, 0x00);
    CHECK(parse(bad, pdjl::kPortBeat).kind == PacketKind::None);
    auto shorter = f;
    shorter.b.resize(0x50);
    CHECK(parse(shorter, pdjl::kPortBeat).kind == PacketKind::None);
    CHECK(pdjl::parse({}, pdjl::kPortBeat).kind == PacketKind::None);
    auto none = beat(1, "CDJ-3000", pdjl::kNoBpm, pdjl::kPitchNormal, 1);
    CHECK(parse(none, pdjl::kPortBeat).effectiveBpm() == 0.0);
}

TEST_CASE("pdjl follower: AUTO follows the player that flags itself master, its beats place the grid")
{
    pdjl::ProDjLinkFollower f;
    std::int64_t t = 1000 * kMs;
    CHECK_FALSE(f.onPacket(parse(cdjStatus(1, "CDJ-3000", pdjl::flags::kPlaying, 12800, pdjl::kPitchNormal),
                                 pdjl::kPortStatus), t));
    f.onPacket(parse(cdjStatus(2, "CDJ-3000", kMasterPlaying, 12000, pdjl::kPitchNormal), pdjl::kPortStatus), t);
    CHECK(f.master() == 2);
    CHECK_FALSE(f.grid().valid); // BAR SYNC: no beat yet
    CHECK_FALSE(f.onPacket(parse(beat(1, "CDJ-3000", 12800, pdjl::kPitchNormal, 1), pdjl::kPortBeat), t + kMs));
    REQUIRE(f.onPacket(parse(beat(2, "CDJ-3000", 12000, pdjl::kPitchNormal, 3), pdjl::kPortBeat), t + 2 * kMs));
    CHECK(f.grid().valid);
    CHECK(f.grid().beatNs == t + 2 * kMs);
    CHECK(f.grid().beatInBar == 3);
    CHECK(f.grid().bpm == 120.0);
    CHECK(f.grid().mode == BeatGrid::Bar);
    CHECK_FALSE(f.onPacket(parse(keepAlive(2, "CDJ-3000"), pdjl::kPortAnnounce), t + 3 * kMs));
    CHECK(f.grid().valid);
    CHECK(f.grid().beatNs == t + 2 * kMs);
    // A pitch move between beats updates the tempo.
    REQUIRE(f.onPacket(parse(cdjStatus(2, "CDJ-3000", kMasterPlaying, 12000, pdjl::kPitchNormal / 2 * 3),
                             pdjl::kPortStatus),
                       t + 100 * kMs));
    CHECK(f.grid().bpm == 180.0);
    // Network latency compensation.
    f.setLatencyNs(3 * kMs);
    f.onPacket(parse(beat(2, "CDJ-3000", 12000, pdjl::kPitchNormal, 4), pdjl::kPortBeat), t + 500 * kMs);
    CHECK(f.grid().beatNs == t + 497 * kMs);
}

TEST_CASE("pdjl follower: master handoff, MASTER PLAYER n, the master's silence")
{
    pdjl::ProDjLinkFollower f;
    std::int64_t t = 0;
    f.onPacket(parse(cdjStatus(1, "CDJ-3000", kMasterPlaying, 12000, pdjl::kPitchNormal), pdjl::kPortStatus), t);
    f.onPacket(parse(beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1), pdjl::kPortBeat), t);
    REQUIRE(f.grid().valid);
    // Player 2 takes over: the grid waits for its first beat.
    f.onPacket(parse(cdjStatus(1, "CDJ-3000", pdjl::flags::kPlaying, 12000, pdjl::kPitchNormal), pdjl::kPortStatus),
               t + 10 * kMs);
    f.onPacket(parse(cdjStatus(2, "CDJ-3000", kMasterPlaying, 12500, pdjl::kPitchNormal), pdjl::kPortStatus),
               t + 20 * kMs);
    CHECK(f.master() == 2);
    CHECK_FALSE(f.grid().valid);
    f.onPacket(parse(beat(2, "CDJ-3000", 12500, pdjl::kPitchNormal, 2), pdjl::kPortBeat), t + 30 * kMs);
    CHECK(f.grid().valid);
    CHECK(f.grid().bpm == 125.0);
    // MASTER PLAYER 1: player 1 whatever the flags.
    f.setMaster(MasterChoice::Player1);
    f.onPacket(parse(beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1), pdjl::kPortBeat), t + 40 * kMs);
    CHECK(f.master() == 1);
    CHECK(f.grid().bpm == 120.0);
    f.setMaster(MasterChoice::Player4); // not on the network: nothing followed
    CHECK(f.tick(t + 50 * kMs));
    CHECK(f.master() == 0);
    CHECK_FALSE(f.grid().valid);
    // Without status or beats, the grid expires even if keep-alives continue.
    f.setMaster(MasterChoice::Auto);
    f.onPacket(parse(beat(2, "CDJ-3000", 12500, pdjl::kPitchNormal, 2), pdjl::kPortBeat), t + 60 * kMs);
    REQUIRE(f.grid().valid);
    CHECK_FALSE(f.tick(t + 60 * kMs + pdjl::ProDjLinkFollower::kLossNs / 2));
    CHECK_FALSE(f.onPacket(parse(keepAlive(2, "CDJ-3000"), pdjl::kPortAnnounce),
                           t + 60 * kMs + pdjl::ProDjLinkFollower::kLossNs / 2));
    CHECK(f.tick(t + 61 * kMs + pdjl::ProDjLinkFollower::kLossNs));
    CHECK_FALSE(f.grid().valid);
}

TEST_CASE("pdjl follower: AUTO needs every player on the compatibility list")
{
    pdjl::ProDjLinkFollower f;
    f.onPacket(parse(cdjStatus(1, "CDJ-3000", kMasterPlaying, 12000, pdjl::kPitchNormal), pdjl::kPortStatus), 0);
    CHECK(f.autoAvailable());
    CHECK(f.master() == 1);
    f.onPacket(parse(cdjStatus(2, "CDJ-850", pdjl::flags::kPlaying, 12000, pdjl::kPitchNormal), pdjl::kPortStatus), 1);
    CHECK_FALSE(f.autoAvailable());
    CHECK(f.master() == 0);
    f.setMaster(MasterChoice::Player1); // a fixed master still works
    f.onPacket(parse(beat(1, "CDJ-3000", 12000, pdjl::kPitchNormal, 1), pdjl::kPortBeat), 2);
    CHECK(f.master() == 1);
    CHECK(f.grid().valid);
    // The mixer is not a player: it does not block AUTO.
    pdjl::ProDjLinkFollower g;
    g.onPacket(parse(mixerStatus(33, 0, 12000), pdjl::kPortStatus), 0);
    g.onPacket(parse(cdjStatus(1, "CDJ-3000", kMasterPlaying, 12000, pdjl::kPitchNormal), pdjl::kPortStatus), 0);
    CHECK(g.autoAvailable());
    CHECK(g.master() == 1);
}

TEST_CASE("pdjl follower: BPM SYNC follows the tempo from status alone; BEAT / BAR wait for a beat")
{
    pdjl::ProDjLinkFollower f;
    f.setMode(BeatGrid::Bpm);
    REQUIRE(f.onPacket(parse(cdjStatus(1, "CDJ-3000", kMasterPlaying, 13000, pdjl::kPitchNormal), pdjl::kPortStatus), 0));
    CHECK(f.grid().valid);
    CHECK(f.grid().bpm == 130.0);
    CHECK(f.grid().mode == BeatGrid::Bpm);
    f.setMode(BeatGrid::Beat);
    CHECK(f.tick(1));
    CHECK(f.grid().mode == BeatGrid::Beat);
}

TEST_CASE("pdjl listener: packets over UDP reach the hub's grid")
{
    engine::midi_rt::MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    pdjl::ProDjLinkListener l(hub, map);
    REQUIRE(l.start(base::os::Ipv4::loopback(), pdjl::ListenerPorts {0, 0, 0}).ok());
    const auto ports = l.boundPorts();
    auto tx = base::os::UdpSocket::bind(base::os::Ipv4::loopback(), 0);
    REQUIRE(tx.ok());
    const auto seq0 = hub.gridSeq();
    const auto send = [&](const Fixture& f, std::uint16_t port) { REQUIRE(tx.value().sendTo(base::os::Ipv4::loopback(), port, f.b)); };
    send(keepAlive(1, "CDJ-3000"), ports[0]);
    send(cdjStatus(1, "CDJ-3000", kMasterPlaying, 12600, pdjl::kPitchNormal), ports[2]);
    const std::int64_t statusUntil = base::os::monotonicNs() + 2000 * kMs;
    while ((l.packets() < 2 || l.followedMaster() != 1) && base::os::monotonicNs() < statusUntil)
        base::os::sleepForNs(kMs);
    REQUIRE(l.followedMaster() == 1);
    const std::int64_t sent = base::os::monotonicNs();
    send(beat(1, "CDJ-3000", 12600, pdjl::kPitchNormal, 2), ports[1]);
    const std::int64_t until = base::os::monotonicNs() + 2000 * kMs;
    while ((hub.gridSeq() == seq0 || ! hub.grid().valid) && base::os::monotonicNs() < until)
        base::os::sleepForNs(kMs);
    const auto g = hub.grid();
    REQUIRE(g.valid);
    CHECK(g.bpm == 126.0);
    CHECK(g.beatInBar == 2);
    CHECK(g.beatNs >= sent);
    CHECK(g.beatNs - sent < 500 * kMs);
    CHECK(l.followedMaster() == 1);
    CHECK(l.packets() == 3);
    l.stop();
    CHECK_FALSE(hub.grid().valid);
}

TEST_CASE("pdjl: the engine follows the published grid (BEAT SYNC) through the MIDI stage")
{
    miditest::Rig r;
    r.midi().setSyncSource(engine::midi_rt::SyncSource::ProDjLink);
    r.play(120.0);
    r.blocks(10);
    BeatGrid g;
    g.valid = true;
    g.beatNs = static_cast<std::int64_t>(30000.0 * 1.0e9 / base::kEngineRate); // a beat at frame 30,000
    g.bpm = 124.0;
    g.mode = BeatGrid::Beat;
    r.midi().hub().publishGrid(g);
    r.blocks(static_cast<int>(2.0 * base::kEngineRate / engine::kBlockFrames));
    CHECK(std::fabs(r.e->transport().effectiveBpm() - 124.0) < 0.5);
    const double beats = (static_cast<double>(r.frame()) - 30000.0) * 124.0 / (60.0 * base::kEngineRate);
    CHECK(std::fabs(std::remainder(r.e->transport().ppq() - beats, 1.0)) < 0.002);
}

TEST_CASE("pdjl follower: setAllowAllPlayers(true) accepts unlisted players under AUTO")
{
    pdjl::ProDjLinkFollower f;
    CHECK_FALSE(f.allowAllPlayers());

    // Unlisted player is rejected under default strict compatibility.
    CHECK_FALSE(f.onPacket(parse(cdjStatus(2, "XDJ-AZ", kMasterPlaying, 12600, pdjl::kPitchNormal), pdjl::kPortStatus),
                           10 * kMs));
    CHECK_FALSE(f.autoAvailable());
    CHECK(f.master() == 0);
    CHECK_FALSE(f.onPacket(parse(beat(2, "XDJ-AZ", 12600, pdjl::kPitchNormal, 1), pdjl::kPortBeat), 20 * kMs));
    CHECK_FALSE(f.grid().valid);

    // Enabling allowAllPlayers accepts the unlisted player as AUTO master and validates its grid on Beat.
    f.setAllowAllPlayers(true);
    CHECK(f.allowAllPlayers());
    CHECK(f.autoAvailable());
    CHECK_FALSE(f.onPacket(parse(cdjStatus(2, "XDJ-AZ", kMasterPlaying, 12600, pdjl::kPitchNormal), pdjl::kPortStatus),
                           30 * kMs));
    CHECK(f.master() == 2);
    REQUIRE(f.onPacket(parse(beat(2, "XDJ-AZ", 12600, pdjl::kPitchNormal, 2), pdjl::kPortBeat), 40 * kMs));
    CHECK(f.grid().valid);
    CHECK(f.grid().bpm == 126.0);
    CHECK(f.grid().beatInBar == 2);
}
