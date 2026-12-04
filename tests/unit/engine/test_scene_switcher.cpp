// engine::seq::ScenePatternSwitcher (ported from v1): queued switching at the PATTERN QUANTIZE boundaries (SCN-020), cancel
// (SCN-021), stopped = immediate (SCN-024), RESTART / CONTINUE (SCN-025), scene BPM (SCN-004/005), pattern masks to
// the mixer at the switch frame (SCN-012), switchable (SCN-023), the boundary contract the engine stages rely on.
#include "SceneTestUtil.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <limits>

using engine::seq::SwitchUnit;
using scenetest::Rig;

namespace
{
// The absolute frame of PPQ `q` from a start at PPQ 0 (the boundary-contract rounding: ⌊q / ppqPerFrame + 1e-6⌋).
std::int64_t frameOf(double q, double bpm, double rate = 44100.0)
{
    return static_cast<std::int64_t>(q / (bpm / (60.0 * rate)) + 1e-6);
}
} // namespace

TEST_CASE("scene.switch.pattern: a PATTERN-unit switch requested at step 5 lands on step 17 (step 1 of the next pass)",
          "[scene]")
{
    for (const double bpm : {120.0, 90.0, 133.0, 300.0})
    {
        INFO("bpm " << bpm);
        Rig r;
        r.clock.bpm = bpm;
        r.clock.play();
        r.runUntilPpq(1.0); // step 5 of a 16-step pattern (steps are 0.25 quarter)
        REQUIRE(r.sw.state().pattern == 0);
        r.sw.request(0, 1);
        CHECK(r.sw.state().pendingPattern == 1);
        REQUIRE(r.runUntilSwitch());
        CHECK(r.lastSwitchFrame == frameOf(4.0, bpm)); // ± 0 frames
        CHECK(r.timing.boundary.has);
        CHECK(r.timing.boundary.ppq == Catch::Approx(4.0).margin(1e-12));
        CHECK(r.timing.pattern == 1);
        CHECK(r.timing.patternStartPpq == Catch::Approx(4.0).margin(1e-12));
        CHECK_FALSE(r.timing.sceneChanged);
        CHECK(r.sw.state().pendingPattern == -1);
        CHECK(r.sw.previous().pattern == 0); // frames before the boundary still belong to pattern 1
    }
    // 120 BPM at 44.1 kHz: step 17 = 2 s = frame 88 200 exactly.
    CHECK(frameOf(4.0, 120.0) == 88200);
}

TEST_CASE("scene.switch.bar: BAR unit switches at the next bar of the pass; a short pattern ends its bar early",
          "[scene]")
{
    Rig r;
    r.sw.setUnit(SwitchUnit::Bar);
    r.sw.setPatternLength(0, 0, 32); // 2 bars
    r.clock.play();
    r.runUntilPpq(0.3); // step 2
    r.sw.request(0, 3);
    REQUIRE(r.runUntilSwitch());
    CHECK(r.lastSwitchFrame == frameOf(4.0, 120.0)); // bar 2, not the pattern end (8.0)
    CHECK(r.timing.pattern == 3);

    Rig s;
    s.sw.setUnit(SwitchUnit::Bar);
    s.sw.setPatternLength(0, 0, 12); // 3 beats: the pass ends before its first bar line
    s.clock.play();
    s.runUntilPpq(0.6);
    s.sw.request(0, 1);
    REQUIRE(s.runUntilSwitch());
    CHECK(s.lastSwitchFrame == frameOf(3.0, 120.0));
}

TEST_CASE("scene.switch.step: STEP unit switches at the next step; RESTART starts the new pattern at step 1",
          "[scene]")
{
    Rig r;
    r.sw.setUnit(SwitchUnit::Step);
    r.clock.play();
    r.runUntilPpq(1.1); // inside step 5 (1.0–1.25)
    r.sw.request(0, 2);
    REQUIRE(r.runUntilSwitch());
    CHECK(r.lastSwitchFrame == frameOf(1.25, 120.0));
    CHECK(r.timing.patternStartPpq == Catch::Approx(1.25).margin(1e-12)); // step 1 of pattern 3 on the boundary
    CHECK(r.sw.stepAt(1.25) == 0);
}

TEST_CASE("scene.switch.continue: CONTINUE keeps the step position modulo the new length", "[scene]")
{
    Rig r;
    r.sw.setUnit(SwitchUnit::Step);
    r.sw.setContinue(true);
    r.sw.setPatternLength(0, 1, 8);
    r.clock.play();
    r.runUntilPpq(16.0 * 0.25 + 10 * 0.25 + 0.1); // second pass, inside step 11
    r.sw.request(0, 1);
    REQUIRE(r.runUntilSwitch());
    // The boundary is step 12 of the old pattern (index 11); modulo 8 → index 3 of the new one.
    CHECK(r.timing.boundary.ppq == Catch::Approx(4.0 + 11 * 0.25).margin(1e-12));
    CHECK(r.sw.stepAt(r.timing.boundary.ppq) == 3);

    // PATTERN unit + CONTINUE: the pass end is position 0, so the new pattern still starts at step 1.
    Rig p;
    p.sw.setContinue(true);
    p.sw.setPatternLength(0, 1, 12);
    p.clock.play();
    p.runUntilPpq(1.3);
    p.sw.request(0, 1);
    REQUIRE(p.runUntilSwitch());
    CHECK(p.sw.stepAt(4.0) == 0);
    CHECK(p.timing.patternStartPpq == Catch::Approx(4.0).margin(1e-12));
}

TEST_CASE("scene.switch.cancel: cancel, or the current pattern again, before the boundary leaves the pattern", "[scene]")
{
    Rig r;
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.request(0, 5);
    r.runUntilPpq(2.0);
    r.sw.cancel();
    r.runUntilPpq(9.0); // two pattern ends passed
    CHECK(r.lastSwitchFrame == -1);
    CHECK(r.sw.state().pattern == 0);

    r.sw.request(0, 5);
    r.sw.request(0, 0); // selecting the current pattern again (SCN-021)
    CHECK(r.sw.state().pendingPattern == -1);
    r.runUntilPpq(17.0);
    CHECK(r.lastSwitchFrame == -1);

    r.sw.applyQueue(5.0f); // the scene.queue encoding: request …
    CHECK(r.sw.state().pendingPattern == 5);
    r.sw.applyQueue(-1.0f); // … cancel
    CHECK(r.sw.state().pendingPattern == -1);
}

TEST_CASE("scene.switch.stopped: a switch while stopped is immediate, at the next block start", "[scene]")
{
    Rig r;
    r.step();
    r.sw.request(3, 7);
    const auto res = r.step();
    CHECK(res.switched);
    CHECK(res.frame == 0);
    CHECK_FALSE(r.timing.boundary.has);
    CHECK(r.timing.scene == 3);
    CHECK(r.timing.pattern == 7);
    CHECK(r.timing.sceneChanged);
    REQUIRE(r.mixer.scenes.size() == 1);
    CHECK(r.mixer.scenes[0].scene == 3);
    // PLAY from the top: the new pattern's pass starts at PPQ 0.
    r.clock.play();
    r.step();
    CHECK(r.timing.patternStartPpq == 0.0);
    CHECK_FALSE(r.timing.sceneChanged);

    // Paused at a position, then switched (RESTART): step 1 sits where CONTINUE resumes.
    r.runUntilPpq(5.3);
    r.clock.stop();
    r.step();
    r.sw.request(3, 8);
    r.step();
    CHECK(r.timing.patternStartPpq == Catch::Approx(r.clock.stoppedPpq).margin(1e-12));
    r.clock.play(r.clock.stoppedPpq); // Continue
    r.step();
    CHECK(r.sw.stepAt(r.clock.stoppedPpq) == 0);
}

TEST_CASE("scene.switch.bpm: a scene with BPM 90 sets the tempo at the boundary (APPLY); IGNORE / ASK do not",
          "[scene]")
{
    Rig r;
    r.sw.setSceneBpm(1, 90.0f);
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.request(1, 0);
    REQUIRE(r.runUntilSwitch());
    CHECK(r.lastSwitchFrame == frameOf(4.0, 120.0));
    CHECK(r.timing.sceneChanged);
    REQUIRE(r.transport.commands.size() == 1);
    CHECK(r.transport.commands[0].kind == engine::TransportCmd::SetTempo);
    CHECK(r.transport.commands[0].value == Catch::Approx(90.0));
    REQUIRE(r.mixer.scenes.size() == 1);
    CHECK(r.mixer.scenes[0].scene == 1);
    CHECK(r.mixer.scenes[0].frame == r.timing.boundary.frame);

    // Back to scene 1 (no BPM): the running tempo stays.
    r.sw.request(0, 0);
    REQUIRE(r.runUntilSwitch());
    CHECK(r.transport.commands.size() == 1);

    // IGNORE / ASK (follow off): no tempo, unless the request carries "apply" (the ASK popup answered yes).
    r.sw.setFollowSceneBpm(false);
    r.sw.request(1, 0);
    REQUIRE(r.runUntilSwitch());
    CHECK(r.transport.commands.size() == 1);
    r.sw.request(0, 0);
    REQUIRE(r.runUntilSwitch());
    r.sw.applyQueue(static_cast<float>(1 * engine::seq::kPatterns + 0 + engine::seq::kQueueApplyBpm));
    REQUIRE(r.runUntilSwitch());
    REQUIRE(r.transport.commands.size() == 2);
    CHECK(r.transport.commands[1].value == Catch::Approx(90.0));
    // A pattern of the same scene sets the scene's tempo again (the BPM/QUANTIZE tempo does not stay).
    r.sw.setFollowSceneBpm(true);
    r.sw.request(1, 4);
    REQUIRE(r.runUntilSwitch());
    REQUIRE(r.transport.commands.size() == 3);
    CHECK(r.transport.commands[2].value == Catch::Approx(90.0));
}

TEST_CASE("scene.switch.masks: the new pattern's mute/solo masks reach the mixer at the switch frame", "[scene]")
{
    Rig r;
    r.sw.setPatternMuteSolo(0, 2, 0x0003, 0x0010);
    r.step(); // the first block sends the current pattern's (empty) masks once
    REQUIRE(r.mixer.masks.size() == 1);
    CHECK(r.mixer.masks[0].mute == 0);
    r.clock.play();
    r.runUntilPpq(0.5);
    r.sw.request(0, 2);
    REQUIRE(r.runUntilSwitch());
    REQUIRE(r.mixer.masks.size() == 2);
    CHECK(r.mixer.masks[1].mute == 0x0003);
    CHECK(r.mixer.masks[1].solo == 0x0010);
    CHECK(r.mixer.masks[1].frame == r.timing.boundary.frame);
    CHECK(r.mixer.scenes.empty()); // same scene: the strips keep their parameter block
    // Editing the playing pattern's masks: heard at the next block start; another pattern's edit is not sent.
    r.sw.setPatternMuteSolo(0, 2, 0x0001, 0);
    r.sw.setPatternMuteSolo(0, 9, 0xFFFF, 0);
    r.step();
    REQUIRE(r.mixer.masks.size() == 3);
    CHECK(r.mixer.masks[2].mute == 0x0001);
    CHECK(r.mixer.masks[2].frame == 0);
    r.step();
    CHECK(r.mixer.masks.size() == 3);
}

TEST_CASE("scene.switch.switchable: blocked switching ignores requests and holds a queued one", "[scene]")
{
    Rig r;
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.request(0, 4);
    r.sw.applyQueue(static_cast<float>(engine::seq::kQueueBlock));
    CHECK_FALSE(r.sw.switchable());
    r.sw.request(0, 6); // ignored (SCN-023 / SCN-051)
    r.runUntilPpq(9.0);
    CHECK(r.lastSwitchFrame == -1);
    CHECK(r.sw.state().pendingPattern == 4);
    r.sw.applyQueue(static_cast<float>(engine::seq::kQueueUnblock));
    REQUIRE(r.runUntilSwitch());
    CHECK(r.lastSwitchFrame == frameOf(12.0, 120.0));
    CHECK(r.timing.pattern == 4);
}

TEST_CASE("scene.switch.events: every switch reports SwitchDone (scene × kPatterns + pattern) once", "[scene]")
{
    Rig r;
    r.sw.request(2, 9);
    r.step();
    r.step();
    REQUIRE(r.events.events.size() == 1);
    CHECK(r.events.events[0].kind == engine::EngineEvent::Kind::SwitchDone);
    CHECK(r.events.events[0].value == 2 * engine::seq::kPatterns + 9);
}

TEST_CASE("scene.switch.wrap: passes wrap without a boundary; a shortened pattern and a locate keep the grid",
          "[scene]")
{
    Rig r;
    r.clock.play();
    r.runUntilPpq(40.1);
    CHECK_FALSE(r.timing.boundary.has);
    CHECK(r.timing.patternStartPpq == Catch::Approx(40.0).margin(1e-12)); // pass 11 of a 16-step pattern
    CHECK(r.sw.stepAt(41.3) == 5);
    r.sw.setPatternLength(0, 0, 8); // 2 beats: passes at 40, 42, …
    r.runUntilPpq(43.0);
    CHECK(r.timing.patternStartPpq == Catch::Approx(42.0).margin(1e-12));
    // A locate backwards (and CONTINUE) steps back whole passes.
    r.clock.play(5.0);
    r.clock.startEdge = false;
    r.step();
    CHECK(r.timing.patternStartPpq == Catch::Approx(4.0).margin(1e-12));
    // The playhead feed's fields.
    r.sw.request(0, 3);
    CHECK(r.sw.state().scene == 0);
    CHECK(r.sw.state().pattern == 0);
    CHECK(r.sw.stepAt(5.3) == 5);
    CHECK(r.sw.state().pendingScene == 0);
    CHECK(r.sw.state().pendingPattern == 3);
}

TEST_CASE("scene.switch.precount: counting in plays no pattern — a switch is immediate, the pass starts at PPQ 0",
          "[scene]")
{
    Rig r;
    r.clock.play(-4.0); // a 1-bar pre-count (PPQ −4 … 0)
    r.clock.preCount = true;
    r.step();
    CHECK(r.timing.patternStartPpq == 0.0);
    r.sw.request(0, 2);
    r.step();
    CHECK(r.last.switched);
    CHECK_FALSE(r.timing.boundary.has);
    CHECK(r.timing.patternStartPpq == 0.0);
    r.runUntilPpq(-0.01);
    r.clock.preCount = false;
    r.sw.request(0, 5); // queued in the block that crosses PPQ 0: lands on PPQ 0 exactly
    REQUIRE(r.runUntilSwitch(4));
    CHECK(r.timing.boundary.ppq == Catch::Approx(0.0).margin(1e-12));
    CHECK(r.lastSwitchFrame == frameOf(4.0, 120.0)); // frame 0 of the clock started at PPQ −4
}

TEST_CASE("scene.switch.resident: per-scene and per-pattern state is addressed by index, never shared", "[scene]")
{
    engine::seq::ScenePatternSwitcher sw;
    sw.setSceneBpm(3, 95.0f);
    sw.setPatternLength(3, 7, 40);
    sw.setPatternMuteSolo(3, 7, 0x00F0, 0x0001);
    CHECK(sw.sceneBpm(3) == 95.0f);
    CHECK(sw.sceneBpm(4) == 0.0f);
    CHECK(sw.patternLength(3, 7) == 40);
    CHECK(sw.patternLength(4, 7) == 16);
    CHECK(sw.patternMute(4, 7) == 0);
    CHECK(sw.patternSolo(4, 7) == 0);
    sw.setPatternLength(3, 7, 200);
    CHECK(sw.patternLength(3, 7) == 64);
    sw.request(engine::kScenes, 0); // out of range: ignored
    CHECK(sw.state().pendingScene == -1);
}

TEST_CASE("scene.switch.units: OFF switches at the next block start, BEAT at the next beat of the pass", "[scene]")
{
    Rig r;
    r.sw.setUnit(SwitchUnit::Off);
    r.clock.play();
    r.runUntilPpq(1.1);
    const auto at = r.clock.block;
    r.sw.request(0, 2);
    REQUIRE(r.step().switched);
    CHECK(r.lastSwitchFrame == at * engine::kBlockFrames);
    CHECK(r.timing.boundary.has);
    CHECK(r.timing.boundary.frame == 0);
    CHECK(r.timing.patternStartPpq == r.timing.boundary.ppq); // RESTART: step 1 on the block start

    Rig b;
    b.sw.setUnit(SwitchUnit::Beat);
    b.clock.play();
    b.runUntilPpq(1.1); // inside beat 2
    b.sw.request(0, 1);
    REQUIRE(b.runUntilSwitch());
    CHECK(b.lastSwitchFrame == frameOf(2.0, 120.0));
    // A 6-step pattern (1.5 beats) ends its second beat early.
    Rig s;
    s.sw.setUnit(SwitchUnit::Beat);
    s.sw.setPatternLength(0, 0, 6); // lint-ok: steps
    s.clock.play();
    s.runUntilPpq(1.1);
    s.sw.request(0, 1);
    REQUIRE(s.runUntilSwitch());
    CHECK(s.lastSwitchFrame == frameOf(1.5, 120.0));
}

TEST_CASE("scene.switch.scoped_boundaries: installScenePatterns and sample-accurate +-0 frame Step/Bar/Pattern",
          "[scene][twl]")
{
    std::array<std::uint8_t, engine::kTracks> tp {};
    for (int t = 0; t < engine::kTracks; ++t)
        tp[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(t % 4);
    tp[15] = 25; // OOB -> falls back to scenePattern

    // Step boundary (±0 frames)
    {
        Rig r;
        r.sw.installScenePatterns(0, 6, tp);
        r.sw.installScenePatterns(-1, 2, tp);             // OOB scene ignored
        r.sw.installScenePatterns(base::kScenes, 2, tp);  // OOB scene ignored
        CHECK(r.sw.activePatternFor(0, 15) == 6);
        CHECK(r.sw.activePatternFor(0, 3) == 3);

        r.sw.setUnit(SwitchUnit::Step);
        r.clock.play();
        r.runUntilPpq(1.1); // inside step 5 (1.0..1.25)
        CHECK(r.timing.activeTrackPattern[3] == 3);
        CHECK(r.timing.activeTrackPattern[15] == 6);

        r.sw.requestForScope(model::PatternScope::Track, 0, 3, 11);
        CHECK(r.sw.queuedPatternFor(0, 3) == 11);
        REQUIRE(r.runUntilSwitch());
        CHECK(r.lastSwitchFrame == frameOf(1.25, 120.0));
        CHECK(r.sw.lastSwitchFrame() == r.timing.boundary.frame);
        CHECK(r.timing.boundary.has);
        CHECK(r.sw.activePatternFor(0, 3) == 11);
        CHECK(r.sw.activePatternFor(0, 2) == 2); // other tracks untouched
        CHECK(r.timing.activeTrackPattern[3] == 11);
        CHECK(r.sw.queuedPatternFor(0, 3) == -1);
    }

    // Bar boundary (±0 frames)
    {
        Rig r;
        r.sw.installScenePatterns(0, 1, tp);
        r.sw.setUnit(SwitchUnit::Bar);
        r.sw.setPatternLength(0, 0, 32); // 2 bars
        r.clock.play();
        r.runUntilPpq(0.4);
        r.sw.requestForScope(model::PatternScope::Scene, 0, 0, 9);
        REQUIRE(r.runUntilSwitch());
        CHECK(r.lastSwitchFrame == frameOf(4.0, 120.0));
        CHECK(r.sw.lastSwitchFrame() == r.timing.boundary.frame);
        for (int t = 0; t < engine::kTracks; ++t)
        {
            CHECK(r.sw.activePatternFor(0, t) == 9);
            CHECK(r.timing.activeTrackPattern[static_cast<std::size_t>(t)] == 9);
            CHECK(r.sw.queuedPatternFor(0, t) == -1);
        }
    }

    // Pattern boundary (±0 frames)
    {
        Rig r;
        r.sw.setUnit(SwitchUnit::Pattern);
        r.clock.play();
        r.runUntilPpq(1.5);
        r.sw.requestForScope(model::PatternScope::Global, 0, 0, 13);
        REQUIRE(r.runUntilSwitch());
        CHECK(r.lastSwitchFrame == frameOf(4.0, 120.0));
        CHECK(r.sw.lastSwitchFrame() == r.timing.boundary.frame);
        for (int s = 0; s < base::kScenes; ++s)
            for (int t = 0; t < engine::kTracks; ++t)
            {
                CHECK(r.sw.activePatternFor(s, t) == 13);
                CHECK(r.sw.queuedPatternFor(s, t) == -1);
            }
    }
}

TEST_CASE("scene.switch.scoped_multi_and_cancel: same-block Global->Scene->Track priority, cancelScoped, and SCN-024",
          "[scene][twl]")
{
    // Same-block multi-scope requests (Global -> Scene -> Track) land atomically at boundary.
    {
        Rig r;
        r.sw.setUnit(SwitchUnit::Bar);
        r.sw.setPatternLength(0, 0, 32);
        r.clock.play();
        r.runUntilPpq(0.5);

        r.sw.requestForScope(model::PatternScope::Global, 0, 0, 4);
        r.sw.requestForScope(model::PatternScope::Scene, 0, 0, 7);
        r.sw.requestForScope(model::PatternScope::Track, 0, 5, 11);

        CHECK(r.sw.queuedPatternFor(0, 5) == 11);
        CHECK(r.sw.queuedPatternFor(0, 2) == 7);
        CHECK(r.sw.queuedPatternFor(3, 2) == 4);

        REQUIRE(r.runUntilSwitch());
        CHECK(r.lastSwitchFrame == frameOf(4.0, 120.0));
        CHECK(r.sw.lastSwitchFrame() == r.timing.boundary.frame);
        CHECK(r.sw.activePatternFor(0, 5) == 11);
        CHECK(r.timing.activeTrackPattern[5] == 11);
        for (int t = 0; t < engine::kTracks; ++t)
        {
            if (t != 5)
            {
                CHECK(r.sw.activePatternFor(0, t) == 7);
                CHECK(r.timing.activeTrackPattern[static_cast<std::size_t>(t)] == 7);
            }
        }
        CHECK(r.sw.activePatternFor(1, 0) == 4);
        CHECK(r.sw.activePatternFor(15, 15) == 4);
        for (int s = 0; s < base::kScenes; ++s)
            for (int t = 0; t < engine::kTracks; ++t)
                CHECK(r.sw.queuedPatternFor(s, t) == -1);
    }

    // Cancellation before boundary (SCN-021) at Track, Scene, and Global scopes.
    {
        Rig r;
        r.clock.play();
        r.runUntilPpq(1.0);
        r.sw.requestForScope(model::PatternScope::Global, 0, 0, 6);
        r.sw.requestForScope(model::PatternScope::Scene, 0, 0, 8);
        r.sw.requestForScope(model::PatternScope::Track, 0, 2, 13);

        r.sw.cancelScoped(model::PatternScope::Track, 0, 2);
        CHECK(r.sw.queuedPatternFor(0, 2) == -1);
        CHECK(r.sw.queuedPatternFor(0, 3) == 8);
        CHECK(r.sw.queuedPatternFor(1, 0) == 6);

        r.sw.cancelScoped(model::PatternScope::Scene, 0, 0);
        for (int t = 0; t < engine::kTracks; ++t)
            CHECK(r.sw.queuedPatternFor(0, t) == -1);
        CHECK(r.sw.queuedPatternFor(1, 0) == 6);

        r.sw.cancelScoped(model::PatternScope::Global, 0, 0);
        for (int s = 0; s < base::kScenes; ++s)
            for (int t = 0; t < engine::kTracks; ++t)
                CHECK(r.sw.queuedPatternFor(s, t) == -1);

        r.runUntilPpq(9.0);
        CHECK(r.lastSwitchFrame == -1);
        CHECK(r.sw.activePatternFor(0, 0) == 0);
    }

    // Stopped = immediate switch (SCN-024) for scoped requests.
    {
        Rig r;
        r.step();
        r.sw.requestForScope(model::PatternScope::Track, 0, 9, 14);
        const auto res = r.step();
        CHECK(res.switched);
        CHECK(res.frame == 0);
        CHECK(r.sw.lastSwitchFrame() == 0);
        CHECK_FALSE(r.timing.boundary.has);
        CHECK(r.sw.activePatternFor(0, 9) == 14);
        CHECK(r.sw.queuedPatternFor(0, 9) == -1);
        CHECK(r.timing.activeTrackPattern[9] == 14);
    }
}

TEST_CASE("scene.switch.scoped_guards_and_rt: OOB bounds, non-finite PPQ, switchable=false, and zero RT allocations",
          "[scene][twl]")
{
    engine::seq::ScenePatternSwitcher sw;

    // OOB scene / track / pattern guards.
    sw.requestForScope(model::PatternScope::Track, -1, 0, 3);
    sw.requestForScope(model::PatternScope::Track, base::kScenes, 0, 3);
    sw.requestForScope(model::PatternScope::Track, 0, -1, 3);
    sw.requestForScope(model::PatternScope::Track, 0, engine::kTracks, 3);
    sw.requestForScope(model::PatternScope::Track, 0, 0, -1);
    sw.requestForScope(model::PatternScope::Track, 0, 0, base::kPatterns);
    sw.requestForScope(model::PatternScope::Scene, -1, 0, 3);
    sw.requestForScope(model::PatternScope::Scene, base::kScenes, 0, 3);
    sw.requestForScope(model::PatternScope::Global, 0, 0, base::kPatterns);
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < engine::kTracks; ++t)
            CHECK(sw.queuedPatternFor(s, t) == -1);

    CHECK(sw.activePatternFor(-1, 0) == 0);
    CHECK(sw.activePatternFor(base::kScenes, 0) == 0);
    CHECK(sw.activePatternFor(0, -1) == 0);
    CHECK(sw.activePatternFor(0, engine::kTracks) == 0);
    CHECK(sw.queuedPatternFor(-1, 0) == -1);
    CHECK(sw.queuedPatternFor(base::kScenes, 0) == -1);
    CHECK(sw.queuedPatternFor(0, -1) == -1);
    CHECK(sw.queuedPatternFor(0, engine::kTracks) == -1);

    // switchable == false ignores scoped requests.
    sw.setSwitchable(false);
    sw.requestForScope(model::PatternScope::Track, 0, 1, 5);
    CHECK(sw.queuedPatternFor(0, 1) == -1);
    sw.setSwitchable(true);

    // Non-finite PPQ or inverted PPQ range while playing never triggers bogus switch or UB.
    {
        engine::BlockBuffers::Timing timing {};
        scenetest::FakeTransport tr;
        scenetest::FakeMixer mx;
        scenetest::FakeEvents ev;
        sw.requestForScope(model::PatternScope::Track, 0, 1, 5);

        for (double badPpq : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                              -std::numeric_limits<double>::infinity()})
        {
            engine::BlockContext ctx {};
            ctx.sampleRate = 44100.0;
            ctx.frames = engine::kBlockFrames;
            ctx.bpm = 120.0;
            ctx.playing = true;
            ctx.ppqStart = badPpq;
            ctx.ppqEnd = badPpq;
            const auto res = sw.process(ctx, timing, tr, mx, ev);
            CHECK_FALSE(res.switched);
            CHECK_FALSE(timing.boundary.has);
            CHECK(sw.queuedPatternFor(0, 1) == 5);
        }

        engine::BlockContext reversed {};
        reversed.sampleRate = 44100.0;
        reversed.frames = engine::kBlockFrames;
        reversed.bpm = 120.0;
        reversed.playing = true;
        reversed.ppqStart = 2.0;
        reversed.ppqEnd = 1.0;
        const auto res = sw.process(reversed, timing, tr, mx, ev);
        CHECK_FALSE(res.switched);
    }

    // Zero RT allocations under ScopedRealtimeThread across 500 blocks.
    {
        scenetest::Clock clock;
        engine::seq::ScenePatternSwitcher rtSw;
        engine::BlockBuffers::Timing timing {};
        std::array<std::uint8_t, engine::kTracks> tp {};
        tp.fill(2);
        clock.play();
        base::rt::ScopedRealtimeThread rt;
        for (int blk = 0; blk < 500; ++blk)
        {
            if (blk % 64 == 0)
                rtSw.installScenePatterns(0, 1, tp);
            if (blk % 32 == 10)
                rtSw.requestForScope(model::PatternScope::Track, 0, blk % engine::kTracks, (blk / 32) % base::kPatterns);
            if (blk % 32 == 15)
                rtSw.cancelScoped(model::PatternScope::Track, 0, blk % engine::kTracks);
            (void) rtSw.advance(clock.next(), timing);
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
}
