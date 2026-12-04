// Two-layer model contracts (PR-TWL-01): 16x16 RackBus defaults, PatternScope, and Project::effectivePattern clamping.
#include "base/Limits.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>

TEST_CASE("two-layer model: RackBus, Track::rackBus, Scene and PatternScope defaults", "[model][two-layer]")
{
    STATIC_REQUIRE(base::kRackBuses == 16);
    STATIC_REQUIRE(model::PatternScope::Global != model::PatternScope::Scene);
    STATIC_REQUIRE(model::PatternScope::Scene != model::PatternScope::Track);
    STATIC_REQUIRE(model::PatternScope::Global != model::PatternScope::Track);

    const model::RackBus defBus;
    CHECK(defBus.name.empty());
    CHECK(defBus.colour == -1);
    CHECK(defBus.volume == 100);
    CHECK(defBus.pan == 0);
    CHECK_FALSE(defBus.mute);
    CHECK_FALSE(defBus.solo);
    CHECK(defBus.sendA == 0);
    CHECK(defBus.sendB == 0);
    CHECK(defBus.output == model::OutputAssign::Master);
    CHECK(defBus.launchQuantize == model::QuantizeUnit::Pattern);

    const model::Track defTrack;
    CHECK(defTrack.rackBus == -1);

    const auto proj = model::newProject();
    CHECK(proj->settings.patternScope == model::PatternScope::Global);
    CHECK(proj->settings.currentPattern == 0);

    for (std::size_t s = 0; s < proj->scenes.size(); ++s)
    {
        const auto& sc = proj->scenes[s];
        CHECK(sc.scenePattern == 0);
        CHECK(sc.rackBuses.size() == static_cast<std::size_t>(base::kRackBuses));
        for (const auto& bus : sc.rackBuses)
            CHECK(bus == defBus);
        for (std::size_t t = 0; t < sc.tracks.size(); ++t)
        {
            CHECK(sc.trackPatterns[t] == 0);
            CHECK(sc.tracks[t].rackBus == -1);
        }
    }
}

TEST_CASE("two-layer model: Project::effectivePattern resolves Global, Scene and Track scopes", "[model][two-layer]")
{
    auto proj = model::newProject();
    proj->settings.currentPattern = 7;

    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& sc = proj->scenes[static_cast<std::size_t>(s)];
        sc.scenePattern = static_cast<std::uint8_t>((s + 3) % base::kPatterns);
        for (int t = 0; t < base::kTracks; ++t)
            sc.trackPatterns[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>((s * 3 + t + 1) % base::kPatterns);
    }

    SECTION("Global scope ignores scenePattern and trackPatterns")
    {
        proj->settings.patternScope = model::PatternScope::Global;
        for (int s = 0; s < base::kScenes; ++s)
            for (int t = 0; t < base::kTracks; ++t)
                CHECK(proj->effectivePattern(s, t) == 7);
    }

    SECTION("Scene scope ignores currentPattern and trackPatterns")
    {
        proj->settings.patternScope = model::PatternScope::Scene;
        for (int s = 0; s < base::kScenes; ++s)
        {
            const int expected = (s + 3) % base::kPatterns;
            for (int t = 0; t < base::kTracks; ++t)
                CHECK(proj->effectivePattern(s, t) == expected);
        }
    }

    SECTION("Track scope resolves per-scene per-track patterns")
    {
        proj->settings.patternScope = model::PatternScope::Track;
        for (int s = 0; s < base::kScenes; ++s)
            for (int t = 0; t < base::kTracks; ++t)
                CHECK(proj->effectivePattern(s, t) == (s * 3 + t + 1) % base::kPatterns);
    }
}

TEST_CASE("two-layer model: Project::effectivePattern clamps out-of-bounds indices and pattern values",
          "[model][two-layer]")
{
    auto proj = model::newProject();
    proj->scenes[0].scenePattern = 2;
    proj->scenes[base::kScenes - 1].scenePattern = 13;
    proj->scenes[0].trackPatterns[0] = 4;
    proj->scenes[0].trackPatterns[base::kTracks - 1] = 6;
    proj->scenes[base::kScenes - 1].trackPatterns[0] = 9;
    proj->scenes[base::kScenes - 1].trackPatterns[base::kTracks - 1] = 14;

    SECTION("Out-of-bounds scene and track indices clamp safely across all scopes")
    {
        proj->settings.patternScope = model::PatternScope::Global;
        proj->settings.currentPattern = 5;
        CHECK(proj->effectivePattern(-1, -1) == 5);
        CHECK(proj->effectivePattern(-100, 100) == 5);
        CHECK(proj->effectivePattern(base::kScenes, base::kTracks) == 5);
        CHECK(proj->effectivePattern(std::numeric_limits<int>::min(), std::numeric_limits<int>::max()) == 5);

        proj->settings.patternScope = model::PatternScope::Scene;
        CHECK(proj->effectivePattern(-1, -50) == 2);
        CHECK(proj->effectivePattern(std::numeric_limits<int>::min(), 99) == 2);
        CHECK(proj->effectivePattern(base::kScenes, -1) == 13);
        CHECK(proj->effectivePattern(std::numeric_limits<int>::max(), 99) == 13);

        proj->settings.patternScope = model::PatternScope::Track;
        CHECK(proj->effectivePattern(-1, -1) == 4);
        CHECK(proj->effectivePattern(-5, base::kTracks) == 6);
        CHECK(proj->effectivePattern(base::kScenes, -3) == 9);
        CHECK(proj->effectivePattern(999, 999) == 14);
        CHECK(proj->effectivePattern(std::numeric_limits<int>::min(), std::numeric_limits<int>::max()) == 6);
        CHECK(proj->effectivePattern(std::numeric_limits<int>::max(), std::numeric_limits<int>::min()) == 9);
    }

    SECTION("Out-of-bounds pattern values clamp to [0, kPatterns - 1]")
    {
        proj->settings.patternScope = model::PatternScope::Global;
        proj->settings.currentPattern = -1;
        CHECK(proj->effectivePattern(0, 0) == 0);
        proj->settings.currentPattern = std::numeric_limits<int>::min();
        CHECK(proj->effectivePattern(3, 7) == 0);
        proj->settings.currentPattern = base::kPatterns;
        CHECK(proj->effectivePattern(0, 0) == base::kPatterns - 1);
        proj->settings.currentPattern = std::numeric_limits<int>::max();
        CHECK(proj->effectivePattern(15, 15) == base::kPatterns - 1);

        proj->settings.patternScope = model::PatternScope::Scene;
        proj->scenes[0].scenePattern = 16;
        proj->scenes[base::kScenes - 1].scenePattern = 255;
        CHECK(proj->effectivePattern(-2, 0) == base::kPatterns - 1);
        CHECK(proj->effectivePattern(20, 4) == base::kPatterns - 1);

        proj->settings.patternScope = model::PatternScope::Track;
        proj->scenes[0].trackPatterns[0] = 16;
        proj->scenes[base::kScenes - 1].trackPatterns[base::kTracks - 1] = 200;
        CHECK(proj->effectivePattern(-1, -1) == base::kPatterns - 1);
        CHECK(proj->effectivePattern(99, 99) == base::kPatterns - 1);
    }
}
