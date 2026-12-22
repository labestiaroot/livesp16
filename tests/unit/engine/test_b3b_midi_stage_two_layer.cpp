// PR-B3B Pass 2 QA: MidiStage / MidiInApply / MidiOutGen Two-Layer routing (BY RACK vs BY TRACK),
// per-(rack, track) and per-rack channels, OFF=0 TX skip, channel-change notes-off guards, and EngineBridge ControlIds.
#include "../midi/MidiRig.h"

#include "engine/bridge/EngineBridge.h"
#include "engine/midi_rt/MidiStage.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdint>

using engine::midi_rt::Enable;
using miditest::Rig;

TEST_CASE("b3b.midi_stage: BY RACK vs BY TRACK input note, pitched note, pitch bend & CC routing",
          "[engine][midi_rt][b3b]")
{
    Rig r;
    // Set Rack 0 Track 0..2 Sample, Rack 2 Track 0..2 Sample, Rack 5 Track 1 Thru.
    for (int t = 0; t < 3; ++t)
    {
        r.setType(t, model::TrackType::Sample, 0);
        r.setType(t, model::TrackType::Sample, 2);
    }
    r.setType(1, model::TrackType::Thru, 5);
    r.e->router().setFocusedRack(0);
    r.e->router().setSelected(1); // selected track = 1

    // Configure BY RACK: Rack 2 listens on CH 7 (index 6), Rack 5 listens on CH 10 (index 9).
    r.midi().setMapMode(false, 1u);
    CHECK(r.midi().mapMode(false) == 1u);
    r.midi().setInRackChannel(0, 0); // Rack 0 OFF
    r.midi().setInRackChannel(2, 7);
    r.midi().setInRackChannel(5, 10);
    CHECK(r.midi().inRackChannel(2) == 7);
    CHECK(r.midi().inRackChannel(5) == 10);

    // Note 2 on CH 7 (0x96) triggers Rack 2 Track 2 (even though focused rack is 0!).
    r.in(0, {0x96, 2, 100});
    r.blocks(2);
    const bool hitR2T2 = std::any_of(r.notes.begin(), r.notes.end(), [](const miditest::Heard& h)
                                     { return h.e.rack == 2 && h.e.track == 2 && h.e.velocity == 100; });
    CHECK(hitR2T2);

    // Pitched note 52 (E3, +4 semitones) on CH 7 triggers selected track (1) on Rack 2.
    r.clear();
    r.in(r.frame(), {0x96, 52, 90});
    r.blocks(2);
    const bool hitR2Pitched = std::any_of(r.notes.begin(), r.notes.end(), [](const miditest::Heard& h)
                                          { return h.e.rack == 2 && h.e.track == 1 && h.e.semitones == 4; });
    CHECK(hitR2Pitched);

    // CC 7 (volume) on CH 10 targets selected track (1) on Rack 5 (Thru).
    r.clear();
    r.in(r.frame(), {0xB9, 7, 64});
    r.blocks(2);
    CHECK(r.e->mixer().strip(5, 1).volume == 64);

    // CC 123 (All Notes Off) on CH 7 emits AllOff for Rack 2 Sample/Thru tracks.
    r.clear();
    r.in(r.frame(), {0xB6, 123, 0});
    r.blocks(2);
    const bool sawAllOffR2 = std::any_of(r.notes.begin(), r.notes.end(), [](const miditest::Heard& h)
                                         { return h.e.rack == 2 && h.e.kind == engine::notes::NoteKind::AllOff; });
    CHECK(sawAllOffR2);

    // Switch to BY TRACK (mapMode = 0): Rack 2 focused, Track 0 mapped to CH 12 (0x9B).
    r.midi().setMapMode(false, 0u);
    r.e->router().setFocusedRack(2);
    r.midi().setInRackTrackChannel(2, 0, 12);
    r.midi().setInRackTrackChannel(2, 1, 1); // move Track 1 off default so only Track 0 responds on CH 12
    CHECK(r.midi().inRackTrackChannel(2, 0) == 12);
    r.clear();
    r.in(r.frame(), {0x9B, 48, 110});
    r.blocks(2);
    const bool hitByTrackR2T0 = std::any_of(r.notes.begin(), r.notes.end(), [](const miditest::Heard& h)
                                            { return h.e.rack == 2 && h.e.track == 0 && h.e.velocity == 110; });
    CHECK(hitByTrackR2T0);

    // Legacy 1D setInChannel / setOutChannel mirror Rack 0 and clamp bounds.
    r.midi().setInChannel(0, -5);
    CHECK(r.midi().inChannel(0) == 0);
    CHECK(r.midi().inRackTrackChannel(0, 0) == 0);
    r.midi().setInChannel(0, 99);
    CHECK(r.midi().inChannel(0) == 16);
    CHECK(r.midi().inRackTrackChannel(0, 0) == 16);
    r.midi().setOutChannel(0, 0); // legacy 1D clamps OUT >= 1
    CHECK(r.midi().outChannel(0) == 1);
    CHECK(r.midi().outRackTrackChannel(0, 0) == 1);
}

TEST_CASE("b3b.midi_stage: BY RACK vs BY TRACK output routing, OFF=0 skip & EngineBridge control IDs",
          "[engine][midi_rt][b3b]")
{
    Rig r;
    r.setType(0, model::TrackType::Midi, 0);
    r.setType(0, model::TrackType::Midi, 3);
    r.e->router().setFocusedRack(0);
    r.midi().setEnable(true, Enable::NoteCc, true);
    r.midi().setUnitOutPorts(0x1u);

    engine::midi_rt::TxTrack tx{};
    tx.notes = {60, 0, 0, 0};
    tx.velocity = 100;
    tx.length = 1.0f;
    r.midi().setTrack(0, 0, tx);
    r.midi().setTrack(3, 0, tx);

    // BY TRACK: Rack 3 Track 0 -> CH 11 (status 0x9A).
    r.midi().setMapMode(true, 0u);
    r.midi().setOutRackTrackChannel(3, 0, 11);
    CHECK(r.midi().effectiveOutChannel(3, 0) == 11);

    engine::notes::NoteEvent n{};
    n.rack = 3;
    n.track = 0;
    n.velocity = 100;
    n.kind = engine::notes::NoteKind::On;
    n.source = engine::notes::NoteSource::Pad;
    r.e->router().push(n);
    r.blocks(2);
    auto notesOut = r.sent(0x90, 0);
    REQUIRE_FALSE(notesOut.empty());
    CHECK((notesOut.front().bytes[0] & 0x0F) == 10); // CH 11 zero-based

    // BY RACK: Rack 3 -> CH 5 (status 0x94), Rack 0 -> OFF (0, skipped!).
    r.clear();
    r.midi().setMapMode(true, 1u);
    r.midi().setOutRackChannel(3, 5);
    r.midi().setOutRackChannel(0, 0);
    CHECK(r.midi().effectiveOutChannel(3, 0) == 5);
    CHECK(r.midi().effectiveOutChannel(0, 0) == 0);

    r.e->router().push(n); // Rack 3 -> CH 5
    n.rack = 0;
    r.e->router().push(n); // Rack 0 -> OFF, must emit nothing
    r.blocks(2);
    notesOut = r.sent(0x90, 0);
    REQUIRE(notesOut.size() == 1);
    CHECK((notesOut.front().bytes[0] & 0x0F) == 4); // CH 5 zero-based

    // Changing outRackChannel while in BY RACK sends note-off cleanly without hanging.
    r.midi().setOutRackChannel(3, 8);
    r.blocks(1);
    const auto offs = r.sent(0x80, 0);
    CHECK_FALSE(offs.empty());

    // EngineBridge ControlIds propagate two-layer MIDI settings end-to-end.
    engine::bridge::EngineBridge bridge(*r.e);
    using Cid = engine::bridge::ControlId;
    REQUIRE(bridge.control(Cid::MidiInMapMode, 1.0f));
    REQUIRE(bridge.control(Cid::MidiOutMapMode, 0.0f));
    REQUIRE(bridge.control(Cid::MidiInRackChannel, 13.0f, false, 6));
    REQUIRE(bridge.control(Cid::MidiOutRackChannel, 14.0f, false, 6));
    REQUIRE(bridge.control(Cid::MidiInRackTrackChannel, 15.0f, false, 6, 4));
    REQUIRE(bridge.control(Cid::MidiOutRackTrackChannel, 0.0f, false, 6, 4));
    bridge.drain(*r.e);

    CHECK(r.midi().mapMode(false) == 1u);
    CHECK(r.midi().mapMode(true) == 0u);
    CHECK(r.midi().inRackChannel(6) == 13);
    CHECK(r.midi().outRackChannel(6) == 14);
    CHECK(r.midi().inRackTrackChannel(6, 4) == 15);
    CHECK(r.midi().outRackTrackChannel(6, 4) == 0);
}
