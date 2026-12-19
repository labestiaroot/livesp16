// PR-C4 pass 2: forensic executable unit tests for commit aa57a9f (writerDropped, pendingStart recovery,
// MidiHub pushOut without a writer, ClockFollower runTicks bound, OutScheduler burstTruncations).
#include "../midi/MidiRig.h"

#include "base/Limits.h"
#include "engine/midi_rt/ClockFollower.h"
#include "engine/midi_rt/MidiStage.h"
#include "engine/midi_rt/MidiWire.h"
#include "engine/midi_rt/OutScheduler.h"

#include <catch_amalgamated.hpp>

#include <cstdint>

using engine::midi_rt::ClockFollower;
using engine::midi_rt::MidiHub;
using engine::midi_rt::MidiOutEvent;
using engine::midi_rt::MidiStage;
using engine::midi_rt::OutScheduler;
using engine::midi_rt::SyncSource;
using miditest::Rig;

namespace
{
// A bare realtime/system byte on input `port`, due at the next block frame.
void rt(Rig& r, std::uint8_t b, int port = 0)
{
    r.in(r.frame() + 1, {b}, port);
}
} // namespace

TEST_CASE("pr_c4.writerDropped: MidiStage::stats().dropped includes the hub writer drops", "[pr_c4]")
{
    MidiStage stage;
    const auto s0 = stage.stats();
    CHECK(s0.dropped == 0);
    stage.hub().addWriterDropped(3);
    CHECK(stage.hub().writerDropped() == 3);
    const auto s = stage.stats();
    CHECK(s.dropped == 3);
    // The writer drops are part of the total, not instead of the other queues' drops.
    bool all = true;
    for (std::size_t i = 0; i < MidiHub::kInQueue; ++i)
        all = stage.hub().pushIn(0, engine::midi_rt::MidiInEvent {}) && all;
    CHECK(all);
    CHECK_FALSE(stage.hub().pushIn(0, engine::midi_rt::MidiInEvent {}));
    CHECK(stage.stats().dropped == 4); // 3 writer + 1 in-queue

}

TEST_CASE("pr_c4.pendingStart: an armed Start is abandoned after the clock-loss bound; a late tick cannot start the transport",
          "[pr_c4]")
{
    Rig r;
    r.midi().setSyncSource(SyncSource::DinMidi);
    r.blocks(1); // the DIN clock is followed
    rt(r, 0xFA); // arms pendingStart_ (Start), waiting for the first F8
    r.blocks(1); // the FA is processed: the transport must not start before its first tick
    CHECK_FALSE(r.e->transport().playing());
    r.blocks(400); // past kPendingStartTimeoutS (0.5 s = 22050 frames; 400 blocks = 25600 frames)
    rt(r, 0xF8); // a tick arriving long after the arm
    r.blocks(2);
    // The abandoned pendingStart_ must not start the transport on the late tick.
    CHECK_FALSE(r.e->transport().playing());
}

TEST_CASE("pr_c4.pendingStart: a tick within the bound starts the transport at the Start position", "[pr_c4]")
{
    Rig r;
    r.midi().setSyncSource(SyncSource::DinMidi);
    r.blocks(1);
    rt(r, 0xFA);
    r.blocks(1);
    rt(r, 0xF8);
    r.blocks(2);
    CHECK(r.e->transport().playing());
}

TEST_CASE("pr_c4.pushOut: no writer on the port returns false and does not inflate sent", "[pr_c4]")
{
    MidiHub hub;
    MidiOutEvent e;
    e.port = 2;
    e.size = 1;
    e.bytes = {0xF8, 0, 0};
    CHECK_FALSE(hub.pushOut(e)); // nobody writes port 2
    CHECK(hub.outputMask() == 0u);
    MidiOutEvent got;
    CHECK_FALSE(hub.popOut(2, got));
    OutScheduler sched;
    sched.attach(&hub);
    sched.reset();
    sched.beginBlock(0);
    sched.message(2, 0xF8, 0, 0, 1, 0);
    CHECK(sched.pendingCount() == 1);
    sched.endBlock();
    // The unqueued event is not sent (sent_ must not be inflated).
    CHECK(sched.sent() == 0);
    CHECK(sched.dropped() == 1);
    // Enabling the port's writer makes pushOut succeed.
    hub.setOutputMask(1u << 2);
    MidiOutEvent e2;
    e2.port = 2;
    e2.size = 1;
    e2.bytes = {0xF8, 0, 0};
    CHECK(hub.pushOut(e2));
}

TEST_CASE("pr_c4.clockFollower: runTicks counts since the last restart (the display's 24-tick bound)", "[pr_c4]")
{
    ClockFollower cf;
    cf.prepare(base::kEngineRate);
    CHECK(cf.ticks() == 0);
    CHECK(cf.runTicks() == 0);
    cf.onTick(0.0); // the first tick starts a run
    CHECK(cf.ticks() == 1);
    CHECK(cf.runTicks() == 1);
    const double period = 60.0 * base::kEngineRate / (24.0 * 120.0); // 120 BPM
    for (int i = 1; i < 24; ++i)
        cf.onTick(static_cast<double>(i) * period);
    CHECK(cf.ticks() == 24);
    CHECK(cf.runTicks() == 24);
    // A gap starts a new run: the lifetime count is past 24, the run is not (the display's bound is the run's).
    cf.onTick(24.0 * period + ClockFollower::kLostSeconds * base::kEngineRate);
    CHECK(cf.ticks() == 25);
    CHECK(cf.runTicks() == 1);
    cf.reset();
    CHECK(cf.ticks() == 0);
    CHECK(cf.runTicks() == 0);
    CHECK(cf.displayTempo() == 0.0);
}

TEST_CASE("pr_c4.outScheduler: a burst beyond kMaxBlockEvents is dropped and counted as a truncation", "[pr_c4]")
{
    OutScheduler sched;
    MidiHub hub;
    sched.attach(&hub);
    hub.setOutputMask(0xFF);
    sched.reset();
    sched.beginBlock(0);
    for (int i = 0; i < OutScheduler::kMaxBlockEvents; ++i)
        sched.message(0, 0xB0, 7, 0, 1, 0);
    CHECK(sched.pendingCount() == OutScheduler::kMaxBlockEvents);
    CHECK(sched.dropped() == 0);
    CHECK(sched.burstTruncations() == 0);
    sched.message(0, 0xB0, 8, 0, 1, 0); // the burst does not fit
    CHECK(sched.pendingCount() == OutScheduler::kMaxBlockEvents);
    CHECK(sched.dropped() == 1);
    CHECK(sched.burstTruncations() == 1);
}

TEST_CASE("pr_c4.midiStage stats: burstTruncations is exported from the block scheduler", "[pr_c4]")
{
    MidiStage stage;
    CHECK(stage.stats().burstTruncations == 0);
    // Drive the stage's own scheduler past its block bound (out() only has a const overload: the object is not const).
    auto& out = const_cast<OutScheduler&>(stage.out());
    out.reset();
    out.beginBlock(0);
    for (int i = 0; i < OutScheduler::kMaxBlockEvents + 1; ++i)
        out.message(0, 0xB0, 7, static_cast<std::uint8_t>(i & 0x7F), 3, 0);
    CHECK(out.burstTruncations() == 1);
    CHECK(stage.stats().burstTruncations == 1);
}
