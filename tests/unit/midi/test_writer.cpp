// midi/Writer and midi/DinBudget (plan §9.2): one deadline heap per port, class order, DIN pre-roll and backlog,
// stale clock, partial writes, running status, atomic SysEx, the realtime queue.
#include "MidiRig.h"
#include "midi/Writer.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <vector>

using miditest::FakePort;

namespace
{
constexpr std::int64_t kMs = 1'000'000;

std::vector<std::uint8_t> values(const FakePort& p)
{
    std::vector<std::uint8_t> v;
    for (const auto& b : p.bytes)
        v.push_back(b.value);
    return v;
}

bool pushAt(midi::Writer& w, std::int64_t at, std::initializer_list<std::uint8_t> b)
{
    const std::vector<std::uint8_t> v(b);
    return w.pushAt(at, v);
}

// Runs the writer as its thread would: wakes at each returned time until nothing waits (or `until`).
void run(midi::Writer& w, FakePort& port, std::int64_t until)
{
    std::int64_t t = port.now;
    for (int guard = 0; guard < 100000 && t <= until; ++guard)
    {
        port.now = t;
        const std::int64_t next = w.service(t, port);
        if (next == midi::Writer::kNever)
            return;
        t = next > t ? next : t + 1;
    }
}
} // namespace

TEST_CASE("din budget: 320 us per byte, pre-roll, busy line, backlog")
{
    midi::DinBudget b(midi::DinBudget::kDinBytesPerSecond);
    CHECK(b.byteNs() == 320'000);
    CHECK(b.prerollNs(3) == 960'000);
    CHECK(b.writeAt(10 * kMs, 3) == 10 * kMs - 960'000);
    CHECK(b.doneAt(0, 3) == 960'000);
    b.wrote(0, 3);
    CHECK(b.backlogNs(0) == 960'000);
    CHECK(b.doneAt(500'000, 1) == 960'000 + 320'000); // the line is still busy
    CHECK(b.backlogNs(2 * kMs) == 0);
    midi::DinBudget usb(0);
    CHECK_FALSE(usb.limited());
    CHECK(usb.prerollNs(3) == 0);
}

TEST_CASE("writer: earliest deadline first, then Stop < SPP < Start / Continue < clock < channel, then arrival")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    pushAt(w, 300, {0x90, 60, 100});
    pushAt(w, 100, {0xB0, 7, 1});
    pushAt(w, 100, {0xF2, 0, 0});
    pushAt(w, 100, {0xF8});
    pushAt(w, 100, {0xB0, 7, 2});
    port.now = 100;
    CHECK(w.service(100, port) == 300); // the note is not due yet
    CHECK(values(port) == std::vector<std::uint8_t> {0xF2, 0, 0, 0xF8, 0xB0, 7, 1, 0xB0, 7, 2});
    CHECK(w.service(300, port) == midi::Writer::kNever);
    CHECK(values(port).size() == 13);
    CHECK(w.written() == 5);
    midi::Writer t;
    t.configure({});
    FakePort p2;
    pushAt(t, 0, {0x90, 60, 100});
    pushAt(t, 0, {0xF8});
    pushAt(t, 0, {0xFB});
    pushAt(t, 0, {0xF2, 8, 0});
    pushAt(t, 0, {0xFC});
    t.service(0, p2);
    CHECK(values(p2) == std::vector<std::uint8_t> {0xFC, 0xF2, 8, 0, 0xFB, 0xF8, 0x90, 60, 100});
}

TEST_CASE("writer: an engine event's deadline is its frame on the anchor plus lead and the port offset")
{
    midi::Writer w;
    midi::Writer::Config c;
    c.offsetNs = 2 * kMs;
    w.configure(c);
    engine::midi_rt::TimeAnchor a;
    a.frame = 1000;
    a.ns = 50 * kMs;
    a.nsPerFrame = 1.0e9 / base::kEngineRate;
    a.leadNs = 3 * kMs;
    a.valid = true;
    engine::midi_rt::MidiOutEvent e;
    e.frame = 1000 + static_cast<std::int64_t>(base::kEngineRate / 100); // 10 ms later
    e.size = 3;
    e.bytes = {0x90, 60, 100};
    REQUIRE(w.push(e, a));
    FakePort port;
    const std::int64_t due = w.service(0, port);
    CHECK(std::abs(due - (50 + 10 + 3 + 2) * kMs) <= 1);
}

TEST_CASE("writer: DIN pre-roll puts the last byte on the deadline, the backlog is bounded")
{
    midi::Writer w;
    midi::Writer::Config c;
    c.bytesPerSecond = midi::DinBudget::kDinBytesPerSecond;
    w.configure(c);
    FakePort port;
    pushAt(w, 10 * kMs, {0x90, 60, 100});
    CHECK(w.service(0, port) == 10 * kMs - 960'000);
    port.now = 10 * kMs - 960'000;
    w.service(port.now, port);
    REQUIRE(port.bytes.size() == 3);
    CHECK(w.late() == 0);

    // A burst due at once: the driver gets at most maxBacklog (20 ms) ahead of the line, the rest waits.
    midi::Writer burst;
    burst.configure(c);
    FakePort din;
    for (int i = 0; i < 100; ++i)
        pushAt(burst, 0, {0x90, static_cast<std::uint8_t>(i), 100});
    const std::int64_t next = burst.service(0, din);
    CHECK(din.bytes.size() == 21 * 3);
    CHECK(next > 0);
    CHECK(next <= 2 * kMs);
    run(burst, din, kMs * 1000);
    CHECK(din.bytes.size() == 300);
    CHECK(burst.empty());
    // Every message after the first ~21 is written no earlier than the line can take it.
    for (std::size_t i = 3 * 30; i < din.bytes.size(); i += 3)
        CHECK(din.bytes[i].timeNs >= static_cast<std::int64_t>(i / 3) * 960'000 - 21 * 960'000);
}

TEST_CASE("writer: a clock tick more than 50 ms late is dropped, a late note is still sent")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    pushAt(w, 0, {0xF8});
    pushAt(w, 0, {0x90, 60, 100});
    pushAt(w, 30 * kMs, {0xF8});
    port.now = 60 * kMs;
    w.service(port.now, port);
    CHECK(w.staleClocks() == 1);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100, 0xF8}); // the tick 30 ms late still goes
    CHECK(w.late() == 2);
    CHECK(w.worstLatenessNs() == 60 * kMs);
}

TEST_CASE("writer: merged input keeps its arrival order whatever the status")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    for (const auto& m : {std::vector<std::uint8_t> {0x90, 60, 100}, {0xF8}, {0xFA}, {0xF2, 1, 0}})
        w.pushMerged(5, m);
    w.service(5, port);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100, 0xF8, 0xFA, 0xF2, 1, 0});
}

TEST_CASE("writer: a partial write resumes with the rest before anything else")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    port.accept = 2;
    pushAt(w, 0, {0x90, 60, 100});
    pushAt(w, 0, {0x80, 60, 0});
    CHECK(w.service(0, port) == 0); // full: wait for POLLOUT
    CHECK(port.bytes.size() == 2);
    port.accept = 0;
    CHECK(w.service(1, port) == 1);
    port.accept = -1;
    CHECK(w.service(2, port) == midi::Writer::kNever);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100, 0x80, 60, 0});
}

TEST_CASE("writer: optional running status, cancelled by system common, kept across realtime")
{
    midi::Writer w;
    midi::Writer::Config c;
    c.runningStatus = true;
    w.configure(c);
    FakePort port;
    pushAt(w, 0, {0x90, 60, 100});
    pushAt(w, 1, {0x90, 62, 100});
    pushAt(w, 2, {0xF8});
    pushAt(w, 3, {0x90, 64, 100});
    pushAt(w, 4, {0xF2, 0, 0});
    pushAt(w, 5, {0x90, 65, 100});
    pushAt(w, 6, {0xB0, 7, 1});
    run(w, port, 10);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100, 62, 100, 0xF8, 64, 100, 0xF2, 0, 0, 0x90, 65, 100,
                                                     0xB0, 7, 1});
    midi::Writer plain;
    plain.configure({});
    FakePort p2;
    pushAt(plain, 0, {0x90, 60, 100});
    pushAt(plain, 1, {0x90, 62, 100});
    run(plain, p2, 10);
    CHECK(p2.bytes.size() == 6);
}

TEST_CASE("writer: a merged SysEx goes out whole, only realtime cuts into one open on the wire")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    const std::vector<std::uint8_t> a {0xF0, 0x7E, 0x7F}, b {0x06, 0x01, 0xF7};
    w.pushSysex(a, false, false);
    pushAt(w, 0, {0x90, 60, 100});
    w.service(0, port);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100}); // the SysEx waits until it is complete
    w.pushSysex(b, true, false);
    pushAt(w, 0, {0x80, 60, 0});
    w.service(0, port);
    CHECK(values(port) ==
          std::vector<std::uint8_t> {0x90, 60, 100, 0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7, 0x80, 60, 0});

    // A SysEx too long to hold is streamed; while it is open only realtime may cut in.
    midi::Writer s;
    s.configure({});
    FakePort p2;
    std::vector<std::uint8_t> big {0xF0};
    big.resize(midi::Writer::kSysexBytes / 2 + 10, 0x11);
    s.pushSysex(big, false, false);
    pushAt(s, 0, {0x90, 60, 100});
    pushAt(s, 0, {0xF8});
    const std::int64_t next = s.service(0, p2);
    CHECK(next > 0);
    CHECK(p2.bytes.size() == big.size() + 1);
    CHECK(p2.bytes.back().value == 0xF8);
    const std::vector<std::uint8_t> end {0xF7};
    s.pushSysex(end, true, false);
    s.service(next, p2);
    REQUIRE(p2.bytes.size() == big.size() + 5);
    CHECK(p2.bytes[big.size() + 1].value == 0xF7);
    CHECK(p2.bytes[big.size() + 2].value == 0x90);
}

TEST_CASE("writer: an aborted SysEx is closed with F7; a full buffer drops and counts")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    const std::vector<std::uint8_t> a {0xF0, 0x41, 0x10};
    w.pushSysex(a, true, true);
    w.service(0, port);
    CHECK(values(port) == std::vector<std::uint8_t> {0xF0, 0x41, 0x10, 0xF7});
    std::vector<std::uint8_t> huge(midi::Writer::kSysexBytes + 1, 0x22);
    CHECK_FALSE(w.pushSysex(huge, false, false));
    CHECK(w.dropped() == 1);
}

TEST_CASE("writer: single realtime bytes use the port's realtime queue where it has one")
{
    midi::Writer w;
    midi::Writer::Config c;
    c.realtimeQueue = true;
    w.configure(c);
    FakePort port;
    pushAt(w, 0, {0xF8});
    pushAt(w, 0, {0xFA});
    pushAt(w, 0, {0x90, 60, 100});
    w.service(0, port);
    CHECK(port.realtime == std::vector<std::uint8_t> {0xFA, 0xF8}); // the Start before the tick
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100});
}

TEST_CASE("writer: clear drops everything waiting, the heap rejects past its capacity")
{
    midi::Writer w;
    w.configure({});
    for (int i = 0; i < midi::Writer::kCapacity; ++i)
        REQUIRE(pushAt(w, i, {0xF8}));
    CHECK_FALSE(pushAt(w, 0, {0xF8}));
    CHECK(w.dropped() == 1);
    w.clear();
    CHECK(w.empty());
    FakePort port;
    CHECK(w.service(0, port) == midi::Writer::kNever);
    CHECK(port.bytes.empty());
}
