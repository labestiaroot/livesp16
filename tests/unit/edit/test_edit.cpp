#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <random>
#include <vector>

using edit::CommandBus;
using edit::SetParam;
using params::ParamId;

namespace
{
base::Scope at(int s, int t)
{
    return base::Scope::ofTrack(base::SceneIndex{s}, base::TrackIndex{t});
}

edit::StepAt step(int s, int p, int t, int i)
{
    return {base::SceneIndex{s}, base::PatternIndex{p}, base::TrackIndex{t}, i};
}

// A bus with a hand-driven clock.
struct Fixture
{
    double now = 0.0;
    CommandBus bus;
    Fixture()
    {
        bus.setClock([this] { return now; });
    }
    void set(ParamId id, base::Scope scope, double v) { bus.execute(std::make_unique<SetParam>(id, scope, v)); }
    const model::Track& track(int s, int t) const
    {
        return bus.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
    }
};
} // namespace

TEST_CASE("edit: a parameter edit undoes and redoes", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(1, 2), 90);
    CHECK(f.track(1, 2).volume == 90);
    CHECK(f.bus.dirty());
    CHECK(f.bus.undoLabel() == "VOLUME");
    REQUIRE(f.bus.undo());
    CHECK(f.track(1, 2).volume == 100);
    CHECK_FALSE(f.bus.dirty());
    REQUIRE(f.bus.redo());
    CHECK(f.track(1, 2).volume == 90);
    CHECK_FALSE(f.bus.redo());
}

TEST_CASE("edit: undo restores a value between the knob's steps exactly", "[edit]")
{
    auto p = model::newProject();
    p->scenes[0].tracks[0].ampEnv.attack = 0.123456789; // as an imported file may have it (knob 15.68)
    CommandBus bus(std::move(p));
    bus.execute(std::make_unique<SetParam>(ParamId::EnvAttack, at(0, 0), 100));
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.attack == Catch::Approx(100.0 / 127.0));
    bus.undo();
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.attack == 0.123456789);
}

TEST_CASE("edit: turns of one knob within 1 s coalesce into one step", "[edit]")
{
    Fixture f;
    for (int v = 101; v <= 110; ++v)
    {
        f.set(ParamId::TrackVolume, at(0, 0), v);
        f.now += 300; // each within 1 s of the last
    }
    CHECK(f.bus.history().undoDepth() == 1);
    f.now += 1500;
    f.set(ParamId::TrackVolume, at(0, 0), 50); // after a pause: a new step
    f.set(ParamId::TrackPan, at(0, 0), 10);    // another parameter: a new step
    f.set(ParamId::TrackVolume, at(0, 1), 20); // another track: a new step
    CHECK(f.bus.history().undoDepth() == 4);
    f.bus.undo();
    f.bus.undo();
    f.bus.undo();
    CHECK(f.track(0, 0).volume == 110);
    f.bus.undo();
    CHECK(f.track(0, 0).volume == 100);
    // Turn, undo, turn: the second turn is its own step.
    Fixture g;
    g.set(ParamId::TrackVolume, at(0, 0), 10);
    g.set(ParamId::TrackPan, at(0, 0), 5);
    g.bus.undo();
    g.set(ParamId::TrackVolume, at(0, 0), 20);
    CHECK(g.bus.history().undoDepth() == 2);
}

TEST_CASE("edit: dirty follows the saved state through undo and redo", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(0, 0), 10);
    f.bus.checkpoint();
    CHECK_FALSE(f.bus.dirty());
    f.set(ParamId::TrackVolume, at(0, 0), 20); // sealed by the checkpoint: its own step
    CHECK(f.bus.dirty());
    f.bus.undo();
    CHECK_FALSE(f.bus.dirty());
    f.bus.undo();
    CHECK(f.bus.dirty());
    f.bus.redo();
    CHECK_FALSE(f.bus.dirty());
}

TEST_CASE("edit: a group is one undo step, inner inverses merge", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(0, 0), 10);
    f.bus.beginGroup("RECORD");
    for (int v = 0; v < 50; ++v)
        f.set(ParamId::TrackPan, at(0, 0), v - 25);
    f.bus.execute(std::make_unique<edit::SetStepCell>(step(0, 0, 0, 3), model::StepCell{model::Trig::Full, 90, 0, 0}));
    CHECK(f.bus.undoLabel() == "RECORD");
    CHECK(f.bus.dirty());
    f.bus.endGroup();
    CHECK(f.bus.history().undoDepth() == 2);
    f.bus.undo();
    CHECK(f.track(0, 0).pan == 0);
    CHECK(f.bus.project().scenes[0].patterns[0].cells[0][3].empty());
    CHECK(f.track(0, 0).volume == 10);
    f.bus.redo();
    CHECK(f.track(0, 0).pan == 24);
    CHECK(f.bus.project().scenes[0].patterns[0].cells[0][3].velocity == 90);
    // undo() while a pass is open ends it and undoes it.
    f.bus.beginGroup("RECORD");
    f.set(ParamId::TrackPan, at(0, 0), -5);
    f.bus.undo();
    CHECK_FALSE(f.bus.inGroup());
    CHECK(f.track(0, 0).pan == 24);
    // An empty group leaves no step.
    const auto depth = f.bus.history().undoDepth();
    f.bus.beginGroup("RECORD");
    f.bus.endGroup();
    CHECK(f.bus.history().undoDepth() == depth);
}

TEST_CASE("edit: step locks set, change and clear, all undoable", "[edit]")
{
    Fixture f;
    const auto s = step(2, 5, 7, 12);
    using Lock = edit::SetStepLock::Lock;
    f.bus.execute(std::make_unique<edit::SetStepLock>(s, model::LockSlot::Volume, Lock{300, model::LockChange::Hold}));
    const auto& pattern = f.bus.project().scenes[2].patterns[5];
    REQUIRE(pattern.lock(12, 7, model::LockSlot::Volume) != nullptr);
    CHECK(pattern.lock(12, 7, model::LockSlot::Volume)->value == 127); // clamped to VOLUME's range
    f.now += 5000;
    f.bus.execute(std::make_unique<edit::SetStepLock>(s, model::LockSlot::Volume, std::nullopt));
    CHECK(pattern.lock(12, 7, model::LockSlot::Volume) == nullptr);
    f.bus.undo();
    CHECK(pattern.lock(12, 7, model::LockSlot::Volume)->change == model::LockChange::Hold);
    f.bus.undo();
    CHECK(pattern.locks.empty());
    CHECK(f.bus.undoLabel().empty());
}

TEST_CASE("edit: exchanging a sub-tree undoes bit-exactly and charges its size", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(4, 9), 33);
    auto track = std::make_unique<model::Track>();
    track->name = std::string(5000, 'x');
    track->motion.push_back({"track.pan", 0, std::vector<model::MotionPoint>(100), {}});
    const auto before = f.bus.project().scenes[4].tracks[9];
    f.bus.execute(
        edit::makeExchange("LOAD TRACK", edit::trackSlot(base::SceneIndex{4}, base::TrackIndex{9}), std::move(track)));
    CHECK(f.track(4, 9).name.size() == 5000);
    CHECK(f.bus.history().bytes() < sizeof(model::Track) + 1000); // holds the small old track (not the 5000-byte name)
    f.bus.undo();
    CHECK(f.track(4, 9) == before);
    CHECK(f.bus.history().bytes() > 5000 + 100 * sizeof(model::MotionPoint)); // the redo holds the big one
    f.bus.redo();
    CHECK(f.track(4, 9).motion.size() == 1);
    CHECK(edit::deepSize(f.track(4, 9)) >= sizeof(model::Track) + 5000 + 100 * sizeof(model::MotionPoint));
}

TEST_CASE("edit: the cap evicts the oldest history, never the newest", "[edit]")
{
    Fixture f;
    f.bus.history().setCapBytes(4 * sizeof(SetParam));
    for (int t = 0; t < 10; ++t)
        f.set(ParamId::TrackVolume, at(0, t), 1);
    CHECK(f.bus.history().undoDepth() == 4);
    CHECK(f.bus.history().evicted() == 6);
    f.bus.history().setCapBytes(1);
    CHECK(f.bus.history().undoDepth() == 1);
    f.bus.undo();
    CHECK(f.track(0, 9).volume == 100);
    CHECK(f.track(0, 8).volume == 1);
}

TEST_CASE("edit: changes reach the hook at once and observers batched", "[edit]")
{
    Fixture f;
    int hookCalls = 0;
    f.bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project&) { hookCalls += c.empty() ? 0 : 1; });
    std::vector<edit::ChangeSet> seen;
    auto sub = f.bus.subscribe([&](const edit::ChangeSet& c) { seen.push_back(c); });
    for (int i = 0; i < 5; ++i)
        f.set(ParamId::TrackVolume, at(3, 3), i);
    f.set(ParamId::ProjectTempo, base::Scope::project(), 99);
    f.bus.execute(std::make_unique<edit::SetStepCell>(step(3, 1, 3, 0), model::StepCell{model::Trig::Half, 1, 0, 0}));
    CHECK(hookCalls == 7);
    CHECK(seen.empty());
    f.bus.flush();
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].params().size() == 2); // each change once
    CHECK(seen[0].touches(ParamId::ProjectTempo));
    CHECK(seen[0].touches(edit::Structure::Cells));
    const auto d = f.bus.takeDirtyChunks();
    CHECK(d.project);
    CHECK(d.scenes.count() == 1);
    CHECK(d.scenes.test(3));
    CHECK_FALSE(f.bus.takeDirtyChunks().any());
    f.bus.undo(); // undo dirties too
    CHECK(f.bus.dirtyChunks().scenes.test(3));
    f.bus.flush();
    CHECK(seen.size() == 2);
    sub.reset();
    f.set(ParamId::TrackVolume, at(0, 0), 1);
    f.bus.flush();
    CHECK(seen.size() == 2);
}

TEST_CASE("edit: an observer may unsubscribe itself or another during delivery", "[edit]")
{
    Fixture f;
    int a = 0, b = 0;
    edit::Subscription subA, subB;
    subA = f.bus.subscribe([&](const edit::ChangeSet&) { ++a, subB.reset(), subA.reset(); });
    subB = f.bus.subscribe([&](const edit::ChangeSet&) { ++b; });
    f.set(ParamId::TrackVolume, at(0, 0), 1);
    f.bus.flush();
    f.set(ParamId::TrackVolume, at(0, 0), 2);
    f.bus.flush();
    CHECK(a == 1);
    CHECK(b == 0);
}

TEST_CASE("edit: replacing the project clears the history", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(0, 0), 1);
    int projectChanges = 0;
    auto sub =
        f.bus.subscribe([&](const edit::ChangeSet& c) { projectChanges += c.touches(edit::Structure::Project); });
    auto next = model::newProject();
    next->settings.tempo = 140;
    f.bus.replaceProject(std::move(next));
    f.bus.flush();
    CHECK(projectChanges == 1);
    CHECK_FALSE(f.bus.canUndo());
    CHECK_FALSE(f.bus.dirty());
    CHECK_FALSE(f.bus.dirtyChunks().any());
    CHECK(f.bus.project().settings.tempo == 140);
}

TEST_CASE("edit: random edits all undo to the start and redo to the end, exactly", "[edit]")
{
    std::mt19937 rng(1234);
    const auto specs = params::catalogue();
    for (int round = 0; round < 4; ++round)
    {
        Fixture f;
        const auto start = std::make_unique<model::Project>(f.bus.project());
        int edits = 0;
        for (int i = 0; i < 400; ++i)
        {
            f.now += static_cast<double>(rng() % 1500);
            const auto& s = specs[rng() % specs.size()];
            const auto scope = at(static_cast<int>(rng() % 16), static_cast<int>(rng() % 16));
            const double v = s.minValue + (s.maxValue - s.minValue) * static_cast<double>(rng() % 1000) / 999.0;
            switch (rng() % 4)
            {
            case 0:
                f.bus.execute(std::make_unique<edit::SetStepLock>(
                    step(scope.scene.value(), static_cast<int>(rng() % 16), scope.track.value(),
                         static_cast<int>(rng() % 64)),
                    static_cast<model::LockSlot>(rng() % model::kLockSlotCount),
                    rng() % 3 == 0 ? std::nullopt : std::optional<edit::SetStepLock::Lock>{{v, {}}}));
                break;
            case 1:
                f.bus.execute(std::make_unique<edit::SetStepCell>(
                    step(scope.scene.value(), static_cast<int>(rng() % 16), scope.track.value(),
                         static_cast<int>(rng() % 64)),
                    model::StepCell{static_cast<model::Trig>(rng() % 4), static_cast<std::uint8_t>(1 + rng() % 127), 0,
                                    0}));
                break;
            default:
                f.bus.execute(std::make_unique<SetParam>(s.id, scope, v));
                break;
            }
            ++edits;
        }
        const auto end = std::make_unique<model::Project>(f.bus.project());
        while (f.bus.undo())
        {
        }
        CHECK(f.bus.project() == *start);
        while (f.bus.redo())
        {
        }
        CHECK(f.bus.project() == *end);
        CHECK(edits == 400);
    }
}

TEST_CASE("edit: the guard refuses a command before it runs, and holds back the undo or redo it refuses", "[edit]")
{
    Fixture f;
    const edit::Command* seen = nullptr;
    bool refuse = false;
    f.bus.setGuard(
        [&](const edit::Command& c)
        {
            seen = &c;
            return refuse;
        });
    const auto before = f.track(2, 3).name;
    const auto slot = edit::trackSlot(base::SceneIndex{2}, base::TrackIndex{3});
    auto renamed = std::make_unique<model::Track>(f.track(2, 3));
    renamed->name = "KICK";
    REQUIRE(f.bus.execute(edit::makeExchange("PASTE TRACK", slot, std::move(renamed))));
    CHECK(f.track(2, 3).name == "KICK");

    refuse = true;
    auto other = std::make_unique<model::Track>(f.track(2, 3));
    other->name = "SNARE";
    CHECK_FALSE(f.bus.execute(edit::makeExchange("PASTE TRACK", slot, std::move(other))));
    CHECK(f.track(2, 3).name == "KICK"); // nothing ran, nothing recorded
    CHECK(f.bus.history().undoDepth() == 1);
    seen = nullptr;
    CHECK_FALSE(f.bus.undo()); // the guard is asked about the entry undo would run, which stays
    CHECK(seen == f.bus.history().nextUndo());
    CHECK(f.track(2, 3).name == "KICK");
    CHECK(f.bus.history().undoDepth() == 1);
    refuse = false;
    REQUIRE(f.bus.undo());
    CHECK(f.track(2, 3).name == before);
    refuse = true;
    CHECK_FALSE(f.bus.redo());
    CHECK(f.bus.history().redoDepth() == 1);
    refuse = false;
    REQUIRE(f.bus.redo());
    CHECK(f.track(2, 3).name == "KICK");
    f.bus.setGuard(nullptr);
    CHECK(f.bus.undo());
}

TEST_CASE("edit: collectExchanged names the scenes and tracks a command replaces whole, also inside groups", "[edit]")
{
    Fixture f;
    auto g = std::make_unique<edit::CommandGroup>("SWAP SCENE");
    g->add(edit::makeExchange("SWAP SCENE", edit::sceneSlot(base::SceneIndex{1}),
                              std::make_unique<model::Scene>(f.bus.project().scenes[4])));
    g->add(edit::makeExchange("SWAP SCENE", edit::trackSlot(base::SceneIndex{4}, base::TrackIndex{7}),
                              std::make_unique<model::Track>(f.track(1, 7))));
    g->add(std::make_unique<SetParam>(ParamId::TrackVolume, at(5, 5), 90)); // a value edit: not an exchange
    edit::ChangeSet out;
    edit::collectExchanged(*g, out);
    REQUIRE(out.structural().size() == 2);
    CHECK(out.structural()[0].kind == edit::Structure::Scene);
    CHECK(out.structural()[0].scope.scene.value() == 1);
    CHECK(out.structural()[1].kind == edit::Structure::Track);
    CHECK(out.structural()[1].scope.scene.value() == 4);
    CHECK(out.structural()[1].scope.track.value() == 7);
    CHECK(out.params().empty());
    out.clear();
    edit::collectExchanged(SetParam(ParamId::TrackVolume, at(1, 1), 50), out);
    CHECK(out.empty());
    // An exchange's inverse is an exchange of the same slot: the history entry names it too.
    f.bus.execute(std::move(g));
    out.clear();
    REQUIRE(f.bus.history().nextUndo() != nullptr);
    edit::collectExchanged(*f.bus.history().nextUndo(), out);
    CHECK(out.structural().size() == 2);
}
