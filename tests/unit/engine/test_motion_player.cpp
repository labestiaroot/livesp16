// The motion lanes in the engine (engine/mod/MotionPlayer): compiling a pattern's lanes, linear / stepped evaluation,
// the playhead against the pattern start, the Motion Override in the matrix and its release.
#include "base/rt/RealtimeContract.h"
#include "engine/mod/MotionPlayer.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <memory>

using engine::mod::buildMotion;
using engine::mod::destroyMotion;
using engine::mod::ModMatrix;
using engine::mod::ModSource;
using engine::mod::MotionPlayer;
using engine::mod::MotionSet;
using params::ParamId;

namespace
{
struct SetDeleter
{
    void operator() (const MotionSet* s) const noexcept { destroyMotion(s); }
};
using SetPtr = std::unique_ptr<const MotionSet, SetDeleter>;

model::MotionLane lane(const char* key, int pattern, std::initializer_list<model::MotionPoint> pts)
{
    model::MotionLane l;
    l.param = key;
    l.pattern = pattern;
    l.points = pts;
    return l;
}

std::unique_ptr<model::Scene> sceneWithLanes()
{
    auto s = std::make_unique<model::Scene>();
    s->patterns[0].length = 16; // lint-ok: a 16-step pattern
    // track 2: volume 0 at step 0 → 127 at step 8 (unsorted on purpose), a lane of pattern 1, an unknown key
    s->tracks[2].motion.push_back(lane("track.volume", 0, {{8.0, 127.0, {}}, {0.0, 0.0, {}}}));
    s->tracks[2].motion.push_back(lane("track.pan", 1, {{0.0, 64.0, {}}}));
    s->tracks[2].motion.push_back(lane("no.such.key", 0, {{0.0, 1.0, {}}}));
    // track 5: an Enum lane (steps)
    s->tracks[5].motion.push_back(lane("lfo.shape", 0, {{0.0, 0.0, {}}, {4.0, 3.0, {}}}));
    return s;
}

engine::BlockContext playingAt(double ppq)
{
    engine::BlockContext c;
    c.playing = true;
    c.ppqStart = ppq;
    c.ppqEnd = ppq + 0.01;
    return c;
}
} // namespace

TEST_CASE("motion.build", "[engine][motion]")
{
    auto scene = sceneWithLanes();
    SetPtr set {buildMotion(*scene, 0)};
    REQUIRE(set != nullptr);
    CHECK(set->length == 16); // lint-ok: the pattern length
    REQUIRE(set->lanes.size() == 2); // the pattern-1 lane and the unknown key are not played
    const auto& vol = set->lanes[0];
    CHECK(vol.track == 2);
    CHECK(vol.dest == ParamId::TrackVolume);
    CHECK_FALSE(vol.stepped);
    REQUIRE(vol.points.size() == 2);
    CHECK(vol.points[0].step == 0.0f); // sorted
    CHECK(vol.points[1].value01 == Catch::Approx(1.0));
    CHECK(set->lanes[1].stepped); // the Enum destination

    CHECK(buildMotion(*scene, 2) == nullptr); // no lane
    model::Scene empty;
    CHECK(buildMotion(empty, 0) == nullptr);
}

TEST_CASE("motion.evaluate", "[engine][motion]")
{
    auto scene = sceneWithLanes();
    SetPtr set {buildMotion(*scene, 0)};
    const auto& vol = set->lanes[0];
    CHECK(engine::mod::motionValueAt(vol, -1.0) == Catch::Approx(0.0));
    CHECK(engine::mod::motionValueAt(vol, 4.0) == Catch::Approx(0.5));
    CHECK(engine::mod::motionValueAt(vol, 12.0) == Catch::Approx(1.0)); // held after the last point
    const auto& shape = set->lanes[1];
    const float at4 = engine::mod::motionValueAt(shape, 4.0);
    CHECK(engine::mod::motionValueAt(shape, 3.9) == Catch::Approx(0.0)); // stepped: no ramp
    CHECK(at4 > 0.0f);
}

TEST_CASE("motion.player", "[engine][motion]")
{
    auto scene = sceneWithLanes();
    SetPtr set {buildMotion(*scene, 0)};
    ModMatrix matrix;
    MotionPlayer player;
    player.install(0, 0, set.get());
    engine::BlockBuffers::Timing timing;
    timing.patternStartPpq = 8.0;

    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(8.0 + 1.0), timing, matrix); // 4 steps into the pattern
    }
    CHECK(player.playheadSteps() == Catch::Approx(4.0));
    CHECK(player.published() == 2);
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.5));
    CHECK(matrix.value(2, ParamId::TrackVolume).hasOverride);

    // The playhead wraps at the pattern's length: 16 + 2 steps → step 2.
    player.process(playingAt(8.0 + 4.5), timing, matrix);
    CHECK(player.playheadSteps() == Catch::Approx(2.0));
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.25));

    // The strip's Override beats the recording.
    matrix.set(2, ParamId::TrackVolume, ModSource::Ribbon, engine::mod::ModKind::Override, 0.9f);
    CHECK(matrix.value(2, ParamId::TrackVolume).override01 == Catch::Approx(0.9));
    matrix.clear(2, ParamId::TrackVolume, ModSource::Ribbon);

    // Stop: everything released.
    engine::BlockContext stopped;
    player.process(stopped, timing, matrix);
    CHECK(player.published() == 0);
    CHECK_FALSE(matrix.modulated(2, ParamId::TrackVolume));
    CHECK_FALSE(matrix.modulated(5, ParamId::LfoShape));

    // Another pattern without lanes: released too.
    player.process(playingAt(9.0), timing, matrix);
    CHECK(player.published() == 2);
    timing.pattern = 3;
    player.process(playingAt(9.0), timing, matrix);
    CHECK(player.published() == 0);
    CHECK_FALSE(matrix.modulated(2, ParamId::TrackVolume));

    // Pre-count plays no motion.
    timing.pattern = 0;
    timing.preCount = true;
    player.process(playingAt(9.0), timing, matrix);
    CHECK(player.published() == 0);
}

TEST_CASE("motion.player: idle fast-return without MotionSet and clean matrix release on deactivation",
          "[engine][motion]")
{
    ModMatrix matrix;
    matrix.prepare();
    MotionPlayer player;
    engine::BlockBuffers::Timing timing;
    timing.scene = 0;
    timing.pattern = 0;
    timing.patternStartPpq = 0.0;

    // Seed an independent LFO entry to ensure idle MotionPlayer neither touches nor disturbs unrelated slots.
    REQUIRE(matrix.set(1, ParamId::TrackPan, ModSource::Lfo, engine::mod::ModKind::Offset, 0.25f));

    // Idle fast-return when no MotionSet is installed: playheadSteps stays untouched at 0.0 and published == 0.
    {
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 8; ++b)
            player.process(playingAt(4.0 + b * 0.25), timing, matrix);
    }
    CHECK(player.published() == 0);
    CHECK(player.playheadSteps() == 0.0);
    CHECK(player.refused() == 0);
    CHECK(matrix.modulated(1, ParamId::TrackPan));
    CHECK(matrix.contribution(1, ParamId::TrackPan, ModSource::Lfo) == Catch::Approx(0.25f));

    // Install a MotionSet, play one block, then deactivate by uninstalling (nullptr) -> clean release & fast idle.
    auto scene = sceneWithLanes();
    SetPtr set {buildMotion(*scene, 0)};
    REQUIRE(set != nullptr);
    player.install(0, 0, set.get());

    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(1.0), timing, matrix);
    }
    REQUIRE(player.published() == 2);
    REQUIRE(matrix.modulated(2, ParamId::TrackVolume));
    REQUIRE(matrix.modulated(5, ParamId::LfoShape));
    const double activeSteps = player.playheadSteps();
    CHECK(activeSteps == Catch::Approx(4.0));

    // Deactivate via uninstalling MotionSet while transport is still playing.
    player.install(0, 0, nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(2.0), timing, matrix);
        player.process(playingAt(3.0), timing, matrix);
    }
    CHECK(player.published() == 0);
    CHECK(player.playheadSteps() == Catch::Approx(activeSteps)); // fast-returned without advancing playhead
    CHECK_FALSE(matrix.modulated(2, ParamId::TrackVolume));
    CHECK_FALSE(matrix.modulated(5, ParamId::LfoShape));
    CHECK(matrix.modulated(1, ParamId::TrackPan));

    // Partial lane removal & explicit releaseAll() also clean up matrix entries without leaving ghosts.
    player.install(0, 0, set.get());
    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(1.0), timing, matrix);
    }
    REQUIRE(player.published() == 2);
    {
        base::rt::ScopedRealtimeThread rt;
        player.releaseAll(matrix);
    }
    CHECK(player.published() == 0);
    CHECK_FALSE(matrix.modulated(2, ParamId::TrackVolume));
    CHECK_FALSE(matrix.modulated(5, ParamId::LfoShape));
}
