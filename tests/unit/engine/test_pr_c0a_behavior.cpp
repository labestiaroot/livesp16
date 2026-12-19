// PR-C0a behavioral checks: arrangement.loop STOP/LOOP and scene.switchMode CONTINUE/RESTART.
#include "ArrTestUtil.h"
#include "SceneTestUtil.h"

#include <catch_amalgamated.hpp>

#include <vector>

using namespace arrtest;

namespace
{
const std::vector<Row> kTwoRows {
    {0, 0, 8, 1, 0.0f},
    {0, 1, 8, 1, 0.0f},
};

void playFromTop(SongRig& rig)
{
    rig.run(4); // stopped: the first row is cued
    rig.origin = rig.clock.block * engine::kBlockFrames;
    rig.clock.command({engine::TransportCmd::Play, 0.0});
}

int switchesTo(const SongRig& rig, const Row& row)
{
    int n = 0;
    for (const auto& s : rig.switches)
        n += (s.scene == row.scene && s.pattern == row.pattern) ? 1 : 0;
    return n;
}

struct SwitchRun
{
    engine::seq::SwitchResult result {};
    double startBefore = 0.0; // pattern start just before the request
    double startAfter = 0.0;  // pattern start after the switch
    int pattern = 0;
};

// Plays scene 0 pattern 0, requests pattern 1 mid-pass, and reports where the new pattern starts.
SwitchRun runSwitch(bool cont)
{
    namespace es = engine::seq;
    scenetest::Clock clock;
    es::ScenePatternSwitcher sw;
    sw.setContinue(cont);
    sw.setUnit(es::SwitchUnit::Beat); // a mid-pattern boundary: the phase carried by CONTINUE is visible
    sw.setPatternLength(0, 0, 16);
    sw.setPatternLength(0, 1, 16);

    engine::BlockBuffers::Timing timing {};
    scenetest::FakeMixer mixer;
    scenetest::FakeEvents events;
    scenetest::FakeTransport transport;

    clock.play(0.0);
    auto ctx = clock.next();
    timing.preCount = 0;
    sw.process(ctx, timing, transport, mixer, events);
    for (int i = 0; i < 8; ++i)
    {
        ctx = clock.next();
        timing.preCount = 0;
        sw.process(ctx, timing, transport, mixer, events);
    }

    SwitchRun out;
    out.startBefore = sw.state().patternStartPpq;
    sw.request(0, 1);
    for (int i = 0; i < 4000 && ! out.result.switched; ++i)
    {
        ctx = clock.next();
        timing.preCount = 0;
        out.result = sw.process(ctx, timing, transport, mixer, events);
    }
    out.startAfter = sw.state().patternStartPpq;
    out.pattern = sw.state().pattern;
    return out;
}
} // namespace

TEST_CASE("PR-C0a: arrangement.loop STOP stops at song end and LOOP restarts at row 0",
          "[engine][pr-c0a][arrangement][loop]")
{
    // STOP (default): ends at song end, transport stops, no wrap.
    {
        SongRig rig;
        rig.seq.setLoop(false);
        setSong(rig, kTwoRows);
        playFromTop(rig);
        const auto want = expectRows(kTwoRows, 120.0);
        rig.run(want.endFrame / 64 + 60);
        CHECK(rig.clock.stops() >= 1);
        CHECK_FALSE(rig.seq.active());
        CHECK(rig.seq.playing().row == -1);
        // Last switch is cue back to row 0 at stop.
        REQUIRE_FALSE(rig.switches.empty());
        CHECK(rig.switches.back().scene == 0);
        CHECK(rig.switches.back().pattern == 0);
        // Row 1 played once: no second pass after the stop.
        CHECK(switchesTo(rig, kTwoRows[1]) == 1);
    }

    // LOOP: plays row 1 again after end (wrap to row 0).
    {
        SongRig rig;
        rig.seq.setLoop(true);
        setSong(rig, kTwoRows);
        playFromTop(rig);
        const auto want = expectRows(kTwoRows, 120.0);
        rig.run(2 * (want.endFrame / 64) + 100); // a second pass and more
        CHECK(rig.clock.stops() == 0);
        CHECK(rig.seq.active());
        // Row 1 was reached again on the second pass: the song wrapped to row 0 instead of stopping.
        CHECK(switchesTo(rig, kTwoRows[1]) >= 2);
    }
}

TEST_CASE("PR-C0a: scene.switchMode CONTINUE keeps pattern position while RESTART resets on switch",
          "[engine][pr-c0a][scene][switchmode]")
{
    const auto restart = runSwitch(false);
    const auto cont = runSwitch(true);
    REQUIRE(restart.result.switched);
    REQUIRE(cont.result.switched);
    CHECK(restart.pattern == 1);
    CHECK(cont.pattern == 1);

    // RESTART: the new pattern's step 1 sits on the switch boundary (phase dropped, start moves forward).
    CHECK(restart.startAfter > restart.startBefore);
    // CONTINUE: the in-pattern position is carried, so the pattern start stays where it was.
    CHECK(cont.startAfter == Catch::Approx(cont.startBefore));
    CHECK(cont.startAfter < restart.startAfter);
}
