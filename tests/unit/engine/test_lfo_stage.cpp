// The LFO stage and the engine's track sink (LFO-007/009/010, FX-084; ported from v1 test_lfo_matrix): restarts per
// MODE / TRIGGER ON (v2: PAD / STEP / PAD & STEP), bypass, destination changes, scenes, step locks, the SYNC table
// option, and the sink's pitch / envelope / strip destinations on top of their stored or locked base.
#include "NoteRig.h"

#include "base/rt/RealtimeContract.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "model/LfoLaw.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using engine::mod::LfoParams;
using engine::mod::LfoShape;
using engine::mod::ModKind;
using engine::mod::ModMatrix;
using engine::mod::ModSource;
using engine::mod::ModValue;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using params::ParamId;

namespace
{
NoteEvent event(NoteKind kind, NoteSource source, int frame = 10, const engine::notes::LockSet* locks = nullptr)
{
    NoteEvent e {};
    e.track = 0;
    e.velocity = 100;
    e.kind = kind;
    e.source = source;
    e.frame = static_cast<std::uint8_t>(frame);
    e.locks = locks;
    return e;
}
engine::BlockContext stopped()
{
    engine::BlockContext c {};
    c.bpm = 120.0;
    return c;
}
} // namespace

TEST_CASE("lfo.stage: fromModel takes the model's values; the destination is resolved by the caller", "[lfo]")
{
    model::Lfo l;
    l.speed = 200.0; // clamped to the knob
    l.depth = 90;
    l.phaseOffset = 300;
    l.shape = LfoShape::Square;
    l.triggerMode = model::LfoTriggerMode::OneShot;
    l.triggerOn = model::LfoTriggerOn::Both;
    l.sync = true;
    l.randomSeedCount = 7;
    l.bypass = true;
    const auto p = LfoParams::fromModel(l, ParamId::TrackPan);
    CHECK(p.speed == 127.0f);
    CHECK(p.depth == 90);
    CHECK(p.phase == 127);
    CHECK(p.shape == LfoShape::Square);
    CHECK(p.mode == model::LfoTriggerMode::OneShot);
    CHECK(p.triggerOn == model::LfoTriggerOn::Both);
    CHECK(p.sync);
    CHECK(p.randomStart == 7);
    CHECK(p.bypass);
    CHECK(p.destination == ParamId::TrackPan);
    const LfoParams d = LfoParams::fromModel(model::Lfo {}, engine::mod::kNoDest);
    CHECK(d == LfoParams {}); // the model's defaults are the stage's
}

TEST_CASE("lfo.stage: restarts per MODE / TRIGGER ON, bypass, destination changes, scenes, step locks", "[lfo]")
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(44100.0);
    ModMatrix m;
    m.prepare();
    const auto pitch = ParamId::PlaybackPitch, volume = ParamId::TrackVolume;
    LfoParams p;
    p.destination = pitch;
    p.shape = LfoShape::SawDown;
    p.depth = 127;
    p.speed = 127.0f; // 40 Hz
    p.mode = model::LfoTriggerMode::Retrigger;
    p.triggerOn = model::LfoTriggerOn::Pad;
    stage->setParams(0, 0, p);
    const auto ctx = stopped();
    {
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 10; ++b)
            stage->process(ctx, 0, {}, m);
    }
    REQUIRE(stage->appliedDestination(0) == pitch);
    CHECK(m.contribution(0, pitch, ModSource::Lfo) == stage->amount(0));
    const double before = stage->lfo(0).elapsed();
    CHECK(before > 0.5);

    // PAD: a sequencer step does not restart, a pad hit does.
    const NoteEvent step = event(NoteKind::On, NoteSource::Sequencer);
    const NoteEvent half = event(NoteKind::Half, NoteSource::Sequencer);
    const NoteEvent pad = event(NoteKind::On, NoteSource::Pad);
    const NoteEvent off = event(NoteKind::Off, NoteSource::Pad);
    stage->process(ctx, 0, {&step, 1}, m);
    CHECK(stage->lfo(0).elapsed() > before);
    stage->process(ctx, 0, {&off, 1}, m);
    CHECK(stage->lfo(0).elapsed() > before);
    stage->process(ctx, 0, {&pad, 1}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);
    CHECK(stage->lfo(0).rawValue() == 1.0f); // falling saw at phase offset 0
    // STEP: steps (Half included) restart, pads do not.
    p.triggerOn = model::LfoTriggerOn::Step;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    stage->process(ctx, 0, {&pad, 1}, m);
    CHECK(stage->lfo(0).elapsed() > 0.0);
    stage->process(ctx, 0, {&half, 1}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);
    // PAD & STEP: both.
    p.triggerOn = model::LfoTriggerOn::Both;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    stage->process(ctx, 0, {&pad, 1}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);
    stage->process(ctx, 0, {}, m);
    stage->process(ctx, 0, {&step, 1}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);
    // FREE: triggers never restart.
    p.mode = model::LfoTriggerMode::Free;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    stage->process(ctx, 0, {&pad, 1}, m);
    CHECK(stage->lfo(0).elapsed() > 0.0);
    // Transport start restarts every mode.
    auto start = ctx;
    start.startedThisBlock = true;
    start.playing = true;
    stage->process(start, 0, {}, m);
    CHECK(stage->lfo(0).elapsed() == 0.0);

    // Bypass, depth 0 and NONE clear the LFO's contribution; a new destination moves it.
    p.bypass = true;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    CHECK_FALSE(m.modulated(0, pitch));
    p.bypass = false;
    p.destination = volume;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    CHECK(m.modulated(0, volume));
    CHECK_FALSE(m.modulated(0, pitch));
    p.destination = engine::mod::kNoDest;
    stage->setParams(0, 0, p);
    stage->process(ctx, 0, {}, m);
    CHECK_FALSE(m.modulated(0, volume));
    CHECK(stage->appliedDestination(0) == engine::mod::kNoDest);
    // Another scene's values wait for that scene.
    LfoParams other = p;
    other.destination = volume;
    other.depth = 63;
    stage->setParams(3, 0, other);
    stage->process(ctx, 0, {}, m);
    CHECK_FALSE(m.modulated(0, volume));
    stage->process(ctx, 3, {}, m);
    CHECK(m.modulated(0, volume));

    // Step locks: depth locked to 0 on one step clears the contribution; the next step reverts it.
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<std::uint8_t> change(model::kLockSlotCount, 0);
    const int depthSlot = static_cast<int>(model::LockSlot::LfoDepth);
    const engine::notes::LockSet locks {1ull << depthSlot, values.data(), change.data()};
    const NoteEvent locked = event(NoteKind::On, NoteSource::Sequencer, 0, &locks);
    const NoteEvent plain = event(NoteKind::On, NoteSource::Sequencer, 0);
    stage->process(ctx, 3, {&locked, 1}, m);
    CHECK(stage->lfo(0).depth() == 0.0f);
    CHECK_FALSE(m.modulated(0, volume));
    NoteEvent ratchet = plain;
    ratchet.source = NoteSource::Retrigger; // repeats neither apply nor revert locks
    NoteEvent seqOff = plain;
    seqOff.kind = NoteKind::Off; // nor do the sequencer's paired Offs
    stage->process(ctx, 3, {&ratchet, 1}, m);
    stage->process(ctx, 3, {&seqOff, 1}, m);
    CHECK(stage->lfo(0).depth() == 0.0f);
    stage->process(ctx, 3, {&plain, 1}, m);
    CHECK(stage->lfo(0).depth() == model::lfo::depth01(63)); // the scene's stored depth again
    CHECK(m.modulated(0, volume));
    // Hold keeps the lock for the following steps.
    values[static_cast<std::size_t>(depthSlot)] = 127.0f;
    change[static_cast<std::size_t>(depthSlot)] = 1;
    stage->process(ctx, 3, {&locked, 1}, m);
    stage->process(ctx, 3, {&plain, 1}, m);
    CHECK(stage->lfo(0).depth() == 1.0f);
}

TEST_CASE("lfo.stage: SYNC picks the step-count table by default, v1's musical table as an option", "[lfo]")
{
    engine::mod::LfoStage stage;
    stage.prepare(44100.0);
    ModMatrix m;
    m.prepare();
    LfoParams p;
    p.sync = true;
    p.speed = model::lfo::syncDivisionKnob(10); // "1" step
    stage.setParams(0, 5, p);
    stage.process(stopped(), 0, {}, m);
    CHECK(stage.lfo(5).synced());
    CHECK(stage.lfo(5).syncQuarters() == 0.25);
    stage.setSyncTable(model::lfo::SyncTable::Musical);
    stage.process(stopped(), 0, {}, m);
    CHECK(stage.lfo(5).syncQuarters() ==
          model::lfo::syncQuarters(p.speed, model::lfo::SyncTable::Musical));
    p.sync = false;
    stage.setParams(0, 5, p);
    stage.process(stopped(), 0, {}, m);
    CHECK_FALSE(stage.lfo(5).synced());
}

TEST_CASE("mod.sink: the engine's track destinations (pitch, envelope, strip) with the clamp", "[mod][lfo]")
{
    auto rig = notetest::makeRig();
    engine::mod::TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    engine::mod::AmpEnvParams env;
    env.attack = 100;
    env.release = 120;
    rig->env(1, env);

    ModValue up;
    up.offset01 = 1.0f;
    {
        base::rt::ScopedRealtimeThread rt; // every destination is allocation-free
        CHECK(sink.modulate(1, ParamId::PlaybackPitch, up));
        CHECK(sink.modulate(1, ParamId::TrackVolume, up));
        sink.release(1, ParamId::TrackVolume);
        sink.release(1, ParamId::PlaybackPitch);
    }
    using engine::mod::AmpEnvField;
    auto& bank = rig->bank();
    CHECK(sink.modulate(1, ParamId::EnvAttack, up));
    CHECK(bank.params(1).attack == 100);                       // the stored value stays unmodulated
    CHECK(bank.modulated(1, AmpEnvField::Attack, 100) == 127); // clamp(100/127 + 1) · 127
    CHECK(bank.modulated(1, AmpEnvField::Attack, 20) == 127);  // a step's lock is modulated too (FX-084)
    ModValue down;
    down.offset01 = -0.25f;
    CHECK(sink.modulate(1, ParamId::EnvRelease, down));
    CHECK(bank.modulated(1, AmpEnvField::Release, 120) == 88); // 120 − 0.25 · 128
    CHECK(bank.modulated(1, AmpEnvField::Release, 64) == 32);  // on a locked RELEASE of 64
    sink.release(1, ParamId::EnvRelease);
    CHECK(bank.modulated(1, AmpEnvField::Release, 120) == 120);
    CHECK(bank.params(1).release == 120);
    ModValue user; // a touch strip USER item: absolute, whatever the stored or locked value
    user.hasOverride = true;
    user.override01 = 0.5f;
    CHECK(sink.modulate(1, ParamId::EnvAttack, user));
    CHECK(bank.modulated(1, AmpEnvField::Attack, 100) == 64);
    CHECK(bank.modulated(1, AmpEnvField::Attack, 3) == 64);
    sink.release(1, ParamId::EnvAttack);
    CHECK(bank.modulated(1, AmpEnvField::Attack, 3) == 3);
    CHECK(sink.modulate(1, ParamId::TrackPan, up));
    sink.release(1, ParamId::TrackPan);
    CHECK(sink.modulate(1, ParamId::SendAmount, up));
    sink.release(1, ParamId::SendAmount);
    CHECK_FALSE(sink.modulate(1, ParamId::LfoDepth, up)); // not a track destination
    CHECK_FALSE(sink.modulate(1, ParamId::Fx1P1, up));    // the matrix routes these to the FX bank
}

namespace
{
// Track 2 with a PARAM step locking VOLUME 40 and PITCH +12 st (its LockSet applied through the router).
struct LockedStep
{
    static constexpr int track = 2;
    std::unique_ptr<notetest::Rig> rig = notetest::makeRig();
    engine::mod::TrackModSink sink;
    std::vector<float> values = std::vector<float>(model::kLockSlotCount, 0.0f);
    engine::notes::LockSet locks {};
    LockedStep()
    {
        sink.attach(&rig->sources, &rig->mixer);
        const int vol = static_cast<int>(model::LockSlot::Volume), pitch = static_cast<int>(model::LockSlot::Pitch);
        values[static_cast<std::size_t>(vol)] = 40.0f;
        values[static_cast<std::size_t>(pitch)] = 12.0f;
        locks.mask = (std::uint64_t {1} << vol) | (std::uint64_t {1} << pitch);
        locks.values = values.data();
        auto e = notetest::Rig::event(track, NoteKind::LockOnly, 0);
        e.locks = &locks;
        REQUIRE(rig->router.push(e));
        rig->block();
    }
};
} // namespace

TEST_CASE("mod.sink: a strip value with a step lock, an LFO and a touch strip USER item", "[mod][motion]")
{
    LockedStep f;
    const int track = LockedStep::track;
    REQUIRE(f.rig->mixer.applied(track).volume == 40);
    ModValue lfo; // +10/127 of the range
    lfo.offset01 = 10.0f / 127.0f;
    f.sink.modulate(track, ParamId::TrackVolume, lfo);
    CHECK(f.rig->mixer.applied(track).volume == 50); // around the lock, not the stored 100
    ModValue user = lfo; // + a USER item at the middle: absolute, then the LFO on top
    user.hasOverride = true;
    user.override01 = 0.5f;
    f.sink.modulate(track, ParamId::TrackVolume, user);
    CHECK(f.rig->mixer.applied(track).volume == 74); // round(63.5 + 10), whatever the lock or the stored value
    user.offset01 = 1.0f;
    f.sink.modulate(track, ParamId::TrackVolume, user);
    CHECK(f.rig->mixer.applied(track).volume == 127); // one clamp
    f.sink.release(track, ParamId::TrackVolume);
    CHECK(f.rig->mixer.applied(track).volume == 40); // back to the lock
}

TEST_CASE("mod.sink: pitch with a step lock — a USER item lands on its value, an Offset clamps against the lock",
          "[mod][motion]")
{
    LockedStep f;
    const int track = LockedStep::track;
    auto& src = f.rig->sources.sample(track);
    REQUIRE(src.basePitchCents() == 1200.0f);
    using VS = engine::voice::ModSource;
    ModValue mid;
    mid.hasOverride = true;
    mid.override01 = 0.5f; // 0 st
    f.sink.modulate(track, ParamId::PlaybackPitch, mid);
    CHECK(src.voice().modCents(static_cast<int>(VS::Lfo)) == -1200.0f);
    ModValue up;
    up.offset01 = 1.0f;
    f.sink.modulate(track, ParamId::PlaybackPitch, up);
    CHECK(src.voice().modCents(static_cast<int>(VS::Lfo)) == 1200.0f); // +12 locked + 12 = the +24 st top
    f.sink.release(track, ParamId::PlaybackPitch);
    CHECK(src.voice().modCents(static_cast<int>(VS::Lfo)) == 0.0f);
}

TEST_CASE("mod.sink: an LFO on an envelope field a step locks modulates the lock", "[mod][motion]")
{
    LockedStep f;
    const int track = LockedStep::track;
    using engine::mod::AmpEnvField;
    ModValue down;
    down.offset01 = -20.0f / 127.0f;
    f.sink.modulate(track, ParamId::EnvVelocity, down);
    CHECK(f.rig->bank().modulated(track, AmpEnvField::Velocity, 90) == 70);
    CHECK(f.rig->bank().modulated(track, AmpEnvField::Velocity, 127) == 107);
}

TEST_CASE("lfo.stage: activeLfosMask tracks active bits, step-lock depth > 0 / revert, and scene/param/trigger wake",
          "[lfo]")
{
    engine::mod::LfoStage stage;
    stage.prepare(44100.0);
    ModMatrix m;
    m.prepare();
    const auto ctx = stopped();

    // Initially 0 on default LfoParams (destination == kNoDest).
    CHECK(stage.activeLfosMask() == 0u);
    {
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, m);
    }
    CHECK(stage.activeLfosMask() == 0u);

    // Bypassed, depth == 0, or kNoDest keep activeLfosMask() == 0.
    LfoParams bypassed;
    bypassed.destination = ParamId::PlaybackPitch;
    bypassed.depth = 80;
    bypassed.bypass = true;
    stage.setParams(0, 1, bypassed);

    LfoParams zeroDepth;
    zeroDepth.destination = ParamId::TrackVolume;
    zeroDepth.depth = 0;
    zeroDepth.bypass = false;
    stage.setParams(0, 4, zeroDepth);

    LfoParams noDest;
    noDest.destination = engine::mod::kNoDest;
    noDest.depth = 100;
    stage.setParams(0, 7, noDest);

    {
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, m);
    }
    CHECK(stage.activeLfosMask() == 0u);
    CHECK_FALSE(m.modulated(1, ParamId::PlaybackPitch));
    CHECK_FALSE(m.modulated(4, ParamId::TrackVolume));

    // Step lock depth > 0 on track 4 wakes it immediately and sets bit 4; next plain step reverts to 0.
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<std::uint8_t> change(model::kLockSlotCount, 0);
    const int depthSlot = static_cast<int>(model::LockSlot::LfoDepth);
    values[static_cast<std::size_t>(depthSlot)] = 96.0f;
    const engine::notes::LockSet lockDepth {1ull << depthSlot, values.data(), change.data()};

    NoteEvent lockedStep = event(NoteKind::On, NoteSource::Sequencer, 0, &lockDepth);
    lockedStep.track = 4;
    NoteEvent plainStep = event(NoteKind::On, NoteSource::Sequencer, 0, nullptr);
    plainStep.track = 4;

    {
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {&lockedStep, 1}, m);
    }
    CHECK(stage.activeLfosMask() == (1u << 4));
    CHECK(m.modulated(4, ParamId::TrackVolume));

    {
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {&plainStep, 1}, m);
    }
    CHECK(stage.activeLfosMask() == 0u);
    CHECK_FALSE(m.modulated(4, ParamId::TrackVolume));

    // Scene wake: scene 0 is idle (mask == 0), scene 2 has track 9 active -> wakes immediately on switch.
    LfoParams activeScene2;
    activeScene2.destination = ParamId::TrackPan;
    activeScene2.depth = 127;
    activeScene2.shape = LfoShape::SawDown;
    activeScene2.speed = 64.0f;
    stage.setParams(2, 9, activeScene2);
    {
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, m);
        CHECK(stage.activeLfosMask() == 0u);
        stage.process(ctx, 2, {}, m);
    }
    CHECK(stage.activeLfosMask() == (1u << 9));
    CHECK(m.modulated(9, ParamId::TrackPan));

    // Param wake: return to idle scene 0, then enable track 6 via setParams -> wakes immediately on next block.
    {
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, m);
    }
    CHECK(stage.activeLfosMask() == 0u);
    CHECK_FALSE(m.modulated(9, ParamId::TrackPan));

    LfoParams activeTrack6;
    activeTrack6.destination = ParamId::PlaybackPitch;
    activeTrack6.depth = 100;
    activeTrack6.shape = LfoShape::SawDown;
    activeTrack6.speed = 127.0f;
    activeTrack6.mode = model::LfoTriggerMode::Retrigger;
    activeTrack6.triggerOn = model::LfoTriggerOn::Pad;
    stage.setParams(0, 6, activeTrack6);
    CHECK(stage.activeLfosMask() == (1u << 6));
    {
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 4; ++b)
            stage.process(ctx, 0, {}, m);
    }
    CHECK(m.modulated(6, ParamId::PlaybackPitch));
    CHECK(stage.lfo(6).elapsed() > 0.0);

    // Trigger wake: pad hit restarts phase on the exact block.
    NoteEvent pad6 = event(NoteKind::On, NoteSource::Pad, 0, nullptr);
    pad6.track = 6;
    {
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {&pad6, 1}, m);
    }
    CHECK(stage.lfo(6).elapsed() == 0.0);
    CHECK(stage.activeLfosMask() == (1u << 6));
}
