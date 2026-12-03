// NoteRouter + SourceBank (TRK-010/011/020, SEQ-011/015, PAD-001/004; ported from v1 test_router): frame order,
// choke groups with the 2 ms fade, GATE release at the event frame, sequencer events ignoring GATE, pad routing by
// pad mode, MIDI notes, Thru pass-through without an envelope, live-hit sink, ducks flags.
#include "NoteRig.h"

#include <catch_amalgamated.hpp>

#include <cmath>

using namespace notetest;

namespace
{
constexpr int kFade = 88; // 2 ms at 44.1 kHz (TrackVoice::fadeFrames)

float at(const Rig& r, int track, int block, int frame)
{
    return r.history[static_cast<std::size_t>(track)][static_cast<std::size_t>(block * kBlockFrames + frame)];
}

struct Sink final : LiveHitSink
{
    int hits = 0;
    NoteEvent last {};
    bool pitched = false;
    void onLiveHit(const NoteEvent& e, bool p) noexcept override
    {
        ++hits;
        last = e;
        pitched = p;
    }
};
} // namespace

TEST_CASE("notes.router: pad 5 in PLAY mode starts track 5 at the block's frame 0", "[notes]")
{
    TestBuffer buf(dc(20000));
    auto r = makeRig();
    r->src(4).setSample(buf.get());
    REQUIRE(r->router.pushLive(live(4, 100, 60, 4)));
    const auto active = r->block();
    CHECK(active == 1u << 4);
    CHECK(at(*r, 4, 0, 0) > 0.0f); // sounding from frame 0
    REQUIRE(r->router.blockEvents().size() == 1);
    const auto& e = r->router.blockEvents()[0];
    CHECK(e.track == 4);
    CHECK(e.frame == 0);
    CHECK(e.kind == NoteKind::On);
    CHECK(e.source == NoteSource::Pad);
    CHECK(e.ducks);
    CHECK((r->router.duckMask() & (1u << 4)) != 0);
    CHECK(r->src(4).voice().mainActive());
}

TEST_CASE("notes.router: events are applied in frame order (stable), whatever order they arrive in", "[notes]")
{
    auto r = makeRig();
    REQUIRE(r->router.push(Rig::event(3, NoteKind::On, 40)));
    REQUIRE(r->router.push(Rig::event(1, NoteKind::On, 5)));
    REQUIRE(r->router.push(Rig::event(2, NoteKind::On, 40)));
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
    r->block();
    const auto ev = r->router.blockEvents();
    REQUIRE(ev.size() == 4);
    CHECK(ev[0].track == 0);
    CHECK(ev[1].track == 1);
    CHECK(ev[2].track == 3); // same frame: arrival order kept
    CHECK(ev[3].track == 2);
    CHECK(r->router.duckFrame(3) == 40);
    // 64 per block, then refused (and counted).
    for (int i = 0; i < NoteRouter::kMaxEvents; ++i)
        REQUIRE(r->router.push(Rig::event(i & 15, NoteKind::On, 63 - i)));
    CHECK_FALSE(r->router.push(Rig::event(0, NoteKind::On, 0)));
    CHECK(r->router.dropped() == 1);
    r->block();
    for (std::size_t i = 1; i < r->router.blockEvents().size(); ++i)
        CHECK(r->router.blockEvents()[i - 1].frame <= r->router.blockEvents()[i].frame);
}

TEST_CASE("notes.router: choke group 1 on tracks 1-3 leaves exactly one sounding, with a 2 ms fade", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    for (int t = 0; t < 3; ++t)
    {
        r->src(t).setSample(buf.get());
        r->param(t, TrackField::ChokeGroup, 1.0f);
    }
    CHECK(r->router.chokeMask(0, 1) == 0b111);
    r->router.push(Rig::event(0, NoteKind::On, 0));
    r->blocks(2);
    const float level = at(*r, 0, 1, 10);
    REQUIRE(level > 0.0f);
    r->router.push(Rig::event(1, NoteKind::On, 10)); // block 2, frame 10
    r->blocks(3);
    CHECK(at(*r, 0, 2, 9) == Catch::Approx(level));          // untouched before the choke frame
    CHECK(at(*r, 0, 2, 10 + kFade / 2) < 0.75f * level);       // fading …
    CHECK(at(*r, 0, 2, 10 + kFade / 2) > 0.25f * level);       // … linearly, not cut
    CHECK(at(*r, 0, 3, 10 + kFade - kBlockFrames) == 0.0f);    // silent 2 ms after the choke
    CHECK(at(*r, 1, 2, 10) > 0.0f);                            // the new hit sounds from its frame
    CHECK(at(*r, 1, 2, 9) == 0.0f);
    r->router.push(Rig::event(2, NoteKind::On, 0));
    r->blocks(4);
    int sounding = 0;
    for (int t = 0; t < 3; ++t)
        sounding += r->src(t).voice().active() ? 1 : 0;
    CHECK(sounding == 1);
    CHECK(r->src(2).voice().mainActive());
    // A track outside the group keeps playing; group "--" chokes nothing.
    r->src(5).setSample(buf.get());
    r->router.push(Rig::event(5, NoteKind::On, 0));
    r->blocks(1);
    r->router.push(Rig::event(1, NoteKind::On, 0));
    r->blocks(4);
    CHECK(r->src(5).voice().mainActive());
    CHECK(r->src(1).voice().mainActive());
    CHECK_FALSE(r->src(2).voice().active());
    // Leaving the group removes the track from the mask.
    r->param(2, TrackField::ChokeGroup, 0.0f);
    CHECK(r->router.chokeMask(0, 1) == 0b011);
}

TEST_CASE("notes.router: GATE release enters the envelope's release at the event frame", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams p;
    p.release = 80; // ≈ 0.1 s
    r->env(0, p);
    r->param(0, TrackField::TriggerMode, 1.0f); // GATE
    REQUIRE(r->router.pushLive(live(0, 127, 60, 0)));
    r->blocks(3);
    const float held = at(*r, 0, 2, 63);
    REQUIRE(held > 0.0f);
    // Pad up arrives at frame 0 of the next block (live); a frame-accurate release (e.g. MIDI) at frame 20.
    r->router.push(Rig::event(0, NoteKind::Off, 20, NoteSource::Midi, 0));
    r->block();
    CHECK(at(*r, 0, 3, 19) == Catch::Approx(held));
    CHECK(at(*r, 0, 3, 20) <= held);
    CHECK(at(*r, 0, 3, 40) < held);
    CHECK(r->bank().stage(0) == engine::mod::AmpEnvStage::Release);
}

TEST_CASE("notes.router: a sequencer-sourced event ignores GATE (SEQ-015)", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams p;
    p.release = 80;
    r->env(0, p);
    r->param(0, TrackField::TriggerMode, 1.0f); // GATE
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    r->blocks(2);
    const float held = at(*r, 0, 1, 63);
    r->router.push(Rig::event(0, NoteKind::Off, 20, NoteSource::Pad, 0));
    r->block();
    CHECK(at(*r, 0, 2, 40) == Catch::Approx(held)); // One Shot: the hold (INFINITY) continues
    CHECK(r->bank().stage(0) == engine::mod::AmpEnvStage::Hold);
    // The same track's pad hit is gated.
    r->router.pushLive(live(0, 127, 60, 0));
    r->blocks(2);
    r->router.pushLive(live(0, 0, 60, 0));
    r->block();
    CHECK(r->bank().stage(0) == engine::mod::AmpEnvStage::Release);
}

TEST_CASE("notes.router: HALF restarts the envelope only on a sounding voice and never restarts the sample", "[notes]")
{
    TestBuffer buf(voicetest::ramp(100000, 0.0f, 1e-5f));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->router.push(Rig::event(1, NoteKind::Half, 0)); // idle track 2: nothing starts (SEQ-011)
    r->block();
    CHECK((r->active & 2u) == 0);
    r->router.push(Rig::event(0, NoteKind::On, 0));
    r->blocks(4);
    const auto before = r->src(0).voice().position();
    r->router.push(Rig::event(0, NoteKind::Half, 0));
    r->block();
    CHECK(r->src(0).voice().position() == before + kBlockFrames); // the sample continues
}

TEST_CASE("notes.router: pad modes route pad hits (PAD-001/004), releases follow their press", "[notes]")
{
    auto r = makeRig();
    Sink sink;
    r->router.setLiveHitSink(&sink);
    r->router.setSelected(6);

    r->router.setPadMode(PadMode::Track);
    r->router.pushLive(live(2, 100, 60, 2));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1); // TRACK: plays the pad's track, as PLAY (the first live hit)
    CHECK(r->router.blockEvents()[0].track == 2);
    r->router.pushLive(live(2, 0, 60, 2));
    r->block();
    r->router.setPadMode(PadMode::Mute);
    r->router.pushLive(live(2, 100, 60, 2));
    r->block();
    CHECK(r->router.blockEvents().empty()); // MUTE: no sound

    r->router.setPadMode(PadMode::Scale);
    r->param(6, TrackField::ScaleType, 1.0f);      // IONIAN (major) on the selected track
    r->router.pushLive(live(7, 90, 60, 7)); // pad 8 = degree 7 = the octave
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 6);
    CHECK(r->router.blockEvents()[0].semitones == 12);
    CHECK(sink.hits == 2);
    CHECK(sink.last.track == 6);
    CHECK(sink.pitched); // a SCALE pad: the recorder keeps its semitones

    // The mode changes while pad 8 is held: its release still goes to track 7 (index 6), with its pitch.
    r->router.setPadMode(PadMode::Play);
    r->router.pushLive(live(7, 0, 60, 7));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Off);
    CHECK(r->router.blockEvents()[0].track == 6);
    CHECK(sink.hits == 2); // releases are not live hits
    r->router.pushLive(live(7, 0, 60, 7)); // a second release (no press held): nothing
    r->block();
    CHECK(r->router.blockEvents().empty());

    r->router.setPadMode(PadMode::Slice);
    r->router.pushLive(live(3, 90, 60, 3));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 6); // SLICE plays the selected track (the slice lock picks the slice)

    r->router.setPadMode(PadMode::Play);
    r->router.setShift(true);
    r->router.pushLive(live(3, 90, 60, 3));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1); // SHIFT + pad pauses that track (A p.89), no new note
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Choke);
    CHECK(r->router.blockEvents()[0].track == 3);
}

TEST_CASE("notes.router: SCALE pads of a MIDI track play SET SCALE (MIDI) from its root over NOTE 1 (PAD-020)",
          "[notes]")
{
    auto r = makeRig();
    Sink sink;
    r->router.setLiveHitSink(&sink);
    r->router.setSelected(3);
    r->router.setPadMode(PadMode::Scale);
    r->param(3, TrackField::ScaleType, 1.0f);       // SET SCALE (Sample) IONIAN: not used by a MIDI track
    r->param(3, TrackField::Type, 2.0f);            // MIDI
    r->param(3, TrackField::MidiScaleType, 6.0f);   // AEOLIAN (C D Eb F G Ab Bb)
    r->param(3, TrackField::MidiScaleRoot, 62.0f);  // D4
    r->param(3, TrackField::MidiNote1, 60.0f);     // NOTE 1 = C4
    r->router.pushLive(live(2, 100, 60, 2)); // pad 3 = degree 2 = a minor third over the root: F4 (65)
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 3);
    CHECK(r->router.blockEvents()[0].semitones == 65 - 60); // NOTE 1 (C4) + 5 = F4; harmony notes follow
    CHECK(sink.pitched);

    r->param(3, TrackField::MidiScaleArea, 9.0f);   // AREA 9: pad 1 = degree 9 = an octave + a 3rd
    r->router.pushLive(live(0, 100, 60, 0));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].semitones == 62 + 12 + 3 - 60);

    r->param(3, TrackField::Type, 0.0f);            // back to SAMPLE: SET SCALE (Sample) again
    r->router.pushLive(live(7, 100, 60, 7)); // MAJOR, pad 8 = the octave
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].semitones == 12);
}

TEST_CASE("notes.router: SLICE pads are silent on a MIDI or AS-1 track (the manual: no SLICE mode there)",
          "[notes]")
{
    auto r = makeRig();
    r->router.setSelected(5);
    r->router.setPadMode(PadMode::Slice);
    for (const float type : {2.0f, 3.0f}) // MIDI, AS-1
    {
        r->param(5, TrackField::Type, type);
        r->router.pushLive(live(1, 100, 60, 1));
        r->block();
        CHECK(r->router.blockEvents().empty());
    }
    r->param(5, TrackField::Type, 0.0f); // a Sample track plays its slices
    r->router.pushLive(live(1, 100, 60, 1));
    r->block();
    CHECK(r->router.blockEvents().size() == 1);
}

TEST_CASE("notes.router: MIDI notes (pad -1) play their track; note offset and note off", "[notes]")
{
    auto r = makeRig();
    Sink sink;
    r->router.setLiveHitSink(&sink);
    r->router.pushLive(live(9, 80, 67, -1));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    const auto e = r->router.blockEvents()[0];
    CHECK(e.track == 9);
    CHECK(e.source == NoteSource::Midi);
    CHECK(e.semitones == 7);
    CHECK(e.velocity == 80);
    CHECK(sink.hits == 1);
    CHECK(sink.pitched); // a MIDI note: the recorder keeps its semitones
    r->router.pushLive(live(9, 0, 67, -1));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Off);
}

TEST_CASE("notes.router: muted tracks do not duck; mixer locks are applied per trigger", "[notes]")
{
    auto r = makeRig();
    engine::mix::StripParams sp;
    sp.mute = true;
    r->mixer.setStrip(0, 3, sp, 0);
    r->router.push(Rig::event(3, NoteKind::On, 0));
    r->router.push(Rig::event(4, NoteKind::On, 0));
    r->router.push(Rig::event(4, NoteKind::LockOnly, 1));
    r->block();
    const auto ev = r->router.blockEvents();
    REQUIRE(ev.size() == 3);
    CHECK_FALSE(ev[0].ducks);
    CHECK(ev[1].ducks);
    CHECK_FALSE(ev[2].ducks);
}

TEST_CASE("notes.source: Thru passes the input through bit-exactly with no envelope; type changes fade", "[notes]")
{
    auto r = makeRig();
    alignas(16) float inL[kBlockFrames], inR[kBlockFrames];
    for (int i = 0; i < kBlockFrames; ++i)
    {
        inL[i] = 0.3f * std::sin(0.1f * static_cast<float>(i));
        inR[i] = -0.2f;
    }
    r->param(2, TrackField::Type, 1.0f); // THRU
    r->block(inL, inR); // fade in (2 ms)
    r->block(inL, inR);
    r->block(inL, inR);
    REQUIRE((r->active & 4u) != 0);
    for (int i = 0; i < kBlockFrames; ++i)
    {
        REQUIRE(r->out[2].l[i] == inL[i]);
        REQUIRE(r->out[2].r[i] == inR[i]);
    }
    CHECK(r->bank().finished(2)); // no envelope runs on a Thru track
    // Triggers do not gate a Thru track.
    r->router.push(Rig::event(2, NoteKind::On, 0));
    r->block(inL, inR);
    CHECK(r->out[2].l[10] == inL[10]);
    // INPUT SOURCE L: the left channel on both sides.
    r->param(2, TrackField::Input, 1.0f);
    r->block(inL, inR);
    CHECK(r->out[2].r[5] == inL[5]);
    // Back to SAMPLE: the input fades out over 2 ms, then the track is silent.
    r->param(2, TrackField::Type, 0.0f);
    r->block(inL, inR);
    CHECK(std::fabs(r->out[2].l[63]) < std::fabs(inL[63]) + 1e-6f);
    r->block(inL, inR);
    r->block(inL, inR);
    CHECK((r->active & 4u) == 0);
}

TEST_CASE("notes.source: changing the type stops a sounding sample with a 2 ms fade (TRK-002)", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->router.push(Rig::event(0, NoteKind::On, 0));
    r->blocks(2);
    const float level = at(*r, 0, 1, 63);
    r->param(0, TrackField::Type, 2.0f); // MIDI
    r->blocks(2);
    CHECK(at(*r, 0, 2, 0) == Catch::Approx(level).epsilon(0.05));
    CHECK(at(*r, 0, 2, kFade / 2) < level);
    CHECK(at(*r, 0, 3, kFade - kBlockFrames) == 0.0f);
    CHECK_FALSE(r->src(0).voice().active());
    r->router.push(Rig::event(0, NoteKind::On, 0)); // MIDI track: no audio source
    r->block();
    CHECK((r->active & 1u) == 0);
}

TEST_CASE("notes.source: the voice ends with a non-looping sample, its envelope is reset", "[notes]")
{
    TestBuffer buf(dc(100));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->router.push(Rig::event(0, NoteKind::On, 0));
    r->blocks(4);
    CHECK_FALSE(r->src(0).voice().active());
    CHECK(r->bank().finished(0));
    CHECK((r->active & 1u) == 0);
}

TEST_CASE("notes.router: MUTE MODE STOP STEPS skips a muted track's steps; pads still sound", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mix::StripParams muted;
    muted.mute = true;
    r->mixer.setStrip(0, 0, muted, 0);
    // STOP SOUND (default): the step starts the voice (the mixer's gate silences the strip).
    CHECK_FALSE(r->mixer.stepsMuted(0));
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    CHECK((r->block() & 1u) != 0);
    r->src(0).choke(0);
    r->blocks(4);
    // STOP STEPS (this track's own mode): the muted track's sequencer step does nothing; a pad hit on it plays, and
    // its strip stays open.
    muted.stopSteps = true;
    r->mixer.setStrip(0, 0, muted, 0);
    CHECK(r->mixer.stepsMuted(0));
    CHECK_FALSE(r->mixer.stepsMuted(1));
    CHECK((r->mixer.audibleMask() & 1u) != 0);
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    CHECK((r->block() & 1u) == 0);
    r->router.pushLive(live(0, 127, 60, 0));
    CHECK((r->block() & 1u) != 0);
    // Unmuted: the steps play again.
    engine::mix::StripParams open;
    open.stopSteps = true;
    r->mixer.setStrip(0, 0, open, 0);
    CHECK_FALSE(r->mixer.stepsMuted(0));
}

// The pad-flash feed (PlayheadFeed::trackHits): every Full / Half trigger a track takes counts, from any source; a
// release, a lock-only event and a muted track's skipped step (STOP STEPS) do not.
TEST_CASE("notes.router: hits(t) counts each track's applied hits for the pad flashes", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->src(1).setSample(buf.get());
    CHECK(r->router.hits(0) == 0);
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    r->router.push(Rig::event(0, NoteKind::Half, 32, NoteSource::Sequencer));
    r->router.push(Rig::event(1, NoteKind::LockOnly, 10, NoteSource::Sequencer));
    r->block();
    CHECK(r->router.hits(0) == 2);
    CHECK(r->router.hits(1) == 0);
    REQUIRE(r->router.pushLive(live(1, 100, 60, 1))); // a pad
    r->block();
    CHECK(r->router.hits(1) == 1);
    REQUIRE(r->router.pushLive(live(1, 0, 60, 1))); // its release
    r->block();
    CHECK(r->router.hits(1) == 1);
    engine::mix::StripParams muted;
    muted.mute = true;
    muted.stopSteps = true; // STOP STEPS: the step is skipped
    r->mixer.setStrip(0, 0, muted, 0);
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    r->block();
    CHECK(r->router.hits(0) == 2);
}

TEST_CASE("mixer: MUTE MODE is per track — STOP SOUND and STOP STEPS tracks side by side, under mute and solo",
          "[notes][mixer]")
{
    engine::mix::Mixer m;
    engine::mix::StripParams sound, steps;
    steps.stopSteps = true;
    // Track 1 STOP SOUND muted: gated, steps run. Track 2 STOP STEPS muted: open, steps skipped.
    sound.mute = steps.mute = true;
    m.setStrip(0, 0, sound, 0);
    m.setStrip(0, 1, steps, 0);
    CHECK((m.audibleMask() & 0b11u) == 0b10u);
    CHECK_FALSE(m.stepsMuted(0));
    CHECK(m.stepsMuted(1));
    // Unmuted, track 3 soloed: track 1 (STOP SOUND) gated, track 2 (STOP STEPS) sounds with its steps skipped.
    sound.mute = steps.mute = false;
    m.setStrip(0, 0, sound, 0);
    m.setStrip(0, 1, steps, 0);
    engine::mix::StripParams solo;
    solo.solo = true;
    m.setStrip(0, 2, solo, 0);
    CHECK((m.audibleMask() & 0b111u) == 0b110u);
    CHECK_FALSE(m.stepsMuted(0));
    CHECK(m.stepsMuted(1));
    CHECK_FALSE(m.stepsMuted(2));
}

TEST_CASE("notes.router: NoteKind::Pressure normalizes [0..1] and preserves heldPads_ across pressure == 0",
          "[notes][pressure]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(3).setSample(buf.get());
    r->param(3, TrackField::TriggerMode, 0.0f); // GATE

    auto press = live(3, 100, 60, 3);
    REQUIRE(r->router.pushLive(press));
    REQUIRE((r->block() & (1u << 3)) != 0);
    const auto onId = r->router.blockEvents()[0].noteId;

    // Pressure > 0 and Pressure == 0 emit normalized [0..1] NoteKind::Pressure on the held note's track & noteId.
    auto pHi = live(3, 127, 60, 3);
    pHi.kind = NoteKind::Pressure;
    REQUIRE(r->router.pushLive(pHi));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Pressure);
    CHECK(r->router.blockEvents()[0].track == 3);
    CHECK(r->router.blockEvents()[0].noteId == onId);
    CHECK(r->router.blockEvents()[0].value == Catch::Approx(1.0f));

    auto pZero = live(3, 0, 60, 3);
    pZero.kind = NoteKind::Pressure;
    REQUIRE(r->router.pushLive(pZero));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Pressure);
    CHECK(r->router.blockEvents()[0].noteId == onId);
    CHECK(r->router.blockEvents()[0].value == Catch::Approx(0.0f));

    // Because heldPads_ was preserved across pressure == 0, the later Off still releases the gated note.
    REQUIRE(r->router.pushLive(live(3, 0, 60, 3)));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Off);
    CHECK(r->router.blockEvents()[0].noteId == onId);

    // MUTE mode suppresses pad pressure events.
    r->router.setPadMode(PadMode::Mute);
    auto pMute = live(3, 90, 60, 3);
    pMute.kind = NoteKind::Pressure;
    REQUIRE(r->router.pushLive(pMute));
    r->block();
    CHECK(r->router.blockEvents().empty());
}
