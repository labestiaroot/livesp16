// domain::Recorder: the engine's recorded hits and erased steps written into the pattern, one recording pass = one
// undo step labelled RECORD (EDT-U3), closed by STOP or REC off; end to end through a real engine (SEQ-013/041/046).
#include "domain/Recorder.h"

#include "../engine/NoteRig.h"
#include "base/rt/RealtimeContract.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

namespace
{
engine::EngineEvent hit(int track, int step, int velocity, int offset = 0)
{
    engine::EngineEvent e;
    e.kind = engine::EngineEvent::Kind::RecordedHit;
    e.track = static_cast<std::uint8_t>(track);
    e.step = static_cast<std::uint8_t>(step);
    e.value = static_cast<std::int16_t>(velocity);
    e.offset24 = static_cast<std::int8_t>(offset);
    return e;
}

const model::StepCell& cell(const edit::CommandBus& bus, int s, int p, int t, int step)
{
    return bus.project().scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(p)]
        .cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)];
}
} // namespace

TEST_CASE("recorded hits and erased steps land in the pattern; a pass is one undo step")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    domain::Performer perf(bus, nullptr);
    CHECK(rec.onEvent(hit(2, 4, 90, 30), 1, 3));
    CHECK(rec.passOpen());
    CHECK(rec.onEvent(hit(2, 8, 0), 1, 3));
    CHECK(cell(bus, 1, 3, 2, 4).trig == model::Trig::Full);
    CHECK(cell(bus, 1, 3, 2, 4).velocity == 90);
    CHECK(cell(bus, 1, 3, 2, 4).offset == 23); // clamped to the cell's range
    CHECK(cell(bus, 1, 3, 2, 8).velocity == 1);
    engine::EngineEvent erase;
    erase.kind = engine::EngineEvent::Kind::ErasedStep;
    erase.track = 2;
    erase.step = 4;
    CHECK(rec.onEvent(erase, 1, 3));
    CHECK(cell(bus, 1, 3, 2, 4).trig == model::Trig::Off);
    engine::EngineEvent other;
    other.kind = engine::EngineEvent::Kind::SwitchDone;
    CHECK_FALSE(rec.onEvent(other, 1, 3));

    rec.update(true, true);
    CHECK(rec.passOpen());
    rec.update(true, false); // STOP ends the pass
    CHECK_FALSE(rec.passOpen());
    CHECK(bus.undoLabel() == "RECORD");
    CHECK(perf.undoRecordingPass()); // SHIFT + REC
    CHECK(cell(bus, 1, 3, 2, 8).trig == model::Trig::Off);
    CHECK(rec.recorded() == 2);
    CHECK(rec.erased() == 1);
}

TEST_CASE("a pitched hit on a sample track locks PITCH to what was heard (SEQ-041)")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackPitch,
                                                 base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 2.0));
    auto e = hit(0, 0, 100);
    e.pitched = true;
    e.semitones = 5;
    rec.onEvent(e, 0, 0);
    const auto* lock = bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Pitch);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == Catch::Approx(7.0));
}

TEST_CASE("a pitched hit on a MIDI track locks NOTE to NOTE 1 + the semitones played")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {1});
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, 2.0)); // MIDI
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::MidiNote, scope, 60.0));
    auto e = hit(1, 3, 100);
    e.pitched = true;
    e.semitones = 7;
    rec.onEvent(e, 0, 0);
    const auto* lock = bus.project().scenes[0].patterns[0].lock(3, 1, model::LockSlot::MidiNote);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == 67.0);
}

namespace
{
struct LiveRig
{
    std::unique_ptr<engine::Engine> eng = [] {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*eng};
    edit::CommandBus bus;
    domain::Performer perf {bus, &bridge};
    domain::Recorder rec {bus};
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(
        engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));

    void run(int blocks)
    {
        std::array<float*, engine::Engine::kOutputs> out {};
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            eng->process(io);
        }
        bridge.collect();
        const auto f = eng->uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        engine::EngineEvent e;
        while (eng->events().pop(e))
            rec.onEvent(e, perf.currentScene(), perf.currentPattern());
        rec.update(perf.recArmed(), perf.transport() != domain::TransportState::Stopped);
    }
};
} // namespace

TEST_CASE("PAD STARTS SEQ: the first hit while stopped and armed starts the transport and lands on step 1 (SEQ-047)")
{
    LiveRig r;
    r.eng->sequencer().setPadStartsSequence(true); // the project setting (ParamApply), set before the first block
    r.perf.toggleRecArm();
    r.run(2);
    REQUIRE_FALSE(r.eng->transport().playing());
    r.perf.padPress(3, 100);
    r.run(2);
    CHECK(r.eng->transport().playing());
    r.perf.padRelease(3);
    r.run(static_cast<int>(domain::Performer::kSettleBlocks)); // the performer adopts the start made by the engine
    CHECK(r.perf.transport() == domain::TransportState::Playing);
    CHECK(r.rec.recorded() == 1);
    CHECK(cell(r.bus, 0, 0, 3, 0).trig == model::Trig::Full);
    r.perf.stop();
    r.run(1);
    CHECK_FALSE(r.rec.passOpen());
}

TEST_CASE("end to end: REC armed + PLAY, a pad hit is recorded into the current pattern")
{
    auto eng = std::make_unique<engine::Engine>();
    eng->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*eng);
    edit::CommandBus bus;
    domain::Performer perf(bus, &bridge);
    domain::Recorder rec(bus);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    const auto run = [&](int blocks) {
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            eng->process(io);
        }
        bridge.collect();
        const auto f = eng->uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        engine::EngineEvent e;
        while (eng->events().pop(e))
            rec.onEvent(e, perf.currentScene(), perf.currentPattern());
        rec.update(perf.recArmed(), perf.transport() != domain::TransportState::Stopped);
    };
    perf.toggleRecArm();
    perf.play();
    run(8);
    REQUIRE(eng->transport().playing());
    perf.padPress(6, 100);
    run(2);
    perf.padRelease(6);
    run(2);
    CHECK(rec.recorded() == 1);
    int found = 0;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
        found += cell(bus, 0, 0, 6, s).trig == model::Trig::Full ? 1 : 0;
    CHECK(found == 1);
    perf.stop();
    run(1);
    CHECK_FALSE(rec.passOpen());
    CHECK(bus.undoLabel() == "RECORD");
}

TEST_CASE("a SLICE hit persists LockSlot::Slice onto the recorded step cell (onEvent and end to end including PAD STARTS SEQ)")
{
    // Direct Recorder::onEvent with slice index.
    {
        edit::CommandBus bus;
        domain::Recorder rec(bus);
        auto e = hit(1, 5, 105);
        e.slice = 9;
        REQUIRE(rec.onEvent(e, 0, 0));
        CHECK(cell(bus, 0, 0, 1, 5).trig == model::Trig::Full);
        CHECK(cell(bus, 0, 0, 1, 5).velocity == 105);
        const auto* lock = bus.project().scenes[0].patterns[0].lock(5, 1, model::LockSlot::Slice);
        REQUIRE(lock != nullptr);
        CHECK(lock->value == Catch::Approx(9.0));

        // Non-sample track does not get a Slice lock.
        bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                     base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {2}), 1.0));
        auto eThru = hit(2, 6, 100);
        eThru.slice = 3;
        REQUIRE(rec.onEvent(eThru, 0, 0));
        CHECK(bus.project().scenes[0].patterns[0].lock(6, 2, model::LockSlot::Slice) == nullptr);
    }

    // End to end with PAD STARTS SEQ on step 0 in SLICE mode.
    {
        LiveRig r;
        r.eng->sequencer().setPadStartsSequence(true);
        r.perf.setPadMode(domain::PadMode::Slice);
        r.perf.setSelected(2);
        r.perf.toggleRecArm();
        r.run(2);
        REQUIRE_FALSE(r.eng->transport().playing());

        r.perf.padPress(5, 100);
        r.run(2);
        r.perf.padRelease(5);
        r.run(static_cast<int>(domain::Performer::kSettleBlocks));

        CHECK(r.eng->transport().playing());
        CHECK(r.rec.recorded() == 1);
        CHECK(cell(r.bus, 0, 0, 2, 0).trig == model::Trig::Full);
        const auto* lock = r.bus.project().scenes[0].patterns[0].lock(0, 2, model::LockSlot::Slice);
        REQUIRE(lock != nullptr);
        CHECK(lock->value == Catch::Approx(5.0));

        // Additional SLICE pad hit while playing records onto a step with its slice lock.
        r.run(128);
        r.perf.padPress(11, 90);
        r.run(2);
        r.perf.padRelease(11);
        r.run(2);
        CHECK(r.rec.recorded() == 2);
        bool foundSlice11 = false;
        for (int s = 1; s < base::kStepsPerPattern; ++s)
        {
            if (cell(r.bus, 0, 0, 2, s).trig == model::Trig::Full)
            {
                const auto* sl = r.bus.project().scenes[0].patterns[0].lock(s, 2, model::LockSlot::Slice);
                if (sl != nullptr && static_cast<int>(std::lround(sl->value)) == 11)
                    foundSlice11 = true;
            }
        }
        CHECK(foundSlice11);

        r.perf.stop();
        r.run(1);
        CHECK_FALSE(r.rec.passOpen());
    }
}

TEST_CASE("a pitched hit on a PLUGIN track records its semitones into LockSlot::Pitch with base 0",
          "[domain][recorder][plugin][d1.8]")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {4});
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope,
                                                 static_cast<double>(model::TrackType::Plugin)));
    // Set PlaybackPitch non-zero to verify PLUGIN tracks ignore sample PlaybackPitch and use base = 0.0.
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackPitch, scope, 5.0));

    auto e = hit(4, 3, 112);
    e.pitched = true;
    e.semitones = 7;
    REQUIRE(rec.onEvent(e, 0, 0));
    CHECK(cell(bus, 0, 0, 4, 3).trig == model::Trig::Full);
    CHECK(cell(bus, 0, 0, 4, 3).velocity == 112);
    const auto* lock = bus.project().scenes[0].patterns[0].lock(3, 4, model::LockSlot::Pitch);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == Catch::Approx(7.0));
    CHECK(bus.project().scenes[0].patterns[0].lock(3, 4, model::LockSlot::MidiNote) == nullptr);

    // Negative semitone hit also records verbatim into LockSlot::Pitch.
    auto eNeg = hit(4, 7, 96);
    eNeg.pitched = true;
    eNeg.semitones = -4;
    REQUIRE(rec.onEvent(eNeg, 0, 0));
    const auto* lockNeg = bus.project().scenes[0].patterns[0].lock(7, 4, model::LockSlot::Pitch);
    REQUIRE(lockNeg != nullptr);
    CHECK(lockNeg->value == Catch::Approx(-4.0));
}

TEST_CASE("issue54: multi-rack PLUGIN pitch lock on rack 3 in SCALE mode with base 0.0", "[domain][recorder][plugin][multirack][issue54]")
{
    // Recorder + NoteRouter view of issue #54: on a Plugin track at rack!=0 (rack 3) a pitched
    // hit (SCALE pad) saves LockSlot::Pitch with base 0.0 (PlaybackPitch ignored), while a
    // Sample track in the same rack keeps base = PlaybackPitch. The saved lock then replays
    // through NoteRouter with SeqTranspose, and the Off inherits the exact semitones.
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    const int kRack = 3;
    const int kPlugTrack = 5;
    const int kSampleTrack = 6;
    const auto plugScope = base::Scope::ofTrack(base::SceneIndex {kRack}, base::TrackIndex {kPlugTrack});
    const auto sampleScope = base::Scope::ofTrack(base::SceneIndex {kRack}, base::TrackIndex {kSampleTrack});

    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, plugScope,
                                                 static_cast<double>(model::TrackType::Plugin)));
    // Non-zero PlaybackPitch must be ignored for PLUGIN (base 0.0).
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackPitch, plugScope, 5.0));
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackPitch, sampleScope, 2.0));

    auto ePlug = hit(kPlugTrack, 10, 110);
    ePlug.pitched = true;
    ePlug.semitones = 7;
    REQUIRE(rec.onEvent(ePlug, kRack, 1));
    const auto* plugLock = bus.project().scenes[kRack].patterns[1].lock(10, kPlugTrack, model::LockSlot::Pitch);
    REQUIRE(plugLock != nullptr);
    const double savedPlugPitch = plugLock->value;
    CHECK(savedPlugPitch == Catch::Approx(7.0));
    CHECK(bus.project().scenes[kRack].patterns[1].lock(10, kPlugTrack, model::LockSlot::MidiNote) == nullptr);

    auto eSample = hit(kSampleTrack, 11, 100);
    eSample.pitched = true;
    eSample.semitones = 5;
    REQUIRE(rec.onEvent(eSample, kRack, 1));
    const auto* sampleLock = bus.project().scenes[kRack].patterns[1].lock(11, kSampleTrack, model::LockSlot::Pitch);
    REQUIRE(sampleLock != nullptr);
    // Sample base = PlaybackPitch 2.0 + 5 semitones = 7.0.
    CHECK(sampleLock->value == Catch::Approx(7.0));

    // The saved PLUGIN lock replays with transpose through a NoteRouter on the same rack.
    notetest::Rig rig;
    rig.router.setPadMode(engine::notes::PadMode::Scale);
    rig.router.setFocusedRack(kRack);
    rig.router.setScene(kRack);
    rig.param(kPlugTrack, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin), kRack);
    rig.param(kPlugTrack, engine::notes::TrackField::Transpose, 2.0f, kRack);
    std::array<float, model::kLockSlotCount> vals {};
    vals[static_cast<std::size_t>(model::LockSlot::Pitch)] = static_cast<float>(savedPlugPitch);
    const engine::notes::LockSet locks {1ULL << static_cast<int>(model::LockSlot::Pitch), vals.data(), nullptr};
    const std::int32_t onId = rig.router.newNoteId();
    auto on = notetest::Rig::event(kPlugTrack, engine::notes::NoteKind::On, 0,
                                   engine::notes::NoteSource::Sequencer, 100);
    on.rack = static_cast<std::uint8_t>(kRack);
    on.semitones = 0;
    on.noteId = onId;
    on.locks = &locks;
    rig.router.push(on);
    auto bend = notetest::Rig::event(kPlugTrack, engine::notes::NoteKind::Bend, 1,
                                     engine::notes::NoteSource::Sequencer, 0);
    bend.rack = static_cast<std::uint8_t>(kRack);
    bend.value = -0.5f;
    rig.router.push(bend);
    auto off = notetest::Rig::event(kPlugTrack, engine::notes::NoteKind::Off, 2,
                                    engine::notes::NoteSource::Sequencer, 0);
    off.rack = static_cast<std::uint8_t>(kRack);
    off.noteId = onId;
    rig.router.push(off);
    rig.block();
    const engine::notes::NoteEvent* gotOn = nullptr;
    const engine::notes::NoteEvent* gotOff = nullptr;
    for (const auto& ev : rig.router.blockEvents())
    {
        if (ev.rack == kRack && ev.track == kPlugTrack)
        {
            if (ev.kind == engine::notes::NoteKind::On)
                gotOn = &ev;
            if (ev.kind == engine::notes::NoteKind::Off)
                gotOff = &ev;
        }
    }
    REQUIRE(gotOn != nullptr);
    REQUIRE(gotOff != nullptr);
    // 7 (saved lock) + 2 (transpose) = 9; Off inherits exactly, Bend interleaved.
    CHECK(gotOn->semitones == 9);
    CHECK(gotOff->semitones == 9);
}
