// PR-C4 pass 2: forensic executable unit tests for the port stats of commit aa57a9f:
// BL-W6-01 (tapDropped kept apart from inDropped) and BL-W6-05 (Parser parseDropped).
#include "base/Limits.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "engine/midi_rt/MidiWire.h"
#include "midi/Parser.h"
#include "midi/PortManager.h"
#include "platform/shared/midi/LoopbackMidi.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <vector>

using engine::midi_rt::MidiHub;

namespace
{
constexpr std::int64_t kMs = 1'000'000;

std::unique_ptr<hal::MidiPort> loop(platform::shared::LoopbackMidiSystem& sys, int n)
{
    auto r = sys.open("loop:" + std::to_string(n));
    REQUIRE(r.ok());
    return std::move(r.value());
}

void writeAll(hal::MidiPort& p, const std::vector<std::uint8_t>& bytes)
{
    REQUIRE(p.write(bytes) == static_cast<int>(bytes.size()));
}

// n messages {0xB0, 7, x}: each parses to exactly one Short message.
std::vector<std::uint8_t> ccMsgs(int n)
{
    std::vector<std::uint8_t> v;
    for (int i = 0; i < n; ++i)
        v.insert(v.end(), {0xB0, 7, static_cast<std::uint8_t>(i & 0x7F)});
    return v;
}

// Polls `done` (the reader thread publishes the stats as it goes) until it holds or the timeout passes.
template <class Done> bool waitFor(Done&& done, std::int64_t timeoutNs)
{
    const std::int64_t until = base::os::monotonicNs() + timeoutNs;
    while (! done() && base::os::monotonicNs() < until)
        base::os::sleepForNs(kMs / 5);
    return done();
}
} // namespace

TEST_CASE("pr_c4.ports: a tapped input's overflow is tapDropped, not inDropped", "[pr_c4]")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(1);
    midi::PortOptions o;
    o.tap = true;
    REQUIRE(pm.attach(0, loop(sys, 1), o).ok());
    const auto bytes = ccMsgs(600); // more than the tap queue (512)
    writeAll(*pm.port(0), bytes);
    const auto wantDropped = static_cast<std::uint64_t>(600 - static_cast<int>(midi::PortManager::kTapQueue));
    // messagesIn counts the parsed messages (it moves before the drop of the last one): wait for both.
    waitFor(
        [&]
        {
            const auto st = pm.stats(0);
            return st.messagesIn == 600 && st.tapDropped == wantDropped;
        },
        2000 * kMs);
    const auto st = pm.stats(0);
    CHECK(st.bytesIn == bytes.size());
    CHECK(st.messagesIn == 600);
    CHECK(st.tapDropped == wantDropped);
    CHECK(st.inDropped == 0); // the controller queue's overflow is not a MIDI-in drop
}

TEST_CASE("pr_c4.ports: MIDI-in overflow is inDropped, tapDropped stays 0", "[pr_c4]")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(1);
    REQUIRE(pm.attach(0, loop(sys, 1)).ok());
    const auto bytes = ccMsgs(1100); // more than the in queue (kInQueue == 1024)
    writeAll(*pm.port(0), bytes);
    const auto wantDropped = static_cast<std::uint64_t>(1100 - static_cast<int>(MidiHub::kInQueue));
    waitFor(
        [&]
        {
            const auto st = pm.stats(0);
            return st.messagesIn == 1100 && st.inDropped == wantDropped;
        },
        2000 * kMs);
    const auto st = pm.stats(0);
    CHECK(st.bytesIn == bytes.size());
    CHECK(st.messagesIn == 1100);
    CHECK(st.inDropped == wantDropped);
    CHECK(st.tapDropped == 0);
}

TEST_CASE("pr_c4.parser: parseDropped counts every malformed / unexpected byte", "[pr_c4]")
{
    midi::Parser p;
    int n = 0;
    const std::vector<std::uint8_t> stray {0x40, 0xF4, 0xF5, 0xF9, 0xFD, 0xF7};
    p.feed(stray, 0, [&](const midi::Message&) { ++n; });
    CHECK(n == 0);
    CHECK(p.parseDropped() == 6);
    CHECK(p.dropped() == 6);
    // A message cut short by a new status is dropped.
    const std::vector<std::uint8_t> cut {0x90, 60};
    p.feed(cut, 0, [&](const midi::Message&) {});
    CHECK(p.parseDropped() == 6); // not yet: the message is still open
    const std::vector<std::uint8_t> cut2 {0x80, 60, 0};
    p.feed(cut2, 0, [&](const midi::Message&) {});
    CHECK(p.parseDropped() == 7);
}

TEST_CASE("pr_c4.ports: the port's stats publish parseDropped for stray bytes", "[pr_c4]")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(1);
    REQUIRE(pm.attach(0, loop(sys, 1)).ok());
    const std::vector<std::uint8_t> stray {0x40, 0xF4};
    writeAll(*pm.port(0), stray);
    waitFor([&] { return pm.stats(0).parseDropped == 2; }, 2000 * kMs);
    const auto st = pm.stats(0);
    CHECK(st.bytesIn == stray.size());
    CHECK(st.parseDropped == 2);
}
