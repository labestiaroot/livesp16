// The MIDI settings through the engine bridge (EngineMsg ControlIds) and the bridge's PLAY rule under a followed
// clock (plan §9.3: with IN START/STOP on, only the clock's Start / Continue start the transport).
#include "MidiRig.h"
#include "engine/bridge/EngineBridge.h"

#include <catch_amalgamated.hpp>

using engine::bridge::ControlId;
using engine::midi_rt::Enable;
using engine::midi_rt::SyncSource;

TEST_CASE("bridge.midi: the MIDI ControlIds reach the MIDI stage")
{
    miditest::Rig r;
    engine::bridge::EngineBridge b(*r.e);
    b.control(ControlId::MidiInEnable, 0.0f, false, static_cast<int>(Enable::NoteCc));
    b.control(ControlId::MidiOutEnable, 0.0f, false, static_cast<int>(Enable::Clock));
    b.control(ControlId::MidiInChannel, 0.0f, false, 3);
    b.control(ControlId::MidiOutChannel, 12.0f, false, 3);
    b.control(ControlId::MidiSyncPorts, 0.0f, false, 2, 5);
    b.control(ControlId::MidiSyncSource, static_cast<float>(SyncSource::UsbMidi));
    b.control(ControlId::MidiUnitOutPorts, 6.0f);
    b.control(ControlId::MidiClockLoss, 1.0f);
    b.control(ControlId::MidiClockWhileStopped, 0.0f, true);
    b.control(ControlId::MidiCcResend, 1.0f);
    r.blocks(2);
    auto& m = r.midi();
    CHECK_FALSE(m.enabled(false, Enable::NoteCc));
    CHECK(m.enabled(false, Enable::Clock));
    CHECK_FALSE(m.enabled(true, Enable::Clock));
    CHECK(m.inChannel(3) == 0);
    CHECK(m.outChannel(3) == 12);
    CHECK(m.syncPort() == 5);
    CHECK(m.following());
    // Clock while stopped on port 1 and 2 only (unit ports 6), clock out off: nothing; on: free-running ticks.
    b.control(ControlId::MidiOutEnable, 0.0f, true, static_cast<int>(Enable::Clock));
    b.control(ControlId::MidiSyncSource, static_cast<float>(SyncSource::Internal));
    r.clear();
    r.blocks(static_cast<int>(0.5 * base::kEngineRate / engine::kBlockFrames));
    CHECK(r.sent(0xF8, 0).empty());
    CHECK_FALSE(r.sent(0xF8, 1).empty());
    CHECK_FALSE(r.sent(0xF8, 2).empty());
}

TEST_CASE("bridge.midi: under a followed clock with IN START/STOP, PLAY waits for the clock's Start")
{
    miditest::Rig r;
    engine::bridge::EngineBridge b(*r.e);
    b.control(ControlId::MidiSyncSource, static_cast<float>(SyncSource::DinMidi));
    r.blocks(1);
    REQUIRE(r.midi().clockStarts());
    const auto ignored = b.ignored();
    b.transport(engine::TransportCmd::Play);
    r.blocks(2);
    CHECK_FALSE(r.e->transport().playing());
    CHECK(b.ignored() == ignored + 1);
    // IN START/STOP off: the unit starts itself.
    b.control(ControlId::MidiInEnable, 0.0f, false, static_cast<int>(Enable::StartStop));
    r.blocks(1);
    b.transport(engine::TransportCmd::Play);
    r.blocks(2);
    CHECK(r.e->transport().playing());
    // STOP always stops.
    b.control(ControlId::MidiInEnable, 0.0f, true, static_cast<int>(Enable::StartStop));
    r.blocks(1);
    b.transport(engine::TransportCmd::Stop, 1.0);
    r.blocks(2);
    CHECK_FALSE(r.e->transport().playing());
}
