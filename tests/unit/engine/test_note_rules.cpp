// NoteRouter rules new in v2 (plan §5.3, P0/P1 rows of the stock comparison): paired notes with noteIds (pads, a
// polyphonic MIDI map, late Offs), a muted track never chokes (A p.23), TOGGLE trigger mode, SHIFT + pad pause
// (A p.89), sequence transpose, SLICE pads through SlicePadLocks.
#include "NoteRig.h"

#include "engine/voice/SlicePadLocks.h"

#include <catch_amalgamated.hpp>

using namespace notetest;

namespace
{
const NoteEvent* find(const Rig& r, int track, NoteKind kind)
{
    for (const auto& e : r.router.blockEvents())
        if (e.track == track && e.kind == kind)
            return &e;
    return nullptr;
}
} // namespace

TEST_CASE("notes.ids: every On gets a fresh noteId; a pad's Off carries its press's id", "[notes]")
{
    auto r = makeRig();
    r->router.push(Rig::event(0, NoteKind::On, 0));
    r->router.push(Rig::event(1, NoteKind::On, 3));
    r->router.push(Rig::event(1, NoteKind::LockOnly, 4));
    r->block();
    const auto ev = r->router.blockEvents();
    REQUIRE(ev.size() == 3);
    CHECK(ev[0].noteId != kNoNote);
    CHECK(ev[1].noteId != kNoNote);
    CHECK(ev[0].noteId != ev[1].noteId);
    CHECK(ev[2].noteId == kNoNote); // lock-only events name no note
    // A producer's own id is kept.
    auto own = Rig::event(2, NoteKind::On, 0);
    own.noteId = r->router.newNoteId();
    r->router.push(own);
    r->block();
    CHECK(r->router.blockEvents()[0].noteId == own.noteId);
    // Pad press and lift: one id.
    r->router.pushLive(live(5, 100, 60, 5));
    r->block();
    const auto id = r->router.blockEvents()[0].noteId;
    r->router.pushLive(live(5, 0, 60, 5));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Off);
    CHECK(r->router.blockEvents()[0].noteId == id);
}

TEST_CASE("notes.ids: the late Off of an older note does not release a newer note of the track", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams p;
    p.release = 80; // ≈ 0.1 s: the release is still running a block later
    r->env(0, p);
    r->param(0, TrackField::TriggerMode, 1.0f); // GATE
    // MIDI notes 60 and 64 on track 1: the second On restarts the track; the Off of 60 must not end it.
    auto note = [](int key, int velocity) {
        LiveNote n;
        n.track = 0;
        n.key = static_cast<std::uint8_t>(key);
        n.velocity = static_cast<std::uint8_t>(velocity);
        return n;
    };
    r->router.pushLive(note(60, 100));
    r->block();
    r->router.pushLive(note(64, 100));
    r->block();
    r->router.pushLive(note(60, 0));
    r->blocks(2);
    CHECK(r->bank().stage(0) == engine::mod::AmpEnvStage::Hold);
    r->router.pushLive(note(64, 0));
    r->block();
    CHECK(r->bank().stage(0) == engine::mod::AmpEnvStage::Release);
}

TEST_CASE("notes.midi: note offs pair by port, channel and key; an unknown note off is consumed", "[notes]")
{
    auto r = makeRig();
    LiveNote a;
    a.track = 4;
    a.key = 62;
    a.velocity = 90;
    a.channel = 2;
    LiveNote b = a;
    b.channel = 3; // the same key on another channel: another note
    b.track = 5;
    r->router.pushLive(a);
    r->router.pushLive(b);
    r->block();
    REQUIRE(r->router.blockEvents().size() == 2);
    const auto idA = r->router.blockEvents()[0].noteId, idB = r->router.blockEvents()[1].noteId;
    CHECK(idA != idB);
    LiveNote offB = b;
    offB.velocity = 0;
    offB.track = 0; // the MIDI-in mapping may have changed: the note off goes where its note on went
    r->router.pushLive(offB);
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 5);
    CHECK(r->router.blockEvents()[0].noteId == idB);
    r->router.pushLive(offB); // already released
    r->block();
    CHECK(r->router.blockEvents().empty());
}

TEST_CASE("notes.choke: a muted track never chokes its group, in STOP SOUND and STOP STEPS mode (A p.23)", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    for (int t = 0; t < 2; ++t)
    {
        r->src(t).setSample(buf.get());
        r->param(t, TrackField::ChokeGroup, 1.0f);
    }
    for (const bool stopSteps : {false, true})
    {
        INFO("STOP STEPS " << stopSteps);
        engine::mix::StripParams open, muted;
        open.stopSteps = muted.stopSteps = stopSteps;
        muted.mute = true;
        r->mixer.setStrip(0, 1, open, 0);
        r->mixer.setStrip(0, 0, open, 0);
        r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Pad));
        r->blocks(2);
        REQUIRE(r->src(0).voice().mainActive());
        // Track 2 muted: its pad hit plays (STOP STEPS) or plays gated (STOP SOUND), but track 1 keeps sounding.
        r->mixer.setStrip(0, 1, muted, 0);
        r->router.push(Rig::event(1, NoteKind::On, 0, NoteSource::Pad));
        r->blocks(3);
        CHECK(r->src(0).voice().mainActive());
        CHECK(r->src(1).voice().mainActive());
        // Unmuted, the same hit chokes track 1.
        r->mixer.setStrip(0, 1, open, 0);
        r->router.push(Rig::event(1, NoteKind::On, 0, NoteSource::Pad));
        r->blocks(3);
        CHECK_FALSE(r->src(0).voice().active());
        r->src(1).choke(0);
        r->blocks(3);
    }
}

TEST_CASE("notes.toggle: the first press starts a gated note, the next press releases it, lifts do nothing",
          "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(3).setSample(buf.get());
    r->param(3, TrackField::TriggerMode, 2.0f); // TOGGLE
    r->router.pushLive(live(3, 100, 60, 3));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].gate);
    const auto id = r->router.blockEvents()[0].noteId;
    CHECK(r->router.latched(3) == id);
    r->router.pushLive(live(3, 0, 60, 3)); // the lift: nothing
    r->blocks(3);
    CHECK(r->bank().stage(3) == engine::mod::AmpEnvStage::Hold);
    r->router.pushLive(live(3, 100, 60, 3)); // the second press: the latched note's Off
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Off);
    CHECK(r->router.blockEvents()[0].noteId == id);
    CHECK(r->router.latched(3) == kNoNote);
    r->router.pushLive(live(3, 0, 60, 3));
    r->blocks(2);
    CHECK(r->bank().finished(3));
    // A latch ends with the scene (its Off is sent) and when the track falls silent.
    r->router.pushLive(live(3, 100, 60, 3));
    r->block();
    REQUIRE(r->router.latched(3) != kNoNote);
    r->router.setScene(1);
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Off);
    r->router.setScene(0);
    r->param(3, TrackField::TriggerMode, 2.0f);
    r->router.pushLive(live(3, 100, 60, 3));
    r->block();
    r->router.trackSilent(3);
    CHECK(r->router.latched(3) == kNoNote);
}

TEST_CASE("notes.gate: GATE live notes are gated, ONE SHOT ones and sequencer steps are not, a lock overrides",
          "[notes]")
{
    auto r = makeRig();
    r->param(0, TrackField::TriggerMode, 1.0f); // GATE
    r->router.pushLive(live(0, 100, 60, 0));
    r->router.push(Rig::event(0, NoteKind::On, 10, NoteSource::Sequencer));
    r->router.pushLive(live(1, 100, 60, 1)); // ONE SHOT track
    r->block();
    REQUIRE(r->router.blockEvents().size() == 3);
    CHECK(find(*r, 0, NoteKind::On)->gate);
    CHECK_FALSE(r->router.blockEvents()[1].gate);
    CHECK_FALSE(find(*r, 1, NoteKind::On)->gate);
    float values[engine::voice::SlicePadLocks::kSlots] {};
    values[kLockSlotTriggerMode] = 0.0f; // the step locks ONE SHOT
    LockSet locks;
    locks.mask = std::uint64_t {1} << kLockSlotTriggerMode;
    locks.values = values;
    auto e = Rig::event(0, NoteKind::On, 0, NoteSource::Midi);
    e.locks = &locks;
    r->router.push(e);
    r->block();
    CHECK_FALSE(r->router.blockEvents()[0].gate);
}

TEST_CASE("notes.shift: SHIFT + pad pauses the pad's track (PLAY, TRACK) or the selected one (SLICE, SCALE); "
          "MUTE mode leaves it to the surface",
          "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(2).setSample(buf.get());
    r->router.push(Rig::event(2, NoteKind::On, 0));
    r->blocks(2);
    REQUIRE(r->src(2).voice().mainActive());
    r->router.setShift(true);
    r->router.pushLive(live(2, 100, 60, 2));
    r->blocks(3);
    CHECK_FALSE(r->src(2).voice().active());
    r->router.pushLive(live(2, 0, 60, 2)); // its lift: nothing
    r->block();
    CHECK(r->router.blockEvents().empty());
    r->router.setPadMode(PadMode::Scale);
    r->router.setSelected(9);
    r->router.pushLive(live(4, 100, 60, 4));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 9);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Choke);
    r->router.setPadMode(PadMode::Track);
    r->router.pushLive(live(4, 100, 60, 4));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 4);
    r->router.setPadMode(PadMode::Mute);
    r->router.pushLive(live(4, 100, 60, 4));
    r->block();
    CHECK(r->router.blockEvents().empty());
}

TEST_CASE("notes.transpose: seq.transpose moves the track's sequencer notes, not its live notes", "[notes]")
{
    auto r = makeRig();
    r->router.setTrackParam(0, 6, trackFieldOf(params::ParamId::SeqTranspose), -5.0f);
    auto step = Rig::event(6, NoteKind::On, 0, NoteSource::Sequencer);
    step.semitones = 2;
    r->router.push(step);
    r->router.pushLive(live(6, 100, 60, 6));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 2);
    CHECK(r->router.blockEvents()[0].semitones == -3);
    CHECK(r->router.blockEvents()[1].semitones == 0);
}

TEST_CASE("notes.plugin: PITCH lock rounds to semitones + SEQ TRANSPOSE on PLUGIN tracks; SAMPLE tracks unaffected",
          "[notes][plugin][d1.8]")
{
    auto r = makeRig();
    r->param(5, TrackField::Type, static_cast<float>(TrackType::Plugin));
    r->router.setTrackParam(0, 5, trackFieldOf(params::ParamId::SeqTranspose), 2.0f);

    std::array<float, model::kLockSlotCount> v1 {}, v2 {}, v3 {};
    v1[static_cast<std::size_t>(kLockSlotPitch)] = 6.4f;  // rounds to +6 (+2 transpose = +8)
    v2[static_cast<std::size_t>(kLockSlotPitch)] = 6.6f;  // rounds to +7 (+2 transpose = +9)
    v3[static_cast<std::size_t>(kLockSlotPitch)] = -2.6f; // rounds to -3 (+2 transpose = -1)
    const LockSet p1 {std::uint64_t {1} << kLockSlotPitch, v1.data()};
    const LockSet p2 {std::uint64_t {1} << kLockSlotPitch, v2.data()};
    const LockSet p3 {std::uint64_t {1} << kLockSlotPitch, v3.data()};

    auto s1 = Rig::event(5, NoteKind::On, 0, NoteSource::Sequencer);
    s1.locks = &p1;
    auto s2 = Rig::event(5, NoteKind::On, 1, NoteSource::Sequencer);
    s2.locks = &p2;
    auto s3 = Rig::event(5, NoteKind::On, 2, NoteSource::Sequencer);
    s3.locks = &p3;
    r->router.push(s1);
    r->router.push(s2);
    r->router.push(s3);
    r->router.push(Rig::event(5, NoteKind::On, 3, NoteSource::Sequencer)); // no PITCH lock: transpose only (+2)
    auto sample = Rig::event(6, NoteKind::On, 4, NoteSource::Sequencer);
    sample.locks = &p1;
    r->router.push(sample);

    r->block();
    const auto ev = r->router.blockEvents();
    REQUIRE(ev.size() == 5);
    CHECK(ev[0].semitones == 8);
    CHECK(ev[1].semitones == 9);
    CHECK(ev[2].semitones == -1);
    CHECK(ev[3].semitones == 2);
    CHECK(ev[4].semitones == 0); // a sample voice reads the PITCH lock itself
}

TEST_CASE("notes.plugin: NOTE_OFF tracks On semitones across 100 concurrent Multi-Rack gated notes (kStepNotes=256) and "
          "clears on AllOff/Choke",
          "[notes][plugin][multirack][d1.8]")
{
    auto r = makeRig();
    // Configure PLUGIN tracks across 10 Racks x 10 Tracks = 100 concurrent gated notes (> 64!).
    for (int rack = 0; rack < 10; ++rack)
        for (int track = 0; track < 10; ++track)
        {
            r->router.setTrackParam(rack, track, TrackField::Type, static_cast<float>(TrackType::Plugin));
            r->router.setTrackParam(rack, track, TrackField::Transpose, static_cast<float>((rack - 5) * 2 + track));
        }

    // Push 100 concurrent Sequencer NoteOn events across 10 Racks (2 blocks of 50 so kMaxEvents is never exceeded).
    for (int i = 0; i < 100; ++i)
    {
        const int rack = i / 10;
        const int track = i % 10;
        auto on = Rig::event(track, NoteKind::On, i % 50, NoteSource::Sequencer);
        on.rack = static_cast<std::uint8_t>(rack);
        on.noteId = 1000 + i;
        r->router.push(on);
        if (i == 49 || i == 99)
        {
            r->block();
            REQUIRE(r->router.blockEvents().size() == 50);
        }
    }

    // Now release all 100 notes: every single NoteOff must carry its exact On semitones (zero eviction past 64!).
    for (int i = 0; i < 100; ++i)
    {
        const int rack = i / 10;
        const int track = i % 10;
        auto off = Rig::event(track, NoteKind::Off, i % 50, NoteSource::Sequencer);
        off.rack = static_cast<std::uint8_t>(rack);
        off.noteId = 1000 + i;
        r->router.push(off);
        if (i == 49 || i == 99)
        {
            r->block();
            const auto ev = r->router.blockEvents();
            REQUIRE(ev.size() == 50);
            const int base = (i == 49) ? 0 : 50;
            for (int k = 0; k < 50; ++k)
            {
                const int idx = base + k;
                const int expectedSemi = ((idx / 10) - 5) * 2 + (idx % 10);
                INFO("note index " << idx << " rack " << (idx / 10) << " track " << (idx % 10));
                CHECK(ev[static_cast<std::size_t>(k)].semitones == expectedSemi);
            }
        }
    }

    // Stray Off without remembered On keeps semitones == 0.
    auto stray = Rig::event(0, NoteKind::Off, 0, NoteSource::Sequencer);
    stray.noteId = 9999;
    r->router.push(stray);
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].semitones == 0);

    // AllOff and Choke clear remembered step notes on that (rack, track) without affecting other tracks.
    for (const NoteKind clearKind : {NoteKind::AllOff, NoteKind::Choke})
    {
        auto onA = Rig::event(1, NoteKind::On, 0, NoteSource::Sequencer);
        onA.rack = 2;
        onA.noteId = 2001;
        auto onB = Rig::event(2, NoteKind::On, 1, NoteSource::Sequencer);
        onB.rack = 2;
        onB.noteId = 2002;
        r->router.push(onA);
        r->router.push(onB);
        r->block();

        auto clr = Rig::event(1, clearKind, 2, NoteSource::Sequencer);
        clr.rack = 2;
        r->router.push(clr);
        r->block();

        auto offA = Rig::event(1, NoteKind::Off, 3, NoteSource::Sequencer);
        offA.rack = 2;
        offA.noteId = 2001;
        auto offB = Rig::event(2, NoteKind::Off, 4, NoteSource::Sequencer);
        offB.rack = 2;
        offB.noteId = 2002;
        r->router.push(offA);
        r->router.push(offB);
        r->block();
        const auto ev = r->router.blockEvents();
        REQUIRE(ev.size() == 2);
        CHECK(ev[0].semitones == 0);  // cleared by AllOff/Choke
        CHECK(ev[1].semitones == -4); // rack 2, track 2: (2 - 5)*2 + 2 = -4 preserved
    }
}

TEST_CASE("notes.slice: SLICE pads carry their slice as a lock; the lock banks flip per block", "[notes]")
{
    TestBuffer buf(dc(16000));
    auto r = makeRig();
    engine::voice::SlicePadLocks pads;
    r->router.setSlicePads(&pads);
    r->src(7).setSample(buf.get());
    r->router.setSelected(7);
    r->router.setPadMode(PadMode::Slice);
    r->router.pushLive(live(3, 100, 60, 3));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    const auto* locks = r->router.blockEvents()[0].locks;
    REQUIRE(locks != nullptr);
    float slice = -1.0f;
    REQUIRE(locks->get(engine::voice::kLockSlotSlice, slice));
    CHECK(slice == 3.0f);
    CHECK(r->src(7).playingSlice() == 3);
    r->router.pushLive(live(5, 100, 60, 5));
    r->block();
    float again = -1.0f;
    REQUIRE(locks->get(engine::voice::kLockSlotSlice, again)); // block N's lock outlives block N + 1
    CHECK(again == 3.0f);
    CHECK(r->src(7).playingSlice() == 5);
}

TEST_CASE("notes.params: the router's catalogue rows map to their fields", "[notes][params]")
{
    using params::ParamId;
    CHECK(trackFieldOf(ParamId::TrackType) == TrackField::Type);
    CHECK(trackFieldOf(ParamId::TrackTriggerMode) == TrackField::TriggerMode);
    CHECK(trackFieldOf(ParamId::TrackChoke) == TrackField::ChokeGroup);
    CHECK(trackFieldOf(ParamId::TrackInput) == TrackField::Input);
    CHECK(trackFieldOf(ParamId::ScaleType) == TrackField::ScaleType);
    CHECK(trackFieldOf(ParamId::ScaleKey) == TrackField::KeyShift);
    CHECK(trackFieldOf(ParamId::ScaleWindow) == TrackField::ScaleArea);
    CHECK(trackFieldOf(ParamId::MidiScaleType) == TrackField::MidiScaleType);
    CHECK(trackFieldOf(ParamId::MidiScaleRoot) == TrackField::MidiScaleRoot);
    CHECK(trackFieldOf(ParamId::MidiScaleArea) == TrackField::MidiScaleArea);
    CHECK(trackFieldOf(ParamId::MidiNote) == TrackField::MidiNote1);
    CHECK(trackFieldOf(ParamId::SeqTranspose) == TrackField::Transpose);
    CHECK(trackFieldOf(ParamId::EnvAttack) == TrackField::Count);
    CHECK(params::spec(ParamId::TrackType).maxValue == static_cast<double>(TrackType::Plugin));
    CHECK(params::spec(ParamId::TrackTriggerMode).maxValue == static_cast<double>(TriggerMode::Toggle));
    CHECK(params::spec(ParamId::TrackChoke).maxValue == static_cast<double>(kChokeGroups));
    CHECK(params::spec(ParamId::TrackInput).maxValue == static_cast<double>(model::input::kCodeMax));
    CHECK(static_cast<int>(*params::spec(ParamId::TrackTriggerMode).lockSlot) == kLockSlotTriggerMode);
}

TEST_CASE("notes.issue54: multi-rack PLUGIN pitch lock on rack!=0 with transpose and Bend interleaving",
          "[notes][plugin][multirack][issue54]")
{
    // Rack 3, Plugin track, SCALE pad mode: a sequencer step's PITCH lock plays as semitones
    // plus SeqTranspose; the matching NoteOff inherits the exact semitones even with a
    // NoteKind::Bend interleaved; Sample tracks ignore the PITCH lock.
    auto r = makeRig();
    const int kRack = 3;
    const int kPlugTrack = 5;
    const int kSampleTrack = 6;

    r->router.setPadMode(PadMode::Scale);
    r->router.setSelected(kPlugTrack);
    r->router.setFocusedRack(kRack);
    r->router.setScene(kRack);
    // Plugin track at rack 3 with transpose +3.
    r->param(kPlugTrack, TrackField::Type, static_cast<float>(TrackType::Plugin), kRack);
    r->param(kPlugTrack, TrackField::Transpose, 3.0f, kRack);
    // Sample track at same rack (default Sample) with same transpose for contrast.
    r->param(kSampleTrack, TrackField::Type, static_cast<float>(TrackType::Sample), kRack);
    r->param(kSampleTrack, TrackField::Transpose, 3.0f, kRack);

    std::array<float, model::kLockSlotCount> plugValues {};
    plugValues[static_cast<std::size_t>(model::LockSlot::Pitch)] = 4.0f;
    const LockSet plugLocks {1ULL << static_cast<int>(model::LockSlot::Pitch), plugValues.data(), nullptr};

    const std::int32_t onId = r->router.newNoteId();
    auto on = Rig::event(kPlugTrack, NoteKind::On, 0, NoteSource::Sequencer, 100);
    on.rack = static_cast<std::uint8_t>(kRack);
    on.semitones = 2;
    on.noteId = onId;
    on.locks = &plugLocks;
    r->router.push(on);

    // Interleaved Bend on the same track/rack must not disturb the Off pairing.
    auto bend = Rig::event(kPlugTrack, NoteKind::Bend, 1, NoteSource::Sequencer, 0);
    bend.rack = static_cast<std::uint8_t>(kRack);
    bend.noteId = kNoNote;
    bend.value = 1.0f;
    r->router.push(bend);

    auto off = Rig::event(kPlugTrack, NoteKind::Off, 2, NoteSource::Sequencer, 0);
    off.rack = static_cast<std::uint8_t>(kRack);
    off.noteId = onId;
    off.semitones = 0; // producer sends 0; router restores the On semitones
    r->router.push(off);
    r->block();

    const auto evs = r->router.blockEvents();
    const NoteEvent* gotOn = nullptr;
    const NoteEvent* gotBend = nullptr;
    const NoteEvent* gotOff = nullptr;
    for (const auto& e : evs)
    {
        if (e.rack != kRack || e.track != kPlugTrack)
            continue;
        if (e.kind == NoteKind::On)
            gotOn = &e;
        else if (e.kind == NoteKind::Bend)
            gotBend = &e;
        else if (e.kind == NoteKind::Off)
            gotOff = &e;
    }
    REQUIRE(gotOn != nullptr);
    REQUIRE(gotBend != nullptr);
    REQUIRE(gotOff != nullptr);
    // 2 (step base) + 4 (PITCH lock rounded) + 3 (transpose) = 9.
    CHECK(gotOn->semitones == 9);
    CHECK(gotBend->value == Catch::Approx(1.0f));
    CHECK(gotOff->semitones == 9);
    CHECK(gotOff->noteId == onId);

    // Sample track: PITCH lock ignored, only transpose applies.
    std::array<float, model::kLockSlotCount> sampleValues {};
    sampleValues[static_cast<std::size_t>(model::LockSlot::Pitch)] = 4.0f;
    const LockSet sampleLocks {1ULL << static_cast<int>(model::LockSlot::Pitch), sampleValues.data(),
                                      nullptr};
    const std::int32_t sId = r->router.newNoteId();
    auto sOn = Rig::event(kSampleTrack, NoteKind::On, 4, NoteSource::Sequencer, 100);
    sOn.rack = static_cast<std::uint8_t>(kRack);
    sOn.semitones = 2;
    sOn.noteId = sId;
    sOn.locks = &sampleLocks;
    r->router.push(sOn);
    auto sOff = Rig::event(kSampleTrack, NoteKind::Off, 5, NoteSource::Sequencer, 0);
    sOff.rack = static_cast<std::uint8_t>(kRack);
    sOff.noteId = sId;
    sOff.semitones = 0;
    r->router.push(sOff);
    r->block();
    const NoteEvent* sGotOn = nullptr;
    const NoteEvent* sGotOff = nullptr;
    for (const auto& e : r->router.blockEvents())
    {
        if (e.rack != kRack || e.track != kSampleTrack)
            continue;
        if (e.kind == NoteKind::On)
            sGotOn = &e;
        else if (e.kind == NoteKind::Off)
            sGotOff = &e;
    }
    REQUIRE(sGotOn != nullptr);
    REQUIRE(sGotOff != nullptr);
    // Sample: 2 + 0 (lock ignored) + 3 (transpose) = 5.
    CHECK(sGotOn->semitones == 5);
    CHECK(sGotOff->semitones == 5);
}
