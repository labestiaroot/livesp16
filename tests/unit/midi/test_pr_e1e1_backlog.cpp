// PR-E1E-1 P2-2: per-port MIDI writer backlog (DIN 20 ms vs USB 5 ms) and safe detach.
//
// PortManager::attach maps PortOptions::maxBacklogNs (0 = auto) through
// Writer::defaultMaxBacklogNs (20 ms for byte-rate DIN ports, 5 ms for USB) and
// detach() wakes every pollable handle and only joins joinable threads, so a
// double detach or a detach of a never-attached slot is a safe no-op.
#include "MidiRig.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "midi/PortManager.h"
#include "midi/Writer.h"
#include "platform/shared/midi/LoopbackMidi.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr std::int64_t kMs = 1'000'000;

std::unique_ptr<hal::MidiPort> loop(platform::shared::LoopbackMidiSystem& sys, int n)
{
    auto r = sys.open("loop:" + std::to_string(n));
    REQUIRE(r.ok());
    return std::move(r.value());
}

// Drains at most `count` hub input messages on `port` within `timeoutNs`.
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
} // namespace

TEST_CASE("writer: the default backlog is 20 ms DIN vs 5 ms USB", "[midi][writer]")
{
    CHECK(midi::Writer::kDinMaxBacklogNs == 20 * kMs);
    CHECK(midi::Writer::kUsbMaxBacklogNs == 5 * kMs);
    CHECK(midi::Writer::defaultMaxBacklogNs(midi::DinBudget::kDinBytesPerSecond) ==
          midi::Writer::kDinMaxBacklogNs);
    CHECK(midi::Writer::defaultMaxBacklogNs(0) == midi::Writer::kUsbMaxBacklogNs);
    CHECK(midi::Writer::defaultMaxBacklogNs(-1) == midi::Writer::kUsbMaxBacklogNs);
    CHECK(midi::Writer::kDinMaxBacklogNs > midi::Writer::kUsbMaxBacklogNs);
    // The stock config keeps the DIN default; 0 means "auto" at the PortManager layer.
    CHECK(midi::Writer::Config {}.maxBacklogNs == midi::Writer::kDinMaxBacklogNs);
    CHECK(midi::PortOptions {}.maxBacklogNs == 0);
}

TEST_CASE("writer: a DIN port bounds its burst, a USB port drains at once", "[midi][writer]")
{
    // DIN through the PortManager auto mapping: 20 ms ≈ 62 bytes ≈ 21 messages.
    midi::Writer din;
    midi::Writer::Config dinCfg;
    dinCfg.bytesPerSecond = midi::DinBudget::kDinBytesPerSecond;
    dinCfg.maxBacklogNs = midi::Writer::defaultMaxBacklogNs(dinCfg.bytesPerSecond);
    REQUIRE(dinCfg.maxBacklogNs == midi::Writer::kDinMaxBacklogNs);
    din.configure(dinCfg);
    for (int i = 0; i < 100; ++i)
    {
        const std::array<std::uint8_t, 3> msg {0x90, static_cast<std::uint8_t>(i), 100};
        REQUIRE(din.pushAt(0, msg));
    }
    miditest::FakePort dinPort;
    const std::int64_t next = din.service(0, dinPort);
    CHECK(dinPort.bytes.size() == 21 * 3);
    CHECK(next > 0);

    // USB through the PortManager auto mapping: no byte rate, no backlog bound.
    midi::Writer usb;
    midi::Writer::Config usbCfg;
    usbCfg.bytesPerSecond = 0;
    usbCfg.maxBacklogNs = midi::Writer::defaultMaxBacklogNs(usbCfg.bytesPerSecond);
    REQUIRE(usbCfg.maxBacklogNs == midi::Writer::kUsbMaxBacklogNs);
    usb.configure(usbCfg);
    for (int i = 0; i < 100; ++i)
    {
        const std::array<std::uint8_t, 3> msg {0x90, static_cast<std::uint8_t>(i), 100};
        REQUIRE(usb.pushAt(0, msg));
    }
    miditest::FakePort usbPort;
    CHECK(usb.service(0, usbPort) == midi::Writer::kNever);
    CHECK(usbPort.bytes.size() == 300);
    CHECK(usb.empty());
    CHECK(usb.written() == 100);
}

TEST_CASE("ports: detach is safe to repeat and re-attach carries on", "[midi][ports]")
{
    engine::midi_rt::MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(2);

    midi::PortOptions explicitBacklog;
    explicitBacklog.maxBacklogNs = 10 * kMs;
    REQUIRE(pm.attach(0, loop(sys, 1), explicitBacklog).ok());
    CHECK(pm.attached(0));
    pm.detach(0);
    CHECK_FALSE(pm.attached(0));
    pm.detach(0); // repeat: safe no-op (threads already joined)
    pm.detach(1); // never attached: safe no-op
    CHECK(hub.outputMask() == 0u);

    // Re-attaching the slot starts fresh threads on the same hub queues.
    REQUIRE(pm.attach(0, loop(sys, 2)).ok());
    CHECK(pm.attached(0));
    engine::midi_rt::TimeAnchor anchor; // invalid: due at once
    hub.publishAnchor(anchor);
    engine::midi_rt::MidiOutEvent out;
    out.frame = 0;
    out.port = 0;
    out.size = 3;
    out.bytes = {0xB0, 7, 42};
    REQUIRE(hub.pushOut(out));
    hub.signalOut(0);
    const auto got = collect(hub, 0, 1);
    REQUIRE(got.size() == 1);
    CHECK(got[0].bytes[2] == 42);
    pm.detach(0);
    CHECK_FALSE(pm.attached(0));
    CHECK(hub.outputMask() == 0u);
}
