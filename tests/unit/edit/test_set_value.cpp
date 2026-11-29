// edit::SetValue<T>: a model value replaced through the bus, undone exactly; consecutive edits of one target coalesce
// within the window, other targets and other value types never merge with it, Coalesce::No stays one step each.
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

namespace
{
edit::ExchangeSlot<model::Lfo> lfoAt(int scene, int track)
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::Lfo& {
                return p.scenes[static_cast<std::size_t>(w.scope.scene.value())]
                    .tracks[static_cast<std::size_t>(w.scope.track.value())]
                    .lfo;
            },
            {edit::Structure::LfoTarget, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), {}}};
}
edit::ExchangeSlot<double> lfoSpeedAt(int scene, int track)
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> double& {
                return p.scenes[static_cast<std::size_t>(w.scope.scene.value())]
                    .tracks[static_cast<std::size_t>(w.scope.track.value())]
                    .lfo.speed;
            },
            {edit::Structure::Track, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), {}}};
}
model::Lfo withDestination(const model::Project& p, std::string d)
{
    auto l = p.scenes[0].tracks[2].lfo;
    l.destination = std::move(d);
    return l;
}
} // namespace

TEST_CASE("edit: SetValue replaces a value, undo and redo are exact, edits of one target coalesce", "[edit]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    std::vector<edit::Structure> seen;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project&) {
        for (const auto& s : c.structural())
            seen.push_back(s.kind);
    });
    const auto before = bus.project().scenes[0].tracks[2].lfo;
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 2), withDestination(bus.project(), "track.pan")));
    now = 100;
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 2), withDestination(bus.project(), "track.volume")));
    CHECK(bus.project().scenes[0].tracks[2].lfo.destination == "track.volume");
    CHECK(seen == std::vector<edit::Structure> {edit::Structure::LfoTarget, edit::Structure::LfoTarget});
    CHECK(bus.history().undoDepth() == 1); // one coalesced step
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].tracks[2].lfo == before);
    REQUIRE(bus.redo());
    CHECK(bus.project().scenes[0].tracks[2].lfo.destination == "track.volume");

    // Another track, a field inside the same struct (same address, other type) and Coalesce::No: separate steps.
    now = 200;
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 3), withDestination(bus.project(), "track.pan")));
    bus.execute(edit::makeSetValue("SPEED", lfoSpeedAt(0, 3), 40.0));
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 2), withDestination(bus.project(), "x"), edit::Coalesce::No));
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 2), withDestination(bus.project(), "y"), edit::Coalesce::No));
    CHECK(bus.history().undoDepth() == 5);
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].tracks[2].lfo.destination == "x");
}
