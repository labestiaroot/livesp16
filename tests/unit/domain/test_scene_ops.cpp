// domain::scenes: the SCENE MANAGER's copy / paste / swap / delete of scenes, patterns, step ranges and tracks, the
// scene name and the selection — each edit one undo step restored bit-exactly, refusals as null.
#include "domain/SceneOps.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

using namespace domain::scenes;

namespace
{
bool run(edit::CommandBus& bus, std::unique_ptr<edit::Command> c)
{
    if (! c)
        return false;
    bus.execute(std::move(c));
    return true;
}

// A project with some content: scene 1 named, pattern 1 of scene 1 with triggers and a lock on track 3.
std::unique_ptr<model::Project> sample()
{
    auto p = model::newProject();
    auto& s = p->scenes[0];
    s.name = "INTRO";
    s.tracks[2].volume = 77;
    auto& pat = s.patterns[0];
    pat.length = 16;
    for (int st = 0; st < 16; st += 4)
        pat.cells[2][static_cast<std::size_t>(st)].trig = model::Trig::Full;
    pat.setLock(model::StepLock {4, 2, model::LockSlot::Volume, 30.0, model::LockChange::Revert});
    pat.trackMutes[2] = true;
    return p;
}

const model::Pattern& pattern(const edit::CommandBus& b, int s, int p)
{
    return b.project().scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(p)];
}
} // namespace

TEST_CASE("scenes: scene copy / paste / swap / delete and undo")
{
    edit::CommandBus bus(sample());
    const auto original = bus.project();
    CHECK(hasContent(bus.project(), 0));
    CHECK_FALSE(hasContent(bus.project(), 1));

    Clipboard clip;
    CHECK_FALSE(clip.pasteScene(bus.project(), 1)); // empty clipboard
    REQUIRE(clip.copyScene(bus.project(), 0));
    CHECK_FALSE(clip.pastePattern(bus.project(), 1, 0)); // another kind
    CHECK_FALSE(clip.pasteScene(bus.project(), 0));      // no change
    REQUIRE(run(bus, clip.pasteScene(bus.project(), 5)));
    CHECK(bus.project().scenes[5] == original.scenes[0]);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    REQUIRE(run(bus, swapScenes(bus.project(), 0, 3)));
    CHECK(bus.project().scenes[3].name == "INTRO");
    CHECK(bus.project().scenes[0] == original.scenes[3]);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);
    CHECK_FALSE(swapScenes(bus.project(), 1, 1));
}

TEST_CASE("scenes: pattern copy / paste / swap / delete")
{
    edit::CommandBus bus(sample());
    const auto original = bus.project();
    Clipboard clip;
    REQUIRE(clip.copyPattern(bus.project(), 0, 0));
    REQUIRE(run(bus, clip.pastePattern(bus.project(), 2, 7)));
    CHECK(pattern(bus, 2, 7) == original.scenes[0].patterns[0]);
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 0, 0, 1)));
    CHECK(pattern(bus, 0, 1) == original.scenes[0].patterns[0]);
    CHECK(pattern(bus, 0, 0) == model::Pattern {});
    CHECK_FALSE(resetPattern(bus.project(), 0, 0)); // already the default
    REQUIRE(run(bus, resetPattern(bus.project(), 0, 1)));
    CHECK_FALSE(hasContent(pattern(bus, 0, 1)));
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    REQUIRE(run(bus, resetScene(bus.project(), 0)));
    CHECK(bus.project().scenes[0] == defaultScene(0));
    CHECK_FALSE(resetScene(bus.project(), 0));
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);
}

TEST_CASE("scenes: a pattern's motion lanes move with it")
{
    auto proj = sample();
    auto& t3 = proj->scenes[0].tracks[2];
    t3.motion.push_back(model::MotionLane {"filter.cutoff", 0, {{0.0, 0.25}, {8.0, 0.75}}, {}});
    t3.motion.push_back(model::MotionLane {"pan", 3, {{2.0, -10.0}}, {}});
    edit::CommandBus bus(std::move(proj));
    const auto original = bus.project();
    const auto lanes = [&](int s, int t) -> const std::vector<model::MotionLane>& {
        return bus.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].motion;
    };
    const auto count = [&](int s, int t, int pat) {
        return std::count_if(lanes(s, t).begin(), lanes(s, t).end(), [&](const auto& l) { return l.pattern == pat; });
    };

    // Swap in one scene: pattern 1's lane goes to 2, pattern 4's lane stays.
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 0, 0, 1)));
    CHECK(count(0, 2, 0) == 0);
    CHECK(count(0, 2, 1) == 1);
    CHECK(count(0, 2, 3) == 1);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // Swap across scenes: the lane goes to the other scene's track.
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 0, 1, 5)));
    CHECK(count(0, 2, 0) == 0);
    REQUIRE(count(1, 2, 5) == 1);
    CHECK(lanes(1, 2).back().points.size() == 2);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // Paste brings the lanes, delete drops them.
    Clipboard clip;
    REQUIRE(clip.copyPattern(bus.project(), 0, 0));
    REQUIRE(run(bus, clip.pastePattern(bus.project(), 0, 7)));
    CHECK(count(0, 2, 0) == 1);
    CHECK(count(0, 2, 7) == 1);
    CHECK_FALSE(clip.pastePattern(bus.project(), 0, 7)); // nothing left to change
    REQUIRE(run(bus, resetPattern(bus.project(), 0, 0)));
    CHECK(count(0, 2, 0) == 0);
    CHECK(count(0, 2, 7) == 1);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // A pattern with lanes but no steps still swaps (the lanes are its content).
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 3, 0, 4)));
    CHECK(count(0, 2, 4) == 1);
    CHECK_FALSE(swapPatterns(bus.project(), 0, 5, 0, 6)); // both empty
}

TEST_CASE("scenes: step ranges wrap at the pattern length (EDT-005)")
{
    edit::CommandBus bus(sample());
    const auto original = bus.project();
    Clipboard clip;
    REQUIRE(clip.copySteps(bus.project(), 0, 0, 2, 4, 4)); // steps 5–8 of track 3: a trigger and a lock on step 5
    CHECK_FALSE(clip.copySteps(bus.project(), 0, 0, 2, 62, 4)); // past the matrix
    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 0, 0, 5, 14))); // onto track 6 from step 15: wraps to 15, 16, 1, 2
    const auto& p = pattern(bus, 0, 0);
    CHECK(p.cells[5][14].trig == model::Trig::Full);
    CHECK(p.cells[5][15].empty());
    CHECK(p.cells[5][0].empty());
    REQUIRE(p.lock(14, 5, model::LockSlot::Volume) != nullptr);
    CHECK(p.lock(14, 5, model::LockSlot::Volume)->value == 30.0);
    CHECK(p.lock(4, 2, model::LockSlot::Volume) != nullptr); // the source keeps its lock

    REQUIRE(run(bus, clearSteps(bus.project(), 0, 0, -1, 0, 16)));
    CHECK_FALSE(hasContent(pattern(bus, 0, 0)));
    CHECK(pattern(bus, 0, 0).locks.empty());
    CHECK_FALSE(clearSteps(bus.project(), 0, 0, -1, 0, 16)); // nothing left
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // A 32-step span into a 16-step pattern keeps its matrix positions (EDT-006).
    REQUIRE(clip.copySteps(bus.project(), 0, 0, -1, 0, 32));
    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 1, 0, -1, 8)));
    CHECK(pattern(bus, 1, 0).cells[2][8].trig == model::Trig::Full);
    CHECK(pattern(bus, 1, 0).cells[2][20].trig == model::Trig::Full); // step 13 → 21, beyond the length, kept
}

TEST_CASE("scenes: tracks with and without their sequence, the pool check")
{
    edit::CommandBus bus(sample());
    const auto original = bus.project();
    Clipboard clip;
    REQUIRE(clip.copyTrack(bus.project(), 0, 2, true));
    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 1, 9, true)));
    const auto& s1 = bus.project().scenes[1];
    CHECK(s1.tracks[9].volume == 77);
    CHECK(s1.patterns[0].cells[9][0].trig == model::Trig::Full);
    CHECK(s1.patterns[0].trackMutes[9]);
    REQUIRE(s1.patterns[0].lock(4, 9, model::LockSlot::Volume) != nullptr);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 1, 9, false))); // the settings only
    CHECK(bus.project().scenes[1].tracks[9].volume == 77);
    CHECK_FALSE(hasContent(bus.project().scenes[1].patterns[0]));
    REQUIRE(bus.undo());

    REQUIRE(run(bus, resetTrack(bus.project(), 0, 2, true)));
    CHECK(bus.project().scenes[0].tracks[2] == defaultTrack(2));
    CHECK_FALSE(hasContent(pattern(bus, 0, 0)));
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // A track that plays a sample the pool does not know (a clip from another project) is refused.
    auto other = sample();
    other->scenes[0].tracks[2].playback.sample = "sha:unknown";
    Clipboard foreign;
    REQUIRE(foreign.copyTrack(*other, 0, 2, false));
    CHECK_FALSE(foreign.pasteTrack(bus.project(), 0, 4, false));
}

TEST_CASE("scenes: name and selection")
{
    edit::CommandBus bus(sample());
    REQUIRE(run(bus, renameScene(bus.project(), 1, "VERSE")));
    CHECK(bus.project().scenes[1].name == "VERSE");
    CHECK_FALSE(renameScene(bus.project(), 1, "VERSE"));
    REQUIRE(run(bus, renameScene(bus.project(), 1, std::string(40, 'x'))));
    CHECK(bus.project().scenes[1].name.size() == kMaxSceneName);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].name.empty());

    const auto depth = bus.history().undoDepth();
    REQUIRE(run(bus, setCurrent(bus.project(), 4, 2)));
    CHECK(bus.project().settings.currentScene == 4);
    CHECK(bus.project().settings.currentPattern == 2);
    CHECK(bus.history().undoDepth() == depth); // a selection is not an undo step
    CHECK_FALSE(setCurrent(bus.project(), 4, 2));

    // A pattern of a scene with a SCENE BPM sets the tempo; a scene without one keeps it.
    const double tempo = bus.project().settings.tempo;
    REQUIRE(run(bus, setCurrent(bus.project(), 3, 0)));
    CHECK(bus.project().settings.tempo == tempo);
    auto withBpm = sample();
    withBpm->scenes[5].bpm = 93.5;
    edit::CommandBus bpmBus(std::move(withBpm));
    REQUIRE(run(bpmBus, setCurrent(bpmBus.project(), 5, 1)));
    CHECK(bpmBus.project().settings.tempo == 93.5);
}
