#include "MidiRig.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "engine/midi_rt/MidiWire.h"
#include "midi/Parser.h"
#include "midi/PortManager.h"
#include "midi/Writer.h"
#include "platform/shared/midi/LoopbackMidi.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using miditest::FakePort;

namespace
{
constexpr std::int64_t kMs = 1'000'000;

std::vector<std::uint8_t> values(const FakePort& p)
{
    std::vector<std::uint8_t> v;
    v.reserve(p.bytes.size());
    for (const auto& b : p.bytes)
        v.push_back(b.value);
    return v;
}

bool pushAt(midi::Writer& w, std::int64_t at, std::initializer_list<std::uint8_t> b)
{
    const std::vector<std::uint8_t> v(b);
    return w.pushAt(at, v);
}

// A port that simulates a lost device: write() returns -1.
class LostPort final : public hal::MidiPort
{
public:
    LostPort()
    {
        info_.output = true;
        info_.name = "lost";
    }
    const hal::MidiPortInfo& info() const noexcept override { return info_; }
    int inputHandle() const noexcept override { return -1; }
    int read(std::span<std::uint8_t>, std::int64_t&) noexcept override { return 0; }
    int write(std::span<const std::uint8_t>) noexcept override { return -1; }
    bool lost() const noexcept override { return true; }
    hal::MidiPortInfo info_;
};

std::vector<engine::midi_rt::MidiInEvent> collect(engine::midi_rt::MidiHub& hub, int port, std::size_t count,
                                                 std::int64_t timeoutNs = 2000 * kMs)
{
    std::vector<engine::midi_rt::MidiInEvent> got;
    const std::int64_t until = base::os::monotonicNs() + timeoutNs;
    engine::midi_rt::MidiInEvent e;
    while (got.size() < count && base::os::monotonicNs() < until)
    {
        if (hub.popIn(port, e))
            got.push_back(e);
        else
            base::os::sleepForNs(200'000);
    }
    return got;
}

std::unique_ptr<hal::MidiPort> loop(platform::shared::LoopbackMidiSystem& sys, int n)
{
    auto r = sys.open("loop:" + std::to_string(n));
    REQUIRE(r.ok());
    return std::move(r.value());
}

struct Parsed
{
    std::vector<std::uint8_t> bytes;
    std::int64_t t = 0;
    bool sysex = false, first = false, last = false, aborted = false;
};

std::vector<Parsed> parse(midi::Parser& p, const std::vector<std::uint8_t>& in, std::int64_t t = 0)
{
    std::vector<Parsed> out;
    p.feed(in, t, [&](const midi::Message& m) {
        out.push_back({{m.bytes.begin(), m.bytes.end()}, m.timeNs, m.kind == midi::Message::Kind::Sysex, m.first,
                       m.last, m.aborted});
    });
    return out;
}
} // namespace

TEST_CASE("writer: backpressure (write==0) increments retry counter and preserves partial for retry", "[midi][writer][e1]")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    port.accept = 0; // backpressure: write() returns 0, no bytes accepted
    REQUIRE(pushAt(w, 0, {0x90, 60, 100}));

    const std::int64_t next = w.service(0, port);
    CHECK(next == 0); // full: wait for POLLOUT / retry
    CHECK(w.backpressureRetries() == 1);
    CHECK(w.lostPortDrops() == 0);
    CHECK(w.written() == 1); // message was popped for emission attempt
    CHECK(port.bytes.empty());
    CHECK_FALSE(w.empty()); // partial bytes preserved for retry

    // Port is still backpressured: retry keeps the partial (no duplicate, counter grows).
    port.accept = 0;
    CHECK(w.service(1, port) == 1);
    CHECK(w.backpressureRetries() == 2);
    CHECK(w.lostPortDrops() == 0);
    CHECK(port.bytes.empty());
    CHECK_FALSE(w.empty());

    // Port accepts again: the preserved partial is sent, nothing is lost or duplicated.
    port.accept = -1;
    CHECK(w.service(2, port) == midi::Writer::kNever);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100});
    CHECK(w.backpressureRetries() == 2);
    CHECK(w.lostPortDrops() == 0);
    CHECK(w.empty());
}

TEST_CASE("writer: lost port (write<0) increments lostPortDrops and drops message without partial retry (E1 fix)",
          "[midi][writer][e1]")
{
    midi::Writer w;
    w.configure({});
    LostPort port;
    REQUIRE(pushAt(w, 0, {0x90, 60, 100}));
    REQUIRE(pushAt(w, 1, {0x80, 60, 0}));

    // First message: lost port -> dropped, no partial preserved, writer does not stall forever.
    CHECK(w.service(0, port) == 0); // returns now (caller may retry), but message itself is dropped
    CHECK(w.lostPortDrops() == 1);
    CHECK(w.backpressureRetries() == 0);
    CHECK_FALSE(w.empty()); // second message still queued

    // Second message: also dropped.
    CHECK(w.service(1, port) == 1);
    CHECK(w.lostPortDrops() == 2);
    CHECK(w.backpressureRetries() == 0);

    // No stale partial remains; once drained the writer is idle.
    CHECK(w.service(2, port) == midi::Writer::kNever);
    CHECK(w.empty());
    CHECK(w.written() == 2);
}

TEST_CASE("writer: due realtime cuts in over stalled SysEx backpressure; channel stays blocked", "[midi][writer][e1]")
{
    midi::Writer w;
    midi::Writer::Config c;
    c.realtimeQueue = true; // realtime uses the port's realtime queue (cuts in on the wire)
    w.configure(c);
    FakePort port;

    // A complete SysEx is pending in the writer.
    const std::vector<std::uint8_t> sx {0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7};
    REQUIRE(w.pushSysex(sx, true, false));
    // A channel message and a due realtime compete while SysEx is stalled.
    REQUIRE(pushAt(w, 0, {0x90, 60, 100}));
    REQUIRE(pushAt(w, 0, {0xF8}));

    // Normal writes are backpressured: SysEx cannot drain, but due realtime must still emit.
    port.accept = 0;
    const std::int64_t next = w.service(0, port);
    CHECK(next == 0);
    CHECK(port.realtime == std::vector<std::uint8_t> {0xF8}); // realtime cut in
    CHECK(port.bytes.empty());                                 // SysEx + channel blocked
    CHECK(w.backpressureRetries() >= 1);                       // SysEx write was backpressured
    CHECK(w.lostPortDrops() == 0);
    CHECK_FALSE(w.empty()); // SysEx + channel still pending

    // Still backpressured: no channel message leaks past the stalled SysEx.
    CHECK(w.service(1, port) == 1);
    CHECK(port.realtime == std::vector<std::uint8_t> {0xF8});
    CHECK(port.bytes.empty());

    // Once unblocked, SysEx drains first, then the channel message.
    port.accept = -1;
    const std::int64_t done = w.service(2, port);
    CHECK(done == midi::Writer::kNever);
    CHECK(values(port) == std::vector<std::uint8_t> {0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7, 0x90, 60, 100});
    CHECK(port.realtime == std::vector<std::uint8_t> {0xF8});
    CHECK(w.empty());
}

TEST_CASE("parser: exact 256-byte SysEx payload + EOX emits no empty chunks and preserves bytes", "[midi][parser][e1]")
{
    // 256 data bytes + F0 + F7 = 258 bytes on wire (crosses kSysexChunk=256 boundary).
    std::vector<std::uint8_t> in;
    in.push_back(0xF0);
    for (int i = 0; i < 256; ++i)
        in.push_back(static_cast<std::uint8_t>(i & 0x7F));
    in.push_back(0xF7);

    midi::Parser p;
    const auto got = parse(p, in, 1234);
    REQUIRE_FALSE(got.empty());
    CHECK(got[0].bytes.size() == midi::Parser::kSysexChunk);

    std::vector<std::uint8_t> total;
    for (std::size_t i = 0; i < got.size(); ++i)
    {
        const auto& c = got[i];
        CHECK(c.sysex);
        CHECK_FALSE(c.bytes.empty()); // the E1 fix: never emit an empty chunk
        CHECK(c.aborted == false);
        CHECK(c.t == 1234); // first-byte time is preserved across chunks
        CHECK(c.first == (i == 0));
        CHECK(c.last == (i + 1 == got.size()));
        total.insert(total.end(), c.bytes.begin(), c.bytes.end());
    }
    CHECK(total == in);
    CHECK(p.dropped() == 0);
    CHECK(p.sysexAborted() == 0);

    // Boundary: exactly kSysexChunk bytes total (F0 + 254 data + F7) stays in one chunk.
    midi::Parser p2;
    std::vector<std::uint8_t> exact;
    exact.push_back(0xF0);
    for (int i = 0; i < 254; ++i)
        exact.push_back(static_cast<std::uint8_t>(i & 0x7F));
    exact.push_back(0xF7);
    REQUIRE(exact.size() == midi::Parser::kSysexChunk);
    const auto got2 = parse(p2, exact, 77);
    REQUIRE(got2.size() == 1);
    CHECK(got2[0].sysex);
    CHECK(got2[0].first);
    CHECK(got2[0].last);
    CHECK_FALSE(got2[0].aborted);
    CHECK(got2[0].bytes == exact);

    // Boundary: exact 257-byte SysEx (F0 + 255 data + F7) flushes full 256-byte chunk then 1-byte EOX chunk.
    midi::Parser p3;
    std::vector<std::uint8_t> edge257;
    edge257.push_back(0xF0);
    for (int i = 0; i < 255; ++i)
        edge257.push_back(static_cast<std::uint8_t>(i & 0x7F));
    edge257.push_back(0xF7);
    const auto got3 = parse(p3, edge257, 88);
    REQUIRE(got3.size() == 2);
    CHECK(got3[0].bytes.size() == midi::Parser::kSysexChunk);
    CHECK(got3[1].bytes == std::vector<std::uint8_t> {0xF7});
}

TEST_CASE("parser: undefined realtime 0xF9/0xFD mid-SysEx and mid-message are ignored without corrupting state",
          "[midi][parser][e1]")
{
    // Mid-channel-message: undefined realtime bytes are dropped, message still completes.
    midi::Parser p;
    auto g = parse(p, {0x90, 0xF9, 60, 0xFD, 100, 0xF9, 0x90, 64, 0xFD, 101});
    REQUIRE(g.size() == 2);
    CHECK(g[0].bytes == std::vector<std::uint8_t> {0x90, 60, 100});
    CHECK(g[1].bytes == std::vector<std::uint8_t> {0x90, 64, 101}); // running status still intact
    CHECK(p.dropped() == 4); // F9, FD, F9, FD
    CHECK(p.sysexAborted() == 0);

    // Mid-SysEx: undefined realtime bytes are dropped but SysEx payload/state is not corrupted.
    midi::Parser p2;
    auto s = parse(p2, {0xF0, 0x01, 0xF9, 0x02, 0xFD, 0x03, 0xF7}, 500);
    REQUIRE(s.size() == 1);
    CHECK(s[0].sysex);
    CHECK(s[0].first);
    CHECK(s[0].last);
    CHECK_FALSE(s[0].aborted);
    CHECK(s[0].t == 500);
    CHECK(s[0].bytes == std::vector<std::uint8_t> {0xF0, 0x01, 0x02, 0x03, 0xF7});
    CHECK(p2.dropped() == 2);
    CHECK(p2.sysexAborted() == 0);

    // Parser state remains healthy after both cases.
    auto after = parse(p2, {0x90, 0x3C, 0x7F}, 600);
    REQUIRE(after.size() == 1);
    CHECK(after[0].bytes == std::vector<std::uint8_t> {0x90, 0x3C, 0x7F});
    CHECK(after[0].t == 600);
}

TEST_CASE("parser: non-realtime status aborts SysEx, flushes aborted chunk, parses NoteOn, drops stray F7",
          "[midi][parser][e1]")
{
    // Exact E1 adversarial sequence: F0 ... 0x90 0x3C 0x7F ... F7
    midi::Parser p;
    auto g = parse(p, {0xF0, 0x41, 0x10, 0x90, 0x3C, 0x7F, 0xF7});
    REQUIRE(g.size() == 2);

    CHECK(g[0].sysex);
    CHECK(g[0].first);
    CHECK(g[0].last);
    CHECK(g[0].aborted);
    CHECK(g[0].bytes == std::vector<std::uint8_t> {0xF0, 0x41, 0x10});

    CHECK_FALSE(g[1].sysex);
    CHECK_FALSE(g[1].aborted);
    CHECK(g[1].bytes == std::vector<std::uint8_t> {0x90, 0x3C, 0x7F});

    CHECK(p.sysexAborted() == 1);
    CHECK(p.dropped() == 1); // stray F7 (no open SysEx)

    // State remains clean after the abort+stray EOX.
    auto after = parse(p, {0xB0, 0x07, 0x64});
    REQUIRE(after.size() == 1);
    CHECK(after[0].bytes == std::vector<std::uint8_t> {0xB0, 0x07, 0x64});
}

TEST_CASE("ports: re-attach drains stale queued out messages without SPSC owner violations", "[midi][ports][e1]")
{
    engine::midi_rt::MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(2);

    for (int round = 0; round < 4; ++round)
    {
        REQUIRE(pm.attach(0, loop(sys, 1 + (round % 2))).ok());

        // Queue out messages while attached (mask set) but do NOT signal the writer.
        // These may remain stale in the hub out queue across detach/reattach.
        engine::midi_rt::TimeAnchor a; // invalid: due at once
        hub.publishAnchor(a);
        for (int i = 0; i < 64; ++i)
        {
            engine::midi_rt::MidiOutEvent e;
            e.frame = 0;
            e.port = 0;
            e.size = 3;
            e.bytes = {0xB0, 7, static_cast<std::uint8_t>(i)};
            (void) hub.pushOut(e);
        }
        // Detach with potentially-stale queued messages (no SPSC owner violation, drains cleanly).
        pm.detach(0);
        CHECK_FALSE(pm.attached(0));
    }

    // Re-attach after the churn: port works and no stale garbage leaks out.
    REQUIRE(pm.attach(0, loop(sys, 1)).ok());
    engine::midi_rt::TimeAnchor a;
    a.valid = false;
    hub.publishAnchor(a);
    engine::midi_rt::MidiOutEvent probe;
    probe.frame = 0;
    probe.port = 0;
    probe.size = 3;
    probe.bytes = {0x90, 60, 99};
    REQUIRE(hub.pushOut(probe));
    hub.signalOut(0);
    const auto got = collect(hub, 0, 1);
    REQUIRE(got.size() == 1);
    CHECK(got[0].bytes[0] == 0x90);
    CHECK(got[0].bytes[1] == 60);
    CHECK(got[0].bytes[2] == 99);
    pm.detach(0);
}
