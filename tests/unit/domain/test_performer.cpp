// domain::Performer: the physical UI's engine-facing actions — pad notes through the velocity curve, the pad state,
// the transport state machine (PLAY / STOP / REC, pre-count, following the feed), mutes and solos as undoable edits,
// the scene / pattern queue, step entry, pattern length, PATTERN + pad clear and SHIFT + REC's undo of a pass.
// Covers PAD-001/002, SEQ-006/040/044, SCN-011/020/021, A p.23 / p.89.
#include "domain/Performer.h"

#include "app/EngineHost.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "model/RibbonLaw.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <vector>

using domain::PadMode;
using domain::Performer;
using domain::TransportState;
using engine::Engine;

namespace
{
void runBlocks(Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::array<const float*, 2> in {l.data(), r.data()};
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

struct Rig
{
    std::unique_ptr<Engine> engine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    edit::CommandBus bus;
    Performer perf {bus, &bridge};
    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
        const auto f = engine->uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
    }
    const model::Track& track(int s, int t) const
    {
        return bus.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
    }
};
} // namespace

TEST_CASE("velocity curves: LINEAR is the identity, HARD is quieter, SOFT louder, FIXED and OFF ignore the hit")
{
    using domain::VelocityCurve;
    CHECK(domain::applyVelocityCurve(0, VelocityCurve::Linear, 100) == 0);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Linear, 100) == 64);
    CHECK(domain::applyVelocityCurve(200, VelocityCurve::Linear, 100) == 127);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Hard3, 100) < domain::applyVelocityCurve(64, VelocityCurve::Hard1, 100));
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Hard1, 100) < 64);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Soft1, 100) > 64);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Soft3, 100) > domain::applyVelocityCurve(64, VelocityCurve::Soft1, 100));
    CHECK(domain::applyVelocityCurve(1, VelocityCurve::Hard3, 100) == 1); // a hit never becomes silent
    CHECK(domain::applyVelocityCurve(127, VelocityCurve::Hard3, 100) == 127);
    CHECK(domain::applyVelocityCurve(10, VelocityCurve::Fixed, 90) == 90);
    CHECK(domain::padVelocity(10, {VelocityCurve::Linear, 100, false}) == 127);
    CHECK(domain::padVelocity(0, {VelocityCurve::Linear, 100, false}) == 0);
}

TEST_CASE("pad state and notes reach the engine's note router")
{
    Rig r;
    r.perf.setPadMode(PadMode::Mute);
    r.perf.setSelected(5);
    r.perf.setShift(true);
    r.settle();
    const auto& ps = r.engine->router().padState();
    CHECK(ps.mode == engine::notes::PadMode::Mute);
    CHECK(ps.selected == 5);
    CHECK(ps.shift);
    r.perf.setShift(false);
    r.perf.setPadMode(PadMode::Play);
    r.settle();
    CHECK_FALSE(r.engine->router().padState().shift);

    r.perf.setFeel({domain::VelocityCurve::Fixed, 77, true});
    CHECK(r.perf.padPress(3, 20) == 77);
    CHECK(r.perf.padPress(-1, 20) == 0);
    CHECK(r.perf.padPress(base::kPads, 20) == 0);
    r.perf.padRelease(3);
    r.settle();
    CHECK(r.bridge.dropped() == 0);

    Performer offline {r.bus, nullptr}; // no engine: nothing is posted, nothing breaks
    CHECK(offline.padPress(0, 100) == 0);
    offline.play();
    CHECK(offline.transport() == TransportState::Playing);
}

TEST_CASE("PLAY / STOP: play, pause, continue, stop, hard stop (SEQ-006)")
{
    Rig r;
    using S = engine::transport::State;
    r.perf.play();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Playing);
    CHECK(r.engine->transport().state() == S::Playing);
    r.perf.play();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Paused);
    CHECK(r.engine->transport().state() == S::Paused);
    r.perf.play();
    r.settle();
    CHECK(r.engine->transport().state() == S::Playing);
    r.perf.stop();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Stopped);
    CHECK(r.engine->transport().state() == S::Stopped);
    r.perf.stop(); // again: the hard stop
    r.settle();
    CHECK(r.perf.transport() == TransportState::Stopped);
}

TEST_CASE("REC arms the recorder; PLAY from stop with REC armed counts in (SEQ-044)")
{
    Rig r;
    r.perf.setPreCountBars(1);
    r.perf.toggleRecArm();
    CHECK(r.perf.recArmed());
    r.perf.play();
    CHECK(r.perf.transport() == TransportState::PreCount);
    r.settle();
    CHECK(r.engine->sequencer().armed());
    CHECK(r.engine->transport().state() == engine::transport::State::PreCount);
    r.perf.play(); // PLAY during the count-in cancels it
    CHECK(r.perf.transport() == TransportState::Stopped);
    r.settle();
    CHECK(r.engine->transport().state() == engine::transport::State::Stopped);
    r.perf.toggleRecArm();
    r.settle();
    CHECK_FALSE(r.engine->sequencer().armed());
}

TEST_CASE("the transport follows a start or stop made elsewhere once the engine settled")
{
    Rig r;
    r.settle(int(Performer::kSettleBlocks) + 1);
    r.bridge.transport(engine::TransportCmd::Play); // e.g. MIDI START
    r.settle(int(Performer::kSettleBlocks));
    CHECK(r.perf.transport() == TransportState::Playing);
    r.bridge.transport(engine::TransportCmd::Stop, 1.0);
    r.settle(int(Performer::kSettleBlocks));
    CHECK(r.perf.transport() == TransportState::Stopped);
}

TEST_CASE("mutes and solos are undoable document edits; SHIFT + pad in MUTE mode mutes the others / unmutes all")
{
    Rig r;
    r.perf.toggleMute(0, 2);
    CHECK(r.track(0, 2).mute);
    CHECK(r.perf.track(0, 2).muted);
    r.perf.toggleSolo(0, 4);
    CHECK(r.track(0, 4).solo);
    CHECK(r.perf.anySolo(0));
    CHECK(r.perf.undo());
    CHECK_FALSE(r.track(0, 4).solo);
    CHECK(r.perf.undo());
    CHECK_FALSE(r.track(0, 2).mute);

    CHECK(r.perf.muteOthers(0, 7));
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(r.track(0, t).mute == (t != 7));
    CHECK(r.perf.muteOthers(0, 7)); // the same again: everything plays
    for (int t = 0; t < base::kTracks; ++t)
        CHECK_FALSE(r.track(0, t).mute);
    CHECK(r.perf.undo()); // one undo step per gesture
    CHECK(r.track(0, 0).mute);
    CHECK_FALSE(r.track(0, 7).mute);
}

TEST_CASE("step entry sets and clears a trigger; PATTERN + pad clears a track's triggers; SHIFT + PATTERN sets the length")
{
    Rig r;
    CHECK(r.perf.setStepTrigger(0, 0, 3, 4, true));
    CHECK_FALSE(r.perf.setStepTrigger(0, 0, 3, 4, true)); // already set: no edit
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 1);
    CHECK(r.perf.patternContent(0) == 1u);
    CHECK(r.perf.sceneHasContent(0));
    CHECK_FALSE(r.perf.sceneHasContent(1));
    CHECK(r.perf.setStepTrigger(0, 0, 3, 5, true, 3)); // PARAM
    CHECK_FALSE(r.perf.setStepTrigger(0, 0, 3, 5, false)); // a PARAM step stays one
    CHECK(r.perf.setStepTrigger(0, 0, 3, 5, true, 2)); // HALF
    CHECK(r.perf.stepTrig(0, 0, 3, 5) == 2);
    CHECK(r.perf.setStepTrigger(0, 0, 3, 4, false));
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 0);
    CHECK_FALSE(r.perf.setStepTrigger(0, 0, 3, base::kStepsPerPattern, true));

    CHECK(r.perf.clearTriggers(0, 0, 3));
    CHECK(r.perf.stepTrig(0, 0, 3, 5) == 0);
    CHECK_FALSE(r.perf.clearTriggers(0, 0, 3)); // nothing left: no edit
    CHECK(r.perf.undo());
    CHECK(r.perf.stepTrig(0, 0, 3, 5) == 2);

    CHECK(r.perf.setPatternLength(0, 0, 32));
    CHECK(r.perf.patternLength(0, 0) == 32);
    CHECK(r.perf.stepTrig(0, 0, 3, 16 + 5) == 2); // the new bar repeats the first
    CHECK(r.perf.setPatternLength(0, 0, 0));
    CHECK(r.perf.patternLength(0, 0) == 1); // P2-2: internal clamp is 1..64 (files hold 1-64)
    CHECK_FALSE(r.perf.setPatternLength(0, 0, 1)); // already 1: no edit
    CHECK(r.perf.setPatternLength(0, 0, 2));
    CHECK(r.perf.patternLength(0, 0) == 2); // 2 accepted, no longer clamped to 4
    CHECK(r.perf.setPatternLength(0, 0, 99));
    CHECK(r.perf.patternLength(0, 0) == 64); // clamped to 64
    CHECK(r.perf.setPatternLength(0, 0, 6));
    CHECK(r.perf.patternLength(0, 0) == 6);
}

TEST_CASE("scene / pattern requests are pending until the engine switched; the current one cancels (SCN-020/021)")
{
    Rig r;
    r.settle();
    CHECK(r.perf.currentPattern() == 0);
    r.perf.requestPattern(0, 3);
    CHECK(r.perf.pendingPattern() == 3);
    CHECK(r.perf.pendingScene() == 0);
    r.perf.requestPattern(0, 0); // the current one again
    CHECK(r.perf.pendingPattern() == -1);
    r.perf.requestPattern(0, 2); // stopped: switches at once
    r.settle();
    CHECK(r.perf.currentPattern() == 2);
    CHECK(r.perf.pendingPattern() == -1);
}

TEST_CASE("SHIFT + REC undoes the last recording pass only")
{
    Rig r;
    r.perf.toggleMute(0, 1);
    CHECK_FALSE(r.perf.undoRecordingPass()); // the last step is not a pass
    r.bus.beginGroup("RECORD");
    r.perf.setStepTrigger(0, 0, 0, 0, true);
    r.perf.setStepTrigger(0, 0, 0, 1, true);
    CHECK_FALSE(r.perf.undo()); // not while the pass is open
    CHECK(r.perf.undoRecordingPass());
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 0);
    CHECK(r.track(0, 1).mute);
}

TEST_CASE("TAP sets the project tempo from the second tap; NUDGE holds one side")
{
    Rig r;
    CHECK_FALSE(r.perf.tap(1000.0));
    const auto bpm = r.perf.tap(1500.0);
    REQUIRE(bpm);
    CHECK(*bpm == Catch::Approx(120.0));
    CHECK(r.bus.project().settings.tempo == Catch::Approx(120.0));
    r.perf.nudge(+1, true);
    CHECK(r.perf.nudging() == 1);
    r.perf.nudge(-1, false); // the other side's release keeps it
    CHECK(r.perf.nudging() == 1);
    r.perf.nudge(+1, false);
    CHECK(r.perf.nudging() == 0);
}

TEST_CASE("a switch queued elsewhere (SCENE MANAGER, MIDI) is adopted as pending from the feed")
{
    Rig r;
    auto settleQueued = [&](int blocks)
    {
        runBlocks(*r.engine, blocks);
        r.bridge.collect();
        const auto f = r.engine->uiFeed();
        r.perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        r.perf.observeQueued(f.pendingScene, f.pendingPattern);
        return f;
    };
    settleQueued(int(Performer::kSettleBlocks) + 1);
    r.bridge.transport(engine::TransportCmd::Play);
    settleQueued(int(Performer::kSettleBlocks));
    // Playing: a request waits for the pattern's end. Posted by someone else, not through the Performer.
    r.bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 0, 5, false, 0.0f});
    const auto f = settleQueued(4);
    REQUIRE(f.pendingPattern == 5);
    CHECK(r.perf.pendingPattern() == 5);
    CHECK(r.perf.pendingScene() == 0);
    // The Performer's own request is not overwritten by a feed that has not seen it yet.
    r.perf.requestPattern(0, 7);
    r.perf.observeQueued(0, 5);
    CHECK(r.perf.pendingPattern() == 7);
}

TEST_CASE("toggleSliceStep sets, updates on different slice, clears on same slice, and undo/redo atomically in 1 step",
          "[domain][slice]")
{
    Rig r;
    // Empty step -> sets trig + LockSlot::Slice.
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 0);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == -1);
    REQUIRE(r.perf.toggleSliceStep(0, 0, 2, 4, 3));
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == 3);

    // Re-tapping same step with DIFFERENT active slice -> updates LockSlot::Slice without clearing trig.
    REQUIRE(r.perf.toggleSliceStep(0, 0, 2, 4, 9));
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == 9);

    // Re-tapping same step with SAME active slice -> clears trig and LockSlot::Slice.
    REQUIRE(r.perf.toggleSliceStep(0, 0, 2, 4, 9));
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 0);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == -1);

    // undo() / redo() atomically restore both trig and slice lock in 1 step each.
    REQUIRE(r.perf.undo()); // undo clear -> back to trig=1, slice=9
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == 9);

    REQUIRE(r.perf.undo()); // undo slice update -> back to trig=1, slice=3
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == 3);

    REQUIRE(r.perf.undo()); // undo initial set -> back to empty (trig=0, slice=-1)
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 0);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == -1);

    REQUIRE(r.perf.redo()); // redo initial set -> trig=1, slice=3
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == 3);

    REQUIRE(r.perf.redo()); // redo slice update -> trig=1, slice=9
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == 9);

    REQUIRE(r.perf.redo()); // redo clear -> trig=0, slice=-1
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 0);
    CHECK(r.perf.stepSlice(0, 0, 2, 4) == -1);

    // Out-of-bounds step / slice are rejected.
    CHECK_FALSE(r.perf.toggleSliceStep(0, 0, 2, -1, 0));
    CHECK_FALSE(r.perf.toggleSliceStep(0, 0, 2, base::kStepsPerPattern, 0));
    CHECK_FALSE(r.perf.toggleSliceStep(0, 0, 2, 0, -1));
}

TEST_CASE("Performer::resetNudge clears active nudge and resets external sync nudgeOffset / nudgeOffsetMs",
          "[domain][sync]")
{
    Rig r;
    engine::midi_rt::BeatGrid g;
    g.valid = true;
    g.beatNs = 0;
    g.bpm = 120.0;
    g.mode = engine::midi_rt::BeatGrid::Beat;
    r.engine->midi().setSyncSource(engine::midi_rt::SyncSource::ProDjLink);
    r.engine->midi().hub().publishGrid(g);

    r.perf.play();
    r.settle(10);
    r.perf.nudge(+1, true);
    CHECK(r.perf.nudging() == 1);
    r.settle(60);
    CHECK(r.engine->midi().nudgeOffset() > 0.0);
    CHECK(r.engine->uiFeed().nudgeOffsetMs > 0.0f);

    r.perf.resetNudge();
    CHECK(r.perf.nudging() == 0);
    r.settle(4);
    CHECK(r.engine->midi().nudgeOffset() == 0.0);
    CHECK(r.engine->uiFeed().nudgeOffsetMs == 0.0f);
}

TEST_CASE("Performer::padPressure posts clamped NoteKind::Pressure unless padsSilent or out of range",
          "[domain][pressure]")
{
    Rig r;
    REQUIRE(r.perf.padPress(2, 100) > 0);
    r.settle(1);

    // Normal pressure [0..127] and clamping >127 / <0 reach NoteRouter as NoteKind::Pressure.
    r.perf.padPressure(2, 64);
    runBlocks(*r.engine, 1);
    bool seen64 = false;
    for (const auto& n : r.engine->router().blockEvents())
        if (n.kind == engine::notes::NoteKind::Pressure && n.track == 2)
        {
            CHECK(n.value == Catch::Approx(64.0f / 127.0f));
            seen64 = true;
        }
    CHECK(seen64);

    r.perf.padPressure(2, 200);
    runBlocks(*r.engine, 1);
    bool seenMax = false;
    for (const auto& n : r.engine->router().blockEvents())
        if (n.kind == engine::notes::NoteKind::Pressure && n.track == 2)
        {
            CHECK(n.value == Catch::Approx(1.0f));
            seenMax = true;
        }
    CHECK(seenMax);

    r.perf.padPressure(2, -10);
    runBlocks(*r.engine, 1);
    bool seenZero = false;
    for (const auto& n : r.engine->router().blockEvents())
        if (n.kind == engine::notes::NoteKind::Pressure && n.track == 2)
        {
            CHECK(n.value == Catch::Approx(0.0f));
            seenZero = true;
        }
    CHECK(seenZero);

    // Out-of-range pad index and padsSilent suppress pressure messages.
    r.perf.padPressure(-1, 50);
    r.perf.padPressure(base::kPads, 50);
    r.perf.setPadsSilent(true);
    r.perf.padPressure(2, 80);
    runBlocks(*r.engine, 1);
    for (const auto& n : r.engine->router().blockEvents())
        CHECK(n.kind != engine::notes::NoteKind::Pressure);
}

TEST_CASE("A2+A3: toggleScratchMode restores Repeat/User1/User2 on exit and toggleStripHold is ignored in Scratch",
          "[domain][ribbon][a2][a3]")
{
    Rig r;
    // Cycle Pitch -> Repeat, toggle Scratch on/off -> restores Repeat.
    r.perf.nextStripMode();
    REQUIRE(r.perf.stripMode() == static_cast<int>(model::ribbon::Mode::Repeat));
    r.perf.toggleStripHold();
    r.settle();
    REQUIRE(r.perf.stripHold());
    REQUIRE(r.engine->ribbon().hold());

    r.perf.toggleScratchMode();
    r.settle();
    CHECK(r.perf.stripScratch());
    CHECK(r.perf.stripMode() == static_cast<int>(model::ribbon::Mode::Scratch));
    CHECK_FALSE(r.perf.stripHold());
    CHECK_FALSE(r.engine->ribbon().hold());
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::Scratch);

    // A2: toggleStripHold() while in Scratch must NOT toggle stripHold() or post RibbonHold.
    const std::uint64_t appliedBefore = r.bridge.applied();
    r.perf.toggleStripHold();
    CHECK_FALSE(r.perf.stripHold());
    r.settle();
    CHECK(r.bridge.applied() == appliedBefore);
    CHECK_FALSE(r.engine->ribbon().hold());

    // A3: exiting Scratch restores Repeat.
    r.perf.toggleScratchMode();
    r.settle();
    CHECK_FALSE(r.perf.stripScratch());
    CHECK(r.perf.stripMode() == static_cast<int>(model::ribbon::Mode::Repeat));
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::Repeat);

    // A3: Repeat -> User1 -> Scratch -> User1.
    r.perf.nextStripMode();
    REQUIRE(r.perf.stripMode() == static_cast<int>(model::ribbon::Mode::User1));
    r.perf.toggleScratchMode();
    CHECK(r.perf.stripScratch());
    r.perf.toggleScratchMode();
    r.settle();
    CHECK_FALSE(r.perf.stripScratch());
    CHECK(r.perf.stripMode() == static_cast<int>(model::ribbon::Mode::User1));
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::User1);

    // A3: User1 -> User2 -> Scratch -> User2.
    r.perf.nextStripMode();
    REQUIRE(r.perf.stripMode() == static_cast<int>(model::ribbon::Mode::User2));
    r.perf.toggleScratchMode();
    CHECK(r.perf.stripScratch());
    r.perf.toggleScratchMode();
    r.settle();
    CHECK_FALSE(r.perf.stripScratch());
    CHECK(r.perf.stripMode() == static_cast<int>(model::ribbon::Mode::User2));
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::User2);
}

TEST_CASE("B1: rapid double stop within settle window while feedPlaying emits Stop (not HardStop); settled stop emits HardStop",
          "[domain][transport][b1]")
{
    auto* buf = dsp::allocateSampleBuffer(44100, 1, 44100.0);
    REQUIRE(buf != nullptr);
    float* ch = dsp::writableChannel(buf, 0);
    for (int i = 0; i < 44100; ++i)
        ch[i] = 0.25f * static_cast<float>(std::sin(i * 0.05));

    {
        Rig r;
        REQUIRE(r.bridge.installPreview(buf));
        r.perf.play();
        r.settle(int(Performer::kSettleBlocks) + 1);
        REQUIRE(r.engine->preview().active());
        REQUIRE(r.engine->uiFeed().playing);

        // 1st stop sets state_=Stopped and postedAt_=feedBlocks_; simulate Engine still playing within settle window.
        r.perf.stop();
        r.bridge.transport(engine::TransportCmd::Play);
        r.settle(1); // feedBlocks_ = postedAt_ + 1 (< postedAt_ + kSettleBlocks), feedPlaying_ == true
        REQUIRE(r.engine->transport().state() == engine::transport::State::Playing);
        REQUIRE(r.engine->preview().active());
        REQUIRE(r.perf.transport() == TransportState::Stopped);

        // Rapid 2nd stop inside settle window while feedPlaying_==true -> emits Stop (preserves PreviewVoice), NOT HardStop!
        r.perf.stop();
        runBlocks(*r.engine, 4);
        CHECK(r.engine->transport().state() == engine::transport::State::Stopped);
        CHECK(r.engine->preview().active());

        // Once settled/stopped (feedPlaying_ == false even at postedAt_ + 1), subsequent stop() emits HardStop.
        r.settle(1);
        REQUIRE_FALSE(r.engine->uiFeed().playing);
        r.perf.stop();
        runBlocks(*r.engine, 4);
        CHECK_FALSE(r.engine->preview().active());

        // Outside settle window (feedBlocks_ >= postedAt_ + kSettleBlocks) also emits HardStop.
        REQUIRE(r.bridge.installPreview(nullptr));
        runBlocks(*r.engine, 4);
        REQUIRE(r.bridge.installPreview(buf));
        r.perf.play();
        r.settle(int(Performer::kSettleBlocks) + 1);
        REQUIRE(r.engine->preview().active());
        r.perf.stop();
        r.settle(int(Performer::kSettleBlocks));
        REQUIRE_FALSE(r.engine->uiFeed().playing);
        r.perf.stop();
        runBlocks(*r.engine, 4);
        CHECK_FALSE(r.engine->preview().active());

        REQUIRE(r.bridge.installPreview(nullptr));
        runBlocks(*r.engine, 4);
        r.bridge.collect();
    }
    CHECK(buf->refs.load() == 0);
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("SSOT: observe() adopts playing/scene/pattern immediately when transportSeq advances (zero settle window)", "[domain][performer][ssot]")
{
    edit::CommandBus bus;
    domain::Performer perf {bus, nullptr};

    // Baseline: feed at seq=10, stopped at scene 0 pattern 0.
    perf.observe(false, 0, 0, 100, 10);
    CHECK(perf.transport() == TransportState::Stopped);
    CHECK(perf.currentScene() == 0);
    CHECK(perf.currentPattern() == 0);

    // Post a play command (records postedTransportSeq_=10, transportCmdPending_=true).
    perf.play();
    CHECK(perf.transport() == TransportState::Playing);

    // Feed has NOT advanced (transportSeq == postedTransportSeq_): must NOT overwrite transport state
    // even if feed disagrees (still stopped) and even if blocks advanced plenty.
    perf.observe(false, 1, 2, 100 + int(Performer::kSettleBlocks) + 100, 10);
    CHECK(perf.transport() == TransportState::Playing); // not prematurely overwritten

    // Feed advances (transportSeq 11 > posted 10): immediate adoption, no 32-block settle window.
    perf.observe(true, 1, 2, 101 /*only +1 block*/, 11);
    CHECK(perf.transport() == TransportState::Playing);
    CHECK(perf.currentScene() == 1);
    CHECK(perf.currentPattern() == 2);
}

TEST_CASE("SSOT: observe() keeps kSettleBlocks fallback when transportSeq == 0 (backward compat)", "[domain][performer][ssot]")
{
    edit::CommandBus bus;
    domain::Performer perf {bus, nullptr};

    // Baseline with legacy (seq==0) feed.
    perf.observe(false, 0, 0, 100, 0);
    perf.play(); // postedTransportSeq_=0, feedTransportSeq_=0 => seqTracking false

    // Within settle window: must NOT adopt transport state (legacy block guard).
    perf.observe(false, 2, 3, 100 + int(Performer::kSettleBlocks) - 1, 0);
    CHECK(perf.transport() == TransportState::Playing);

    // At settle boundary: adopts.
    perf.observe(true, 2, 3, 100 + int(Performer::kSettleBlocks), 0);
    CHECK(perf.transport() == TransportState::Playing);
    CHECK(perf.currentScene() == 2);
    CHECK(perf.currentPattern() == 3);
}

TEST_CASE("SSOT: observeQueued() adopts immediately on transportSeq advance and blocks while seq pending", "[domain][performer][ssot]")
{
    Rig r;
    runBlocks(*r.engine, 2);
    r.bridge.collect();
    const auto f0 = r.engine->uiFeed();
    r.perf.observe(f0.playing, f0.scene, f0.pattern, f0.blocks, f0.transportSeq);
    r.perf.observeQueued(f0.pendingScene, f0.pendingPattern);

    const auto baseSeq = f0.transportSeq;
    const auto baseBlocks = f0.blocks;

    // Request a pattern switch (sets sceneCmdPending_ because bridge != null).
    r.perf.requestPattern(1, 2);
    CHECK(r.perf.pendingScene() == 1);
    CHECK(r.perf.pendingPattern() == 2);

    // Feed hasn't advanced seq yet (same as posted) -> observeQueued must NOT adopt/clear.
    r.perf.observe(f0.playing, f0.scene, f0.pattern, baseBlocks + 1, baseSeq);
    r.perf.observeQueued(-1, -1); // engine reports no queue, but our command is still pending
    CHECK(r.perf.pendingScene() == 1);
    CHECK(r.perf.pendingPattern() == 2);

    // Feed advances seq -> observeQueued can now adopt the engine's queued state (clear).
    r.perf.observe(f0.playing, f0.scene, f0.pattern, baseBlocks + 2, baseSeq + 1);
    r.perf.observeQueued(-1, -1);
    CHECK(r.perf.pendingScene() == -1);
    CHECK(r.perf.pendingPattern() == -1);

    // Immediate adoption of a queued pattern when seq advances (no 32-block window).
    r.perf.requestPattern(0, 3);
    // requestPattern captured postedTransportSeq_ == current feedTransportSeq_ (baseSeq+1)
    r.perf.observe(f0.playing, f0.scene, f0.pattern, baseBlocks + 3, baseSeq + 1); // same seq
    r.perf.observeQueued(f0.scene, 3);
    CHECK(r.perf.pendingScene() == 0); // still blocked (pending, seq not advanced)
    CHECK(r.perf.pendingPattern() == 3);

    r.perf.observe(f0.playing, f0.scene, f0.pattern, baseBlocks + 3 /*no settle window needed*/, baseSeq + 2);
    r.perf.observeQueued(f0.scene, 3);
    CHECK(r.perf.pendingScene() == f0.scene);
    CHECK(r.perf.pendingPattern() == 3);
}

TEST_CASE("SSOT: stop() double-tap guard with transportSeq tracking (real engine)", "[domain][performer][ssot]")
{
    auto* buf = dsp::allocateSampleBuffer(44100, 1, 44100.0);
    REQUIRE(buf != nullptr);
    float* ch = dsp::writableChannel(buf, 0);
    for (int i = 0; i < 44100; ++i)
        ch[i] = 0.25f * static_cast<float>(std::sin(i * 0.05));

    {
        Rig r;
        REQUIRE(r.bridge.installPreview(buf));
        r.perf.play();
        runBlocks(*r.engine, int(Performer::kSettleBlocks) + 1);
        r.bridge.collect();
        auto f = r.engine->uiFeed();
        r.perf.observe(f.playing, f.scene, f.pattern, f.blocks, f.transportSeq);
        REQUIRE(r.engine->preview().active());
        REQUIRE(f.playing);
        REQUIRE(f.transportSeq > 0u); // seq tracking active

        // First stop: posts Stop(1). Do NOT drain/run (engine hasn't seen it yet).
        r.perf.stop();
        // Keep engine playing in the queued command stream (mirrors B1 pattern) so the guarded
        // second Stop(1) is processed while playing (normal stop), not as a stopped->hard-stop.
        r.bridge.transport(engine::TransportCmd::Play);
        // Stale feed: same transportSeq, still playing (command not processed yet).
        r.perf.observe(true, f.scene, f.pattern, f.blocks, f.transportSeq);
        CHECK(r.perf.transport() == TransportState::Stopped);

        // Second stop while pending (same seq, feed still playing): guard emits Stop(1), not HardStop.
        r.perf.stop();
        runBlocks(*r.engine, 4);
        r.bridge.collect();
        // Drain order: Stop(1), Play, Stop(1) -> ends stopped; last Stop(1) was applied while playing.
        CHECK(r.engine->transport().state() == engine::transport::State::Stopped);
        CHECK(r.engine->preview().active()); // preview survived (not hard-stopped)

        // Let feed settle (seq advanced, shows stopped).
        runBlocks(*r.engine, 2);
        r.bridge.collect();
        f = r.engine->uiFeed();
        r.perf.observe(f.playing, f.scene, f.pattern, f.blocks, f.transportSeq);
        REQUIRE_FALSE(f.playing);

        // Now a stop with no pending and feed stopped => HardStop.
        r.perf.stop();
        runBlocks(*r.engine, 4);
        r.bridge.collect();
        CHECK_FALSE(r.engine->preview().active());

        REQUIRE(r.bridge.installPreview(nullptr));
        runBlocks(*r.engine, 4);
        r.bridge.collect();
    }
    CHECK(buf->refs.load() == 0);
    dsp::freeSampleBuffer(buf);
}
TEST_CASE("domain::effectiveTrackMuted: truth table across all 8 boolean combinations")
{
    for (int mi = 0; mi < 2; ++mi)
    for (int si = 0; si < 2; ++si)
    for (int ai = 0; ai < 2; ++ai)
    {
        const bool mute = (mi == 1);
        const bool solo = (si == 1);
        const bool anySolo = (ai == 1);
        const bool expected = mute || (anySolo && !solo);
        CHECK(domain::effectiveTrackMuted(mute, solo, anySolo) == expected);
    }
}

TEST_CASE("Performer::track(): effectiveMuted matches effectiveTrackMuted, raw muted keeps model::Track.mute")
{
    // anySolo == false
    {
        model::Project p;
        p.scenes[0].tracks[0].mute = true;
        p.scenes[0].tracks[0].solo = false;
        edit::CommandBus bus(std::make_unique<model::Project>(p));
        domain::Performer perf(bus, nullptr);
        const auto tl = perf.track(0, 0);
        CHECK(tl.muted == bus.project().scenes[0].tracks[0].mute);
        CHECK(tl.effectiveMuted == domain::effectiveTrackMuted(bus.project().scenes[0].tracks[0].mute, bus.project().scenes[0].tracks[0].solo, false));
    }
    // anySolo == true: track 1 soloed
    for (int m = 0; m < 2; ++m)
    for (int s = 0; s < 2; ++s)
    {
        model::Project p;
        p.scenes[0].tracks[1].solo = true;
        p.scenes[0].tracks[0].mute = (m == 1);
        p.scenes[0].tracks[0].solo = (s == 1);
        edit::CommandBus bus(std::make_unique<model::Project>(p));
        domain::Performer perf(bus, nullptr);
        const auto tl = perf.track(0, 0);
        CHECK(tl.muted == bus.project().scenes[0].tracks[0].mute);
        CHECK(tl.effectiveMuted == domain::effectiveTrackMuted(bus.project().scenes[0].tracks[0].mute, bus.project().scenes[0].tracks[0].solo, true));
    }
    // anySolo == false, no mute/solo
    {
        model::Project p;
        edit::CommandBus bus(std::make_unique<model::Project>(p));
        domain::Performer perf(bus, nullptr);
        const auto tl = perf.track(0, 0);
        CHECK(tl.muted == bus.project().scenes[0].tracks[0].mute);
        CHECK(tl.effectiveMuted == domain::effectiveTrackMuted(false, false, false));
    }
}

TEST_CASE("Performer::resetStripState clears strip state and keeps XY routing on subsequent touch")
{
    auto engine = std::make_unique<engine::Engine>();
    engine->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge {*engine};
    edit::CommandBus bus;
    domain::Performer perf(bus, &bridge);

    auto runBlocksEngine = [&](int blocks) {
        std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, engine::Engine::kOutputs> out {};
        std::vector<float> silence(engine::kBlockFrames);
        std::array<const float*, engine::Engine::kInputs> in {};
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = engine::Engine::kInputs;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                engine->process(io);
            }
        }
        bridge.collect();
    };

    perf.toggleStripHold();
    perf.setXyFxStripActive(true);

    perf.strip(100, true);
    perf.strip(100, false);
    CHECK_FALSE(perf.stripTouched());
    CHECK(perf.stripPosition() == 100);

    perf.resetStripState();
    CHECK_FALSE(perf.stripTouched());
    CHECK(perf.stripPosition() == -1);

    perf.strip(50, true);
    runBlocksEngine(4);
    CHECK(engine->xyFx().x() == Catch::Approx(50.0f / 127.0f));
    perf.strip(50, false);
    runBlocksEngine(2);
}
