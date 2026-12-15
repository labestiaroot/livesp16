// PR-C1: tri-state PresetResult parity for setTrackPreset/Mark (domain/PluginState).
// Behavioural tests only: every case links against the compiled domain symbols and
// asserts runtime model state, return codes, and undo history (no source-text checks).
#include "domain/PluginState.h"

#include "base/Limits.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

namespace
{
constexpr int kScene = 3;
constexpr int kTrack = 5;

model::PresetMark makeMark()
{
    model::PresetMark mark;
    mark.name = "Pad";
    mark.origin = model::PresetOrigin::Factory;
    mark.snapshot = "sha256:pad";
    return mark;
}

model::PresetMark makeOtherMark()
{
    model::PresetMark mark;
    mark.name = "Lead";
    mark.origin = model::PresetOrigin::User;
    mark.snapshot = "sha256:lead";
    return mark;
}
} // namespace

TEST_CASE("domain: setTrackPresetResult on an empty plug-in reports EmptyPlugin", "[domain][c1]")
{
    edit::CommandBus bus;
    const auto& plugin = bus.project().scenes[static_cast<std::size_t>(kScene)].tracks[static_cast<std::size_t>(kTrack)].plugin;
    REQUIRE(plugin.id.empty());
    const model::PluginInstrument before = plugin;
    [[maybe_unused]] const auto depth = bus.history().undoDepth();

    const auto result =
        domain::plugins::setTrackPresetResult(bus, kScene, kTrack, "sha256:new", "plugin:pad");
    CHECK(result == domain::plugins::PresetResult::EmptyPlugin);
    CHECK(result != domain::plugins::PresetResult::NoChange);
    CHECK(result != domain::plugins::PresetResult::Applied);
    CHECK_FALSE(domain::plugins::setTrackPreset(bus, kScene, kTrack, "sha256:new", "plugin:pad"));
    CHECK(plugin == before);
    CHECK(bus.history().undoDepth() == depth);
}

TEST_CASE("domain: setTrackPresetMarkResult on an empty plug-in reports EmptyPlugin", "[domain][c1]")
{
    edit::CommandBus bus;
    const auto& plugin = bus.project().scenes[static_cast<std::size_t>(kScene)].tracks[static_cast<std::size_t>(kTrack)].plugin;
    REQUIRE(plugin.id.empty());
    const model::PluginInstrument before = plugin;
    [[maybe_unused]] const auto depth = bus.history().undoDepth();
    const model::PresetMark mark = makeMark();

    const auto result = domain::plugins::setTrackPresetMarkResult(bus, kScene, kTrack, mark);
    CHECK(result == domain::plugins::PresetResult::EmptyPlugin);
    CHECK(result != domain::plugins::PresetResult::NoChange);
    CHECK(result != domain::plugins::PresetResult::Applied);
    CHECK_FALSE(domain::plugins::setTrackPresetMark(bus, kScene, kTrack, mark));
    CHECK(plugin == before);
    CHECK(bus.history().undoDepth() == depth);
}

TEST_CASE("domain: setTrackPresetResult applies once then reports NoChange", "[domain][c1]")
{
    edit::CommandBus bus;
    const auto& plugin = bus.project().scenes[static_cast<std::size_t>(kScene)].tracks[static_cast<std::size_t>(kTrack)].plugin;
    REQUIRE(domain::plugins::setTrackPlugin(bus, kScene, kTrack, "org.example.synth", "Synth"));

    const model::PresetMark mark = makeMark();
    [[maybe_unused]] const auto depth = bus.history().undoDepth();
    const auto applied =
        domain::plugins::setTrackPresetResult(bus, kScene, kTrack, "sha256:pad", "plugin:pad", "LOAD PRESET", &mark);
    CHECK(applied == domain::plugins::PresetResult::Applied);
    CHECK(plugin.state == "sha256:pad");
    CHECK(plugin.preset == "plugin:pad");
    CHECK(plugin.mark == mark);
    CHECK(plugin.id == "org.example.synth");
    CHECK(bus.history().undoDepth() == depth + 1);
    CHECK(bus.undoLabel() == "LOAD PRESET");

    const auto again =
        domain::plugins::setTrackPresetResult(bus, kScene, kTrack, "sha256:pad", "plugin:pad", "LOAD PRESET", &mark);
    CHECK(again == domain::plugins::PresetResult::NoChange);
    CHECK(again != domain::plugins::PresetResult::EmptyPlugin);
    CHECK_FALSE(domain::plugins::setTrackPreset(bus, kScene, kTrack, "sha256:pad", "plugin:pad", "LOAD PRESET", &mark));
    CHECK(bus.history().undoDepth() == depth + 1);

    // A null mark only compares state/preset: identical state/preset is still NoChange.
    const auto nullMark =
        domain::plugins::setTrackPresetResult(bus, kScene, kTrack, "sha256:pad", "plugin:pad");
    CHECK(nullMark == domain::plugins::PresetResult::NoChange);
    CHECK_FALSE(domain::plugins::setTrackPreset(bus, kScene, kTrack, "sha256:pad", "plugin:pad"));
    CHECK(plugin.mark == mark); // the stored mark is kept
    CHECK(bus.history().undoDepth() == depth + 1);

    // Undo restores the pre-preset plug-in, redo reapplies it.
    REQUIRE(bus.undo());
    CHECK(plugin.state.empty());
    CHECK(plugin.preset.empty());
    CHECK(plugin.mark == model::PresetMark{});
    REQUIRE(bus.redo());
    CHECK(plugin.state == "sha256:pad");
    CHECK(plugin.preset == "plugin:pad");
    CHECK(plugin.mark == mark);
}

TEST_CASE("domain: setTrackPresetResult with a custom label names the undo step", "[domain][c1]")
{
    edit::CommandBus bus;
    REQUIRE(domain::plugins::setTrackPlugin(bus, kScene, kTrack, "org.example.synth", "Synth"));
    REQUIRE(domain::plugins::setTrackPresetResult(bus, kScene, kTrack, "sha256:init", "", "INIT PRESET") ==
            domain::plugins::PresetResult::Applied);
    const auto& plugin = bus.project().scenes[static_cast<std::size_t>(kScene)].tracks[static_cast<std::size_t>(kTrack)].plugin;
    CHECK(plugin.state == "sha256:init");
    CHECK(plugin.preset.empty());
    CHECK(bus.undoLabel() == "INIT PRESET");
    REQUIRE(bus.undo());
    CHECK(plugin.state.empty());
    REQUIRE(bus.redo());
    CHECK(plugin.state == "sha256:init");
}

TEST_CASE("domain: setTrackPresetMarkResult applies a new mark then reports NoChange", "[domain][c1]")
{
    edit::CommandBus bus;
    REQUIRE(domain::plugins::setTrackPlugin(bus, kScene, kTrack, "org.example.synth", "Synth"));
    REQUIRE(domain::plugins::setTrackPreset(bus, kScene, kTrack, "sha256:pad", "plugin:pad"));

    const model::PresetMark mark = makeMark();
    [[maybe_unused]] const auto depth = bus.history().undoDepth();
    CHECK(domain::plugins::setTrackPresetMarkResult(bus, kScene, kTrack, mark) ==
          domain::plugins::PresetResult::Applied);
    const auto& plugin = bus.project().scenes[static_cast<std::size_t>(kScene)].tracks[static_cast<std::size_t>(kTrack)].plugin;
    CHECK(plugin.mark == mark);
    CHECK(plugin.state == "sha256:pad"); // the state/preset the mark names is kept
    CHECK(plugin.preset == "plugin:pad");
    CHECK(bus.history().undoDepth() == depth + 1);
    CHECK(bus.undoLabel() == "SAVE PRESET");

    CHECK(domain::plugins::setTrackPresetMarkResult(bus, kScene, kTrack, mark) ==
          domain::plugins::PresetResult::NoChange);
    CHECK_FALSE(domain::plugins::setTrackPresetMark(bus, kScene, kTrack, mark));
    CHECK(bus.history().undoDepth() == depth + 1);

    const model::PresetMark other = makeOtherMark();
    CHECK(domain::plugins::setTrackPresetMarkResult(bus, kScene, kTrack, other) ==
          domain::plugins::PresetResult::Applied);
    CHECK(plugin.mark == other);
    CHECK(bus.history().undoDepth() == depth + 2);

    REQUIRE(bus.undo());
    CHECK(plugin.mark == mark);
    REQUIRE(bus.redo());
    CHECK(plugin.mark == other);
}

TEST_CASE("domain: out-of-range preset calls report EmptyPlugin without touching state", "[domain][c1]")
{
    edit::CommandBus bus;
    REQUIRE(domain::plugins::setTrackPlugin(bus, kScene, kTrack, "org.example.synth", "Synth"));
    REQUIRE(domain::plugins::setTrackPreset(bus, kScene, kTrack, "sha256:pad", "plugin:pad"));
    const auto& plugin = bus.project().scenes[static_cast<std::size_t>(kScene)].tracks[static_cast<std::size_t>(kTrack)].plugin;
    const model::PluginInstrument before = plugin;
    [[maybe_unused]] const auto depth = bus.history().undoDepth();
    const model::PresetMark mark = makeMark();

    const int badScenes[] = {-1, base::kScenes, base::kScenes + 4};
    const int badTracks[] = {-1, base::kTracks, base::kTracks + 4};
    for (const int scene : badScenes)
    {
        CHECK(domain::plugins::setTrackPresetResult(bus, scene, kTrack, "sha256:x", "plugin:x") ==
              domain::plugins::PresetResult::EmptyPlugin);
        CHECK_FALSE(domain::plugins::setTrackPreset(bus, scene, kTrack, "sha256:x", "plugin:x"));
        CHECK(domain::plugins::setTrackPresetMarkResult(bus, scene, kTrack, mark) ==
              domain::plugins::PresetResult::EmptyPlugin);
        CHECK_FALSE(domain::plugins::setTrackPresetMark(bus, scene, kTrack, mark));
    }
    for (const int track : badTracks)
    {
        CHECK(domain::plugins::setTrackPresetResult(bus, kScene, track, "sha256:x", "plugin:x") ==
              domain::plugins::PresetResult::EmptyPlugin);
        CHECK_FALSE(domain::plugins::setTrackPreset(bus, kScene, track, "sha256:x", "plugin:x"));
        CHECK(domain::plugins::setTrackPresetMarkResult(bus, kScene, track, mark) ==
              domain::plugins::PresetResult::EmptyPlugin);
        CHECK_FALSE(domain::plugins::setTrackPresetMark(bus, kScene, track, mark));
    }
    CHECK(domain::plugins::setTrackPresetResult(bus, base::kScenes, base::kTracks, "sha256:x", "plugin:x") ==
          domain::plugins::PresetResult::EmptyPlugin);
    CHECK(domain::plugins::setTrackPresetMarkResult(bus, -2, -7, mark) ==
          domain::plugins::PresetResult::EmptyPlugin);

    CHECK(plugin == before); // the valid track is untouched
    CHECK(bus.history().undoDepth() == depth);
}
