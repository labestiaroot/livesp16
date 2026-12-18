// PR-E3 Pass 2: forensic executable unit tests for commit ce99b65c (midi_rt hardening).
//
// OutScheduler overlapping pending-off removal, ownerless rack notes in rackNotesOff,
// half-open endBlock boundary + overdue clamp, InQueue kMaxDue overflow deferral +
// boundary clamping, and MidiStage leadNs parity between AudioBeatSync and ProDjLink grids.
#include "base/Limits.h"
#include "engine/Block.h"
#include "engine/midi_rt/InQueue.h"
#include "engine/midi_rt/MidiWire.h"
#include "engine/midi_rt/OutScheduler.h"

#include "../midi/MidiRig.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

using engine::midi_rt::AudioClock;
using engine::midi_rt::BeatGrid;
using engine::midi_rt::InQueue;
using engine::midi_rt::MidiHub;
using engine::midi_rt::MidiInEvent;
using engine::midi_rt::MidiOutEvent;
using engine::midi_rt::OutScheduler;
using engine::midi_rt::SyncSource;
using engine::midi_rt::TimeAnchor;
using miditest::Rig;

namespace
{
constexpr int kPort = 0;
constexpr int kCh = 0;
constexpr int kVel = 100;
} // namespace

TEST_CASE("e3.outsched: overlapping (port,ch,note) different-owner pending-off removal", "[engine][midi_rt][e3]")
{
    OutScheduler sched;
    MidiHub hub;
    sched.attach(&hub);
    hub.setOutputMask(0xFF);
    sched.reset();
    sched.beginBlock(0);

    const int ownerA = 7, ownerB = 9;
    const int note = 60;
    // Trigger a sounding note from owner A on rack 0.
    sched.note(kPort, kCh, note, kVel, 0, 10, ownerA, 0);
    // Overlap/retrigger from owner B on rack 0: removePendingOff must clear ALL matching pending offs.
    sched.note(kPort, kCh, note, kVel, 0, 10, ownerB, 0);

    CHECK(sched.sounding(kPort, kCh, note));

    // trackNotesOff(ownerA) must NOT kill owner B's note and must add no stale orphan off.
    const int eventsBefore = sched.pendingCount();
    sched.trackNotesOff(ownerA);
    CHECK(sched.sounding(kPort, kCh, note));
    CHECK(sched.pendingCount() == eventsBefore);

    sched.endBlock();
    CHECK_FALSE(sched.sounding(kPort, kCh, note));

    // Drain the hub: B's off was emitted (at least one NoteOff for the note).
    MidiOutEvent e;
    int offs = 0;
    while (hub.popOut(kPort, e))
        if ((e.bytes[0] & 0xF0) == 0x80 && e.bytes[1] == note)
            ++offs;
    CHECK(offs >= 1);
}

TEST_CASE("e3.outsched: rackNotesOff with ownerless and global notes", "[engine][midi_rt][e3]")
{
    OutScheduler sched;
    MidiHub hub;
    sched.attach(&hub);
    hub.setOutputMask(0xFF);
    sched.reset();
    sched.beginBlock(0);

    const int ownerlessNote = 60; // owner = -1, rack = 2
    const int globalNote = 61;    // owner = -1, rack = -1

    sched.note(kPort, kCh, ownerlessNote, kVel, 0, 10, -1, 2);
    sched.note(kPort, kCh, globalNote, kVel, 0, 10, -1, -1);

    CHECK(sched.sounding(kPort, kCh, ownerlessNote));
    CHECK(sched.sounding(kPort, kCh, globalNote));

    // rackNotesOff(2): the rack-2 ownerless note receives NoteOff immediately.
    sched.rackNotesOff(2);
    CHECK_FALSE(sched.sounding(kPort, kCh, ownerlessNote));
    // The rack -1 global note stays sounding.
    CHECK(sched.sounding(kPort, kCh, globalNote));

    // rackNotesOff(-1) is a safe no-op.
    const int before = sched.pendingCount();
    sched.rackNotesOff(-1);
    CHECK(sched.pendingCount() == before);
    CHECK(sched.sounding(kPort, kCh, globalNote));
}

TEST_CASE("e3.outsched: endBlock half-open boundary and overdue clamp", "[engine][midi_rt][e3]")
{
    // Part A: off landing exactly at blockStart + kBlockFrames is deferred, then emitted at frame 0 next block.
    {
        OutScheduler sched;
        MidiHub hub;
        sched.attach(&hub);
        hub.setOutputMask(0xFF);
        sched.reset();
        sched.beginBlock(0);

        const int note = 70;
        sched.note(kPort, kCh, note, kVel, 0, engine::kBlockFrames, -1, 0);

        sched.endBlock();
        // No NoteOff at frame == kBlockFrames in the current block.
        MidiOutEvent e;
        std::vector<MidiOutEvent> outs;
        while (hub.popOut(kPort, e))
            outs.push_back(e);
        for (const auto& ev : outs)
            if ((ev.bytes[0] & 0xF0) == 0x80 && ev.bytes[1] == note)
            {
                CHECK(ev.frame < engine::kBlockFrames);
                CHECK(ev.frame != engine::kBlockFrames);
            }
        CHECK(sched.sounding(kPort, kCh, note));

        // Next block: emitted at frame 0 (absolute blockStart).
        sched.beginBlock(engine::kBlockFrames);
        sched.endBlock();
        MidiOutEvent e2;
        bool found = false;
        int foundFrame = -1;
        while (hub.popOut(kPort, e2))
            if ((e2.bytes[0] & 0xF0) == 0x80 && e2.bytes[1] == note)
            {
                found = true;
                foundFrame = static_cast<int>(e2.frame);
            }
        CHECK(found);
        CHECK(foundFrame == engine::kBlockFrames);
        CHECK_FALSE(sched.sounding(kPort, kCh, note));
    }

    // Part B: overdue off (at < blockStart_) clamps cleanly to frame 0 (blockStart).
    {
        OutScheduler sched;
        MidiHub hub;
        sched.attach(&hub);
        hub.setOutputMask(0xFF);
        sched.reset();
        const int note = 71;
        sched.note(kPort, kCh, note, kVel, 0, 1, -1, 0); // pending off at frame 1
        sched.beginBlock(10); // now overdue
        sched.endBlock();

        MidiOutEvent e;
        bool found = false;
        int foundFrame = -1;
        while (hub.popOut(kPort, e))
            if ((e.bytes[0] & 0xF0) == 0x80 && e.bytes[1] == note)
            {
                found = true;
                foundFrame = static_cast<int>(e.frame);
            }
        CHECK(found);
        CHECK(foundFrame == 10);
    }
}

TEST_CASE("e3.inqueue: kMaxDue overflow deferral and boundaries", "[engine][midi_rt][e3]")
{
    MidiHub hub;
    AudioClock clock;
    clock.prepare(44100.0);
    InQueue q;
    q.prepare();

    // Feed 270 due events in a single block window.
    MidiInEvent ev{};
    for (int i = 0; i < 270; ++i)
        q.schedule(ev, 0.0);

    q.collect(hub, clock, 0, 0);
    CHECK(q.count() == InQueue::kMaxDue);
    for (int i = 0; i < q.count(); ++i)
    {
        CHECK(q.begin()[i].frame >= 0);
        CHECK(q.begin()[i].frame <= engine::kBlockFrames - 1);
    }
    CHECK(q.dropped() == 0);

    // Remaining 14 deferred cleanly to the next block (delivered, no silent drops).
    q.collect(hub, clock, engine::kBlockFrames, 0);
    CHECK(q.count() == 14);
    CHECK(q.late() == 14);
    CHECK(q.dropped() == 0);

    // Event at end - 0.5e-3 is deferred to the next block.
    {
        InQueue q2;
        q2.prepare();
        MidiInEvent e2{};
        q2.schedule(e2, static_cast<double>(engine::kBlockFrames) - 0.0005);
        q2.collect(hub, clock, 0, 0);
        CHECK(q2.count() == 0);
        CHECK(q2.dropped() == 0);
    }

    // Late event clamps to frame 0.
    {
        InQueue q3;
        q3.prepare();
        MidiInEvent e3{};
        q3.schedule(e3, -5.0);
        q3.collect(hub, clock, 0, 0);
        CHECK(q3.count() == 1);
        CHECK(q3.begin()[0].frame == 0);
        CHECK(q3.late() == 1);
    }
}

TEST_CASE("e3.midi: leadNs parity AudioBeatSync vs ProDjLink", "[engine][midi_rt][e3]")
{
    AudioClock clock;
    clock.prepare(base::kEngineRate);
    // Synthetic period with zero output latency -> non-zero anchor leadNs (2 periods).
    clock.period(0, 0, engine::kBlockFrames, 0);

    const auto anchor = clock.anchor();
    CHECK(anchor.leadNs != 0);

    const double beatFrame = 20000.0;
    const double leadFrames = static_cast<double>(anchor.leadNs) / anchor.nsPerFrame;

    // AudioBeatSync grid: beatFrame >= 0, names the frame itself.
    BeatGrid audioGrid{};
    audioGrid.valid = true;
    audioGrid.bpm = 128.0;
    audioGrid.beatFrame = beatFrame;
    audioGrid.mode = BeatGrid::Beat;

    // ProDjLink grid: beatNs with non-zero anchor leadNs, chosen for parity.
    BeatGrid pdjlGrid{};
    pdjlGrid.valid = true;
    pdjlGrid.bpm = 128.0;
    pdjlGrid.beatNs = static_cast<std::int64_t>(
        (beatFrame + leadFrames - static_cast<double>(anchor.frame)) * anchor.nsPerFrame + static_cast<double>(anchor.ns));
    pdjlGrid.mode = BeatGrid::Beat;

    const double pdjlBeatFrame = clock.frameOf(pdjlGrid.beatNs) - leadFrames;
    CHECK(std::fabs(pdjlBeatFrame - audioGrid.beatFrame) < 1e-3);

    // Integration: both grids steer the transport into alignment.
    Rig rPdjl;
    rPdjl.midi().setSyncSource(SyncSource::ProDjLink);
    rPdjl.play(120.0);
    rPdjl.blocks(5);
    rPdjl.midi().setBeatGrid(pdjlGrid);

    Rig rAudio;
    rAudio.midi().setSyncSource(SyncSource::AudioIn);
    rAudio.play(120.0);
    rAudio.blocks(5);
    rAudio.midi().setAudioGrid(audioGrid);

    rPdjl.blocks(30);
    rAudio.blocks(30);

    CHECK(std::fabs(rPdjl.e->transport().ppq() - rAudio.e->transport().ppq()) < 0.1);
}
