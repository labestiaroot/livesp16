// Wave 2B Regression Suite 2 (MIDI): P2-02 Writer oversized SysEx overflow recovery —
// verifies that exceeding kSysexBytes while a SysEx is open on the wire emits a closing 0xF7
// terminator, preserves the reserved 1-byte EOX slot, survives backpressure on the closing 0xF7,
// and never permanently wedges subsequent Note-On messages.
#include "MidiRig.h"
#include "midi/Writer.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace
{
using miditest::FakePort;

std::vector<std::uint8_t> wireBytes(const FakePort& port)
{
    std::vector<std::uint8_t> out;
    out.reserve(port.bytes.size());
    for (const auto& b : port.bytes)
        out.push_back(b.value);
    return out;
}

// A test MidiPort with a cumulative byte budget (decrements on every write; 0 = backpressure, -1 = unlimited).
class BudgetPort final : public hal::MidiPort
{
public:
    BudgetPort() { info_.output = true; }
    const hal::MidiPortInfo& info() const noexcept override { return info_; }
    int inputHandle() const noexcept override { return -1; }
    int read(std::span<std::uint8_t>, std::int64_t&) noexcept override { return 0; }
    int write(std::span<const std::uint8_t> b) noexcept override
    {
        if (budget == 0)
            return 0;
        const std::size_t n =
            budget < 0 ? b.size() : std::min<std::size_t>(b.size(), static_cast<std::size_t>(budget));
        for (std::size_t i = 0; i < n; ++i)
            bytes.push_back(b[i]);
        if (budget > 0)
            budget -= static_cast<int>(n);
        return static_cast<int>(n);
    }
    bool writeRealtime(std::uint8_t b) noexcept override
    {
        realtime.push_back(b);
        return true;
    }
    bool lost() const noexcept override { return false; }

    int budget = -1;
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint8_t> realtime;
    hal::MidiPortInfo info_;
};
} // namespace

TEST_CASE("audit-v1 P2-02: oversized SysEx overflow emits closing 0xF7 and does not wedge subsequent Note-On",
          "[midi][writer][audit-v1][p2-02]")
{
    midi::Writer writer;
    writer.configure({});
    FakePort port;

    // Chunk 1: > kSysexBytes/2 so Writer begins streaming it onto the wire (sysexEnd_ = sysexLen_).
    constexpr std::size_t kFirstChunk = midi::Writer::kSysexBytes / 2u + 32u;
    std::vector<std::uint8_t> chunk1(kFirstChunk, 0x11u);
    chunk1[0] = 0xF0u;
    REQUIRE(writer.pushSysex(chunk1, /*last=*/false, /*aborted=*/false));

    // Drain only 64 bytes onto the wire so 0xF0 has been transmitted (sysexOpen_ == true) while
    // (kFirstChunk - 64) bytes remain buffered in the ring.
    port.accept = 64;
    CHECK(writer.service(0, port) == 0);
    REQUIRE(port.bytes.size() == 64u);
    CHECK(port.bytes.front().value == 0xF0u);

    // Chunk 2 overflows kSysexBytes while SysEx is open on the wire: must fail, bump dropped(),
    // and arm overflow recovery (sysexForceClose_ = true).
    const std::vector<std::uint8_t> chunk2(midi::Writer::kSysexBytes / 2u + 128u, 0x22u);
    CHECK_FALSE(writer.pushSysex(chunk2, /*last=*/false, /*aborted=*/false));
    CHECK(writer.dropped() == 1u);

    // Queue a normal Note-On behind the overflowed SysEx.
    const std::array<std::uint8_t, 3> noteOn1 {0x90u, 60u, 100u};
    REQUIRE(writer.pushAt(100, noteOn1));

    // Unblock the port: remaining committed SysEx bytes drain, closing 0xF7 is emitted, and
    // Note-On immediately follows on the wire.
    port.accept = -1;
    CHECK(writer.service(100, port) == midi::Writer::kNever);
    CHECK(writer.empty());

    const auto wire = wireBytes(port);
    REQUIRE(wire.size() == kFirstChunk + 1u + noteOn1.size());
    CHECK(wire.front() == 0xF0u);
    CHECK(wire[kFirstChunk] == 0xF7u); // recovery EOX immediately before channel message
    CHECK(wire[kFirstChunk + 1u] == 0x90u);
    CHECK(wire[kFirstChunk + 2u] == 60u);
    CHECK(wire[kFirstChunk + 3u] == 100u);

    // A subsequent Note-On is also delivered normally (writer is completely unwedged).
    const std::array<std::uint8_t, 3> noteOn2 {0x90u, 64u, 110u};
    REQUIRE(writer.pushAt(200, noteOn2));
    CHECK(writer.service(200, port) == midi::Writer::kNever);
    CHECK(writer.empty());

    const auto wireAfter = wireBytes(port);
    REQUIRE(wireAfter.size() == wire.size() + noteOn2.size());
    CHECK(wireAfter[wireAfter.size() - 3u] == 0x90u);
    CHECK(wireAfter[wireAfter.size() - 2u] == 64u);
    CHECK(wireAfter[wireAfter.size() - 1u] == 110u);
}

TEST_CASE("audit-v1 P2-02: Writer reserves 1 byte for closing 0xF7 and survives backpressure on forced 0xF7",
          "[midi][writer][audit-v1][p2-02]")
{
    SECTION("kSysexBytes - 1 payload reserves the final slot for 0xF7 / abort")
    {
        midi::Writer writer;
        writer.configure({});
        FakePort port;

        std::vector<std::uint8_t> almostFull(midi::Writer::kSysexBytes - 1u, 0x33u);
        almostFull[0] = 0xF0u;
        REQUIRE(writer.pushSysex(almostFull, /*last=*/false, /*aborted=*/false));

        // Another non-closing byte cannot steal the reserved 0xF7 slot.
        const std::array<std::uint8_t, 1> extraPayload {0x44u};
        CHECK_FALSE(writer.pushSysex(extraPayload, /*last=*/false, /*aborted=*/false));
        CHECK(writer.dropped() == 1u);

        // An aborted close (empty chunk, aborted=true) succeeds using the reserved slot and appends 0xF7.
        REQUIRE(writer.pushSysex({}, /*last=*/true, /*aborted=*/true));

        const std::array<std::uint8_t, 3> noteOn {0x90u, 62u, 95u};
        REQUIRE(writer.pushAt(10, noteOn));
        CHECK(writer.service(10, port) == midi::Writer::kNever);
        CHECK(writer.empty());

        const auto wire = wireBytes(port);
        REQUIRE(wire.size() == midi::Writer::kSysexBytes + noteOn.size());
        CHECK(wire.front() == 0xF0u);
        CHECK(wire[midi::Writer::kSysexBytes - 1u] == 0xF7u);
        CHECK(wire[midi::Writer::kSysexBytes + 0u] == 0x90u);
        CHECK(wire[midi::Writer::kSysexBytes + 1u] == 62u);
        CHECK(wire[midi::Writer::kSysexBytes + 2u] == 95u);
    }

    SECTION("backpressure specifically on the forced 0xF7 keeps channel blocked until 0xF7 drains, then delivers Note-On")
    {
        midi::Writer writer;
        midi::Writer::Config cfg;
        cfg.realtimeQueue = true;
        writer.configure(cfg);
        BudgetPort port;

        constexpr std::size_t kFirst = midi::Writer::kSysexBytes / 2u + 16u;
        std::vector<std::uint8_t> chunk1(kFirst, 0x55u);
        chunk1[0] = 0xF0u;
        REQUIRE(writer.pushSysex(chunk1, /*last=*/false, /*aborted=*/false));

        // Write 16 bytes so 0xF0 is on the wire (sysexOpen_ == true).
        port.budget = 16;
        CHECK(writer.service(0, port) == 0);
        REQUIRE(port.bytes.size() == 16u);

        // Trigger overflow to arm sysexForceClose_.
        const std::vector<std::uint8_t> overflow(midi::Writer::kSysexBytes / 2u + 64u, 0x66u);
        CHECK_FALSE(writer.pushSysex(overflow, /*last=*/false, /*aborted=*/false));
        CHECK(writer.dropped() == 1u);

        // Queue a Note-On and a due realtime clock.
        const std::array<std::uint8_t, 3> noteOn {0x90u, 67u, 105u};
        const std::array<std::uint8_t, 1> clock {0xF8u};
        REQUIRE(writer.pushAt(10, noteOn));
        REQUIRE(writer.pushAt(10, clock));

        // Allow exact remaining SysEx bytes, leaving 0 budget when writeSysex tries to emit the forced 0xF7.
        port.budget = static_cast<int>(kFirst - 16u);
        CHECK(writer.service(10, port) == 10);
        CHECK(port.bytes.size() == kFirst);          // payload drained, 0xF7 still backpressured
        CHECK(port.realtime == std::vector<std::uint8_t>{0xF8u}); // realtime cut in
        CHECK(writer.backpressureRetries() >= 1u);
        CHECK_FALSE(writer.empty());                 // sysexForceClose_ + Note-On still pending

        // Now unblock the port: forced 0xF7 emits, followed immediately by Note-On.
        port.budget = -1;
        CHECK(writer.service(20, port) == midi::Writer::kNever);
        CHECK(writer.empty());
        REQUIRE(port.bytes.size() == kFirst + 1u + noteOn.size());
        CHECK(port.bytes[kFirst] == 0xF7u);
        CHECK(port.bytes[kFirst + 1u] == 0x90u);
        CHECK(port.bytes[kFirst + 2u] == 67u);
        CHECK(port.bytes[kFirst + 3u] == 105u);
    }

    SECTION("oversized single SysEx rejected before wire open emits no stray 0xF7 and does not wedge Note-On")
    {
        midi::Writer writer;
        writer.configure({});
        FakePort port;

        std::vector<std::uint8_t> huge(midi::Writer::kSysexBytes + 64u, 0x77u);
        huge[0] = 0xF0u;
        huge.back() = 0xF7u;
        CHECK_FALSE(writer.pushSysex(huge, /*last=*/true, /*aborted=*/false));
        CHECK(writer.dropped() == 1u);
        CHECK(writer.empty());

        const std::array<std::uint8_t, 3> noteOn {0x90u, 72u, 120u};
        REQUIRE(writer.pushAt(0, noteOn));
        CHECK(writer.service(0, port) == midi::Writer::kNever);
        CHECK(writer.empty());
        CHECK(wireBytes(port) == std::vector<std::uint8_t>{0x90u, 72u, 120u});
    }
}
