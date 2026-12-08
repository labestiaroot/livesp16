// Two-layer edit commands (PR-TWL-01): SetPatternForScope, SetTrackRackBus, and SetRackBus contracts,
// boundary clamping, ChangeSet/DirtyChunks, DeepSize, coalescing, and bit-exact Undo/Redo.
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/DeepSize.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace
{
struct BusFixture
{
    double now = 0.0;
    edit::CommandBus bus;

    BusFixture()
    {
        bus.setClock([this] { return now; });
    }
};

model::RackBus makeCustomBus(std::string name, int colour, int volume, int pan, int sendA, int sendB, bool mute,
                             bool solo, model::OutputAssign output, model::QuantizeUnit quant)
{
    model::RackBus b;
    b.name = std::move(name);
    b.colour = colour;
    b.volume = volume;
    b.pan = pan;
    b.sendA = sendA;
    b.sendB = sendB;
    b.mute = mute;
    b.solo = solo;
    b.output = output;
    b.launchQuantize = quant;
    return b;
}
} // namespace

TEST_CASE("two-layer commands: SetPatternForScope transitions, preserves heterogeneity, and undoes/redoes bit-exactly",
          "[edit][two-layer]")
{
    BusFixture f;
    const auto initial = std::make_unique<model::Project>(f.bus.project());

    // Build heterogeneous pattern routing across scenes and tracks.
    REQUIRE(f.bus.execute(std::make_unique<edit::SetPatternForScope>(model::PatternScope::Track, 1, 3, 5)));
    CHECK(f.bus.undoLabel() == "TRACK PATTERN");
    CHECK(f.bus.project().settings.patternScope == model::PatternScope::Track);
    CHECK(f.bus.project().settings.currentPattern == 0);
    CHECK(f.bus.project().scenes[1].scenePattern == 0);
    CHECK(f.bus.project().scenes[1].trackPatterns[3] == 5);
    CHECK(f.bus.project().scenes[1].trackPatterns[4] == 0);
    CHECK(f.bus.project().effectivePattern(1, 3) == 5);
    CHECK(f.bus.project().effectivePattern(1, 4) == 0);

    auto dirty = f.bus.takeDirtyChunks();
    CHECK(dirty.project);
    CHECK(dirty.scenes.count() == 1);
    CHECK(dirty.scenes.test(1));

    REQUIRE(f.bus.execute(std::make_unique<edit::SetPatternForScope>(model::PatternScope::Track, 4, 9, 12)));
    CHECK(f.bus.project().effectivePattern(4, 9) == 12);
    CHECK(f.bus.project().effectivePattern(1, 3) == 5);
    dirty = f.bus.takeDirtyChunks();
    CHECK(dirty.project);
    CHECK(dirty.scenes.count() == 1);
    CHECK(dirty.scenes.test(4));

    // Scene scope mutates only the target scene (both scenePattern and all 16 trackPatterns of that scene).
    REQUIRE(f.bus.execute(std::make_unique<edit::SetPatternForScope>(model::PatternScope::Scene, 2, 0, 8)));
    CHECK(f.bus.undoLabel() == "SCENE PATTERN");
    CHECK(f.bus.project().settings.patternScope == model::PatternScope::Scene);
    CHECK(f.bus.project().scenes[2].scenePattern == 8);
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(f.bus.project().scenes[2].trackPatterns[static_cast<std::size_t>(t)] == 8);
    // Other scenes' heterogeneous state stays intact.
    CHECK(f.bus.project().scenes[1].trackPatterns[3] == 5);
    CHECK(f.bus.project().scenes[4].trackPatterns[9] == 12);
    dirty = f.bus.takeDirtyChunks();
    CHECK(dirty.project);
    CHECK(dirty.scenes.count() == 1);
    CHECK(dirty.scenes.test(2));

    // Another Track edit on top of the Scene state, then snapshot before Global override.
    REQUIRE(f.bus.execute(std::make_unique<edit::SetPatternForScope>(model::PatternScope::Track, 2, 7, 14)));
    CHECK(f.bus.project().scenes[2].scenePattern == 8);
    CHECK(f.bus.project().scenes[2].trackPatterns[7] == 14);
    CHECK(f.bus.project().scenes[2].trackPatterns[6] == 8);
    (void) f.bus.takeDirtyChunks();

    const auto heterogeneous = std::make_unique<model::Project>(f.bus.project());

    // Global overrides all scenes & tracks.
    REQUIRE(f.bus.execute(std::make_unique<edit::SetPatternForScope>(model::PatternScope::Global, 0, 0, 11)));
    CHECK(f.bus.undoLabel() == "GLOBAL PATTERN");
    const auto globalState = std::make_unique<model::Project>(f.bus.project());
    CHECK(globalState->settings.patternScope == model::PatternScope::Global);
    CHECK(globalState->settings.currentPattern == 11);
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto& sc = globalState->scenes[static_cast<std::size_t>(s)];
        CHECK(sc.scenePattern == 11);
        for (int t = 0; t < base::kTracks; ++t)
        {
            CHECK(sc.trackPatterns[static_cast<std::size_t>(t)] == 11);
            CHECK(globalState->effectivePattern(s, t) == 11);
        }
    }
    dirty = f.bus.takeDirtyChunks();
    CHECK(dirty.project);
    CHECK(dirty.scenes.count() == static_cast<std::size_t>(base::kScenes));

    // Undo Global -> restores exact heterogeneous state across all scenes/tracks and PatternScope::Track.
    REQUIRE(f.bus.undo());
    CHECK(f.bus.project() == *heterogeneous);
    CHECK(f.bus.redoLabel() == "GLOBAL PATTERN");

    // Redo Global -> restores exact Global state.
    REQUIRE(f.bus.redo());
    CHECK(f.bus.project() == *globalState);

    // Undo all the way back to initial project, then redo back to globalState.
    while (f.bus.undo())
    {
    }
    CHECK(f.bus.project() == *initial);
    CHECK_FALSE(f.bus.dirty());

    while (f.bus.redo())
    {
    }
    CHECK(f.bus.project() == *globalState);
}

TEST_CASE("two-layer commands: SetPatternForScope clamping, ChangeSet and coalescing", "[edit][two-layer]")
{
    BusFixture f;

    // Out-of-bounds scene, track, and pattern are clamped safely at construction.
    auto oobLow = std::make_unique<edit::SetPatternForScope>(model::PatternScope::Track, -50, -20, -9);
    CHECK(oobLow->kind() == edit::CommandKind::SetPatternForScope);
    CHECK(oobLow->scene() == 0);
    CHECK(oobLow->track() == 0);
    CHECK(oobLow->pattern() == 0);
    CHECK(oobLow->sizeBytes() == sizeof(edit::SetPatternForScope));

    auto oobHigh = std::make_unique<edit::SetPatternForScope>(model::PatternScope::Track, 999, 999, 999);
    CHECK(oobHigh->scene() == base::kScenes - 1);
    CHECK(oobHigh->track() == base::kTracks - 1);
    CHECK(oobHigh->pattern() == base::kPatterns - 1);

    edit::ChangeSet cs;
    oobHigh->collectChanges(cs);
    REQUIRE(cs.structural().size() == 2);
    CHECK(cs.structural()[0].kind == edit::Structure::Pattern);
    CHECK(cs.structural()[0].scope == base::Scope::project());
    CHECK(cs.structural()[0].pattern == base::PatternIndex {base::kPatterns - 1});
    CHECK(cs.structural()[1].kind == edit::Structure::Pattern);
    CHECK(cs.structural()[1].scope ==
          base::Scope::ofTrack(base::SceneIndex {base::kScenes - 1}, base::TrackIndex {base::kTracks - 1}));

    REQUIRE(f.bus.execute(std::move(oobHigh)));
    CHECK(f.bus.project().scenes[base::kScenes - 1].trackPatterns[base::kTracks - 1] == base::kPatterns - 1);

    // Coalescing behavior when Coalesce::Yes is explicitly requested.
    BusFixture g;
    REQUIRE(g.bus.execute(
        std::make_unique<edit::SetPatternForScope>(model::PatternScope::Track, 1, 2, 3, edit::Coalesce::Yes)));
    g.now += 200;
    REQUIRE(g.bus.execute(
        std::make_unique<edit::SetPatternForScope>(model::PatternScope::Track, 1, 2, 9, edit::Coalesce::Yes)));
    CHECK(g.bus.history().undoDepth() == 1);
    CHECK(g.bus.project().scenes[1].trackPatterns[2] == 9);

    // Different track does not coalesce.
    g.now += 100;
    REQUIRE(g.bus.execute(
        std::make_unique<edit::SetPatternForScope>(model::PatternScope::Track, 1, 3, 4, edit::Coalesce::Yes)));
    CHECK(g.bus.history().undoDepth() == 2);

    // Different scope does not coalesce.
    g.now += 100;
    REQUIRE(g.bus.execute(
        std::make_unique<edit::SetPatternForScope>(model::PatternScope::Scene, 1, 3, 6, edit::Coalesce::Yes)));
    CHECK(g.bus.history().undoDepth() == 3);

    // Same scene in Scene scope coalesces within window.
    g.now += 100;
    REQUIRE(g.bus.execute(
        std::make_unique<edit::SetPatternForScope>(model::PatternScope::Scene, 1, 0, 10, edit::Coalesce::Yes)));
    CHECK(g.bus.history().undoDepth() == 3);
    CHECK(g.bus.project().scenes[1].scenePattern == 10);

    // Undo restores step-by-step back to Global / 0.
    REQUIRE(g.bus.undo());
    CHECK(g.bus.project().settings.patternScope == model::PatternScope::Track);
    CHECK(g.bus.project().scenes[1].trackPatterns[3] == 4);
    REQUIRE(g.bus.undo());
    CHECK(g.bus.project().scenes[1].trackPatterns[3] == 0);
    REQUIRE(g.bus.undo());
    CHECK(g.bus.project().settings.patternScope == model::PatternScope::Global);
    CHECK(g.bus.project().scenes[1].trackPatterns[2] == 0);
}

TEST_CASE("two-layer commands: SetProjectAfs updates global AFS with clamping, ChangeSet and Undo/Redo",
          "[edit][two-layer]")
{
    BusFixture f;
    model::AfsSettings afs;
    afs.enabled = true;
    afs.routeMode = model::AfsRouteMode::Post;
    afs.sendMode = 9;
    afs.targetKind = model::AfsTargetKind::Rack;
    afs.targetRack = 99;
    afs.sendTrack = 5;

    REQUIRE(f.bus.execute(std::make_unique<edit::SetProjectAfs>(afs)));
    CHECK(f.bus.undoLabel() == "ANALOG FILTER");
    CHECK(f.bus.project().settings.afs.enabled);
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(f.bus.project().settings.afs.targetRack == base::kRacks - 1);
    CHECK(f.bus.project().settings.afs.sendTrack == -1);
    CHECK(f.bus.project().settings.afs.sendMode == 1);

    const auto dirty = f.bus.takeDirtyChunks();
    CHECK(dirty.project);
    CHECK(dirty.scenes.none());

    REQUIRE(f.bus.undo());
    CHECK_FALSE(f.bus.project().settings.afs.enabled);
    REQUIRE(f.bus.redo());
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
}

TEST_CASE("two-layer commands: SetRackBus fields, clamping, DeepSize tracking, coalescing, ChangeSet and Undo/Redo",
          "[edit][two-layer]")
{
    BusFixture f;

    const auto custom = makeCustomBus("Drums", 5, 112, -24, 40, 88, true, true, model::OutputAssign::Out34,
                                      model::QuantizeUnit::Bar);
    REQUIRE(f.bus.execute(std::make_unique<edit::SetRackBus>(4, custom)));
    CHECK(f.bus.undoLabel() == "RACK BUS");
    CHECK(f.bus.project().scenes[4].bus == custom);

    const auto dirty = f.bus.takeDirtyChunks();
    CHECK_FALSE(dirty.project);
    CHECK(dirty.scenes.count() == 1);
    CHECK(dirty.scenes.test(4));

    // Coalescing on same bus within 1s preserves the original default inverse.
    f.now += 300;
    auto updated = custom;
    updated.volume = 64;
    updated.pan = 32;
    updated.mute = false;
    REQUIRE(f.bus.execute(std::make_unique<edit::SetRackBus>(4, updated)));
    CHECK(f.bus.history().undoDepth() == 1);
    CHECK(f.bus.project().scenes[4].bus == updated);

    REQUIRE(f.bus.undo());
    CHECK(f.bus.project().scenes[4].bus == model::RackBus {});
    REQUIRE(f.bus.redo());
    CHECK(f.bus.project().scenes[4].bus == updated);

    // Out-of-bounds field clamping + index clamping.
    const auto rawExtreme = makeCustomBus("Extreme", -99, -50, -200, -10, 500, false, true, model::OutputAssign::Mono8,
                                          model::QuantizeUnit::Off);
    auto clampedLow = std::make_unique<edit::SetRackBus>(-3, -7, rawExtreme, edit::Coalesce::No);
    CHECK(clampedLow->kind() == edit::CommandKind::SetRackBus);
    CHECK(clampedLow->scene() == 0);
    CHECK(clampedLow->bus() == 0);
    CHECK(clampedLow->value().colour == -1);
    CHECK(clampedLow->value().volume == 0);
    CHECK(clampedLow->value().pan == -64);
    CHECK(clampedLow->value().sendA == 0);
    CHECK(clampedLow->value().sendB == 127);

    const auto rawHigh = makeCustomBus("High", 99, 999, 200, 999, -1, true, false, model::OutputAssign::Out78,
                                       model::QuantizeUnit::Beat);
    auto clampedHigh = std::make_unique<edit::SetRackBus>(99, 99, rawHigh, edit::Coalesce::No);
    CHECK(clampedHigh->scene() == base::kRacks - 1);
    CHECK(clampedHigh->bus() == base::kRacks - 1);
    CHECK(clampedHigh->value().colour == model::kPaletteColours - 1);
    CHECK(clampedHigh->value().volume == 127);
    CHECK(clampedHigh->value().pan == 64);
    CHECK(clampedHigh->value().sendA == 127);
    CHECK(clampedHigh->value().sendB == 0);

    edit::ChangeSet cs;
    clampedHigh->collectChanges(cs);
    REQUIRE(cs.structural().size() == 1);
    CHECK(cs.structural()[0].kind == edit::Structure::RackBus);
    CHECK(cs.structural()[0].scope == base::Scope::ofScene(base::SceneIndex {base::kRacks - 1}));
    CHECK_FALSE(cs.dirty().project);
    CHECK(cs.dirty().scenes.test(base::kRacks - 1));

    REQUIRE(f.bus.execute(std::move(clampedLow)));
    REQUIRE(f.bus.execute(std::move(clampedHigh)));
    CHECK(f.bus.project().scenes[0].bus.volume == 0);
    CHECK(f.bus.project().scenes[0].bus.pan == -64);
    CHECK(f.bus.project().scenes[base::kRacks - 1].bus.colour == model::kPaletteColours - 1);
    CHECK(f.bus.project().scenes[base::kRacks - 1].bus.volume == 127);
    CHECK(f.bus.project().scenes[base::kRacks - 1].bus.pan == 64);
    CHECK(f.bus.project().scenes[base::kRacks - 1].bus.sendA == 127);
    CHECK(f.bus.project().scenes[base::kRacks - 1].bus.sendB == 0);

    // DeepSize tracking: long bus name past SSO increases sizeBytes() and UndoStack::bytes() accurately.
    BusFixture mem;
    auto bigBus = makeCustomBus(std::string(4096, 'R'), 2, 80, 10, 15, 25, false, false, model::OutputAssign::Master,
                                model::QuantizeUnit::Step);
    auto bigCmd = std::make_unique<edit::SetRackBus>(2, bigBus, edit::Coalesce::No);
    const std::size_t expectedBigSize = sizeof(edit::SetRackBus) + edit::heapBytes(bigCmd->value());
    CHECK(bigCmd->sizeBytes() == expectedBigSize);
    CHECK(expectedBigSize >= sizeof(edit::SetRackBus) + 4096);

    REQUIRE(mem.bus.execute(std::move(bigCmd)));
    // Undo entry holds the small default RackBus (zero heap bytes).
    CHECK(mem.bus.history().bytes() == sizeof(edit::SetRackBus));

    // Undo moves the 4 KiB RackBus onto the redo stack; history::bytes() reflects the large redo entry.
    REQUIRE(mem.bus.undo());
    CHECK(mem.bus.history().bytes() >= sizeof(edit::SetRackBus) + 4096);
    CHECK(mem.bus.project().scenes[2].bus == model::RackBus {});

    // Redo moves the small RackBus back to undo.
    REQUIRE(mem.bus.redo());
    CHECK(mem.bus.project().scenes[2].bus == bigBus);
    CHECK(mem.bus.history().bytes() == sizeof(edit::SetRackBus));
}
