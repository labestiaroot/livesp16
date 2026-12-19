// PR-C1 forensic QA (tests-only, MVVM-C1 / P1-05): executable coverage of the pure viewmodel projections
// TransportBpmView (projectTransportBpm) and RackCursorView (Global Rack cursor reconciliation).
// Boundary fuzzing: zero, negative, NaN, +-Inf, float min/max, out-of-range sync sources and scenes.
#include "viewmodel/TransportView.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <limits>
#include <string_view>
#include <type_traits>

namespace
{
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
constexpr float kInf = std::numeric_limits<float>::infinity();
constexpr float kLowest = std::numeric_limits<float>::lowest();
constexpr float kMinPositive = std::numeric_limits<float>::min();
constexpr float kMax = std::numeric_limits<float>::max();
constexpr double kProjectTempo = 120.0;

using viewmodel::projectTransportBpm;
} // namespace

TEST_CASE("pr_c1: TransportBpmView and RackCursorView default invariants", "[pr_c1][viewmodel][transport]")
{
    STATIC_REQUIRE(std::is_default_constructible_v<viewmodel::TransportBpmView>);
    STATIC_REQUIRE(std::is_default_constructible_v<viewmodel::RackCursorView>);
    STATIC_REQUIRE(std::is_trivially_copyable_v<viewmodel::TransportBpmView>);
    STATIC_REQUIRE(std::is_trivially_copyable_v<viewmodel::RackCursorView>);

    const viewmodel::TransportBpmView bpm;
    CHECK(bpm.effectiveBpm == 120.0);
    CHECK(bpm.syncBadge.empty());
    CHECK_FALSE(bpm.syncLost);

    const viewmodel::RackCursorView cursor;
    CHECK(cursor.focusedScene == -1);
    CHECK(cursor.previewRack == -1);
    CHECK(cursor.playingScene == 0);
    CHECK_FALSE(cursor.isFocused());
    CHECK(cursor.effectiveRack() == 0);
}

TEST_CASE("pr_c1: projectTransportBpm free-run picks the finite positive engine feed, else the project tempo",
          "[pr_c1][viewmodel][transport][bpm]")
{
    SECTION("a finite positive feed wins over the project tempo")
    {
        const auto v = projectTransportBpm(kProjectTempo, 128.5f, 0, 0.0f, false);
        CHECK(v.effectiveBpm == 128.5);
        CHECK(v.effectiveBpm == static_cast<double>(128.5f));
        CHECK(v.syncBadge.empty());
        CHECK_FALSE(v.syncLost);

        CHECK(projectTransportBpm(kProjectTempo, kMinPositive, 0, 0.0f, false).effectiveBpm ==
              static_cast<double>(kMinPositive));
        CHECK(projectTransportBpm(kProjectTempo, kMax, 0, 0.0f, false).effectiveBpm == static_cast<double>(kMax));
    }

    SECTION("zero, negative, NaN and infinite feeds fall back to the project tempo")
    {
        for (const float feed : {0.0f, -0.0f, -1.0f, kLowest, kNaN, kInf, -kInf})
            CHECK(projectTransportBpm(kProjectTempo, feed, 0, 0.0f, false).effectiveBpm == kProjectTempo);
    }

    SECTION("project tempo boundaries pass through untouched when the feed is invalid")
    {
        for (const double tempo : {0.0, -1.0, 1e-300, kProjectTempo, 1e300,
                                   std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest()})
            CHECK(projectTransportBpm(tempo, kNaN, 0, 0.0f, false).effectiveBpm == tempo);
        CHECK(std::isnan(projectTransportBpm(std::numeric_limits<double>::quiet_NaN(), kNaN, 0, 0.0f, false)
                             .effectiveBpm));
        CHECK(std::isinf(projectTransportBpm(std::numeric_limits<double>::infinity(), kInf, 0, 0.0f, false)
                             .effectiveBpm));
    }
}

TEST_CASE("pr_c1: projectTransportBpm sync badge, lost gating and sync-BPM override", "[pr_c1][viewmodel][transport][sync]")
{
    struct BadgeCase
    {
        int source;
        std::string_view badge;
    };
    const BadgeCase badges[] = {
        {0, {}}, {1, "LINK"}, {2, "MIDI"}, {3, "MIDI"}, {4, "AUDIO"}, {5, {}}, {-1, {}}, {-100, {}},
        {std::numeric_limits<int>::max(), {}},
    };
    for (const auto& b : badges)
    {
        const auto v = projectTransportBpm(kProjectTempo, 130.0f, b.source, 0.0f, true);
        CHECK(v.syncBadge == b.badge);
        CHECK(v.syncLost == ! b.badge.empty()); // lost only means something while a source is followed
        CHECK(v.effectiveBpm == 130.0);         // no sync tempo: the feed stands
    }

    SECTION("the followed source's tempo overrides the feed")
    {
        CHECK(projectTransportBpm(100.0, 130.0f, 2, 90.0f, false).effectiveBpm == 90.0);
        CHECK(projectTransportBpm(100.0, 130.0f, 1, kMinPositive, false).effectiveBpm ==
              static_cast<double>(kMinPositive));
        CHECK(projectTransportBpm(100.0, 130.0f, 4, kMax, false).effectiveBpm == static_cast<double>(kMax));
    }

    SECTION("an invalid sync tempo never overrides the feed")
    {
        for (const float sync : {0.0f, -0.0f, -1.0f, kLowest, kNaN, kInf, -kInf})
            CHECK(projectTransportBpm(100.0, 130.0f, 2, sync, false).effectiveBpm == 130.0);
    }

    SECTION("no followed source: the sync tempo is ignored")
    {
        CHECK(projectTransportBpm(100.0, 130.0f, 0, 90.0f, false).effectiveBpm == 130.0);
        CHECK(projectTransportBpm(100.0, 130.0f, -1, 90.0f, false).effectiveBpm == 130.0);
        CHECK(projectTransportBpm(100.0, 130.0f, 5, 90.0f, false).effectiveBpm == 130.0);
    }

    SECTION("syncLost is only reported together with a badge")
    {
        CHECK(projectTransportBpm(120.0, 120.0f, 1, 120.0f, true).syncLost);
        CHECK_FALSE(projectTransportBpm(120.0, 120.0f, 1, 120.0f, false).syncLost);
        CHECK_FALSE(projectTransportBpm(120.0, 120.0f, 0, 120.0f, true).syncLost);
        CHECK_FALSE(projectTransportBpm(120.0, 120.0f, 9, 120.0f, true).syncLost);
    }
}

TEST_CASE("pr_c1: RackCursorView effectiveRack is focused > preview > playing, wrapped into 0..15",
          "[pr_c1][viewmodel][rack]")
{
    CHECK(base::kScenes == 16);

    struct CursorCase
    {
        int focused;
        int preview;
        int playing;
        int expected;
    };
    const CursorCase cases[] = {
        {0, 5, 7, 0},      // focused wins
        {15, -1, -1, 15},  // focused boundary
        {-1, 5, 7, 5},     // Global preview wins
        {-1, 15, 7, 15},   // preview boundary
        {-1, -1, 7, 7},    // nothing else: playing scene
        {-1, -1, 0, 0},    //
        {-1, -1, 16, 0},   // playing wraps (two layers of 16)
        {-1, -1, 17, 1},   //
        {-1, -1, 31, 15},  //
        {-1, -1, -1, 15},  // negative masks into 0..15
        {16, 5, 7, 5},     // focused out of range falls through
        {-2, -1, 16, 0},   //
        {16, 16, 3, 3},    // both invalid: playing
        {16, 17, 3, 3},    // preview out of range
    };
    for (const auto& c : cases)
    {
        viewmodel::RackCursorView v;
        v.focusedScene = c.focused;
        v.previewRack = c.preview;
        v.playingScene = c.playing;
        CHECK(v.effectiveRack() == c.expected);
        CHECK(v.isFocused() == (c.focused >= 0 && c.focused < base::kScenes));
    }

    // effectiveRack is always a valid rack index, whatever the playing scene is.
    for (int playing = -100; playing <= 100; ++playing)
    {
        viewmodel::RackCursorView v;
        v.focusedScene = -1;
        v.previewRack = -1;
        v.playingScene = playing;
        CHECK(v.effectiveRack() >= 0);
        CHECK(v.effectiveRack() < base::kScenes);
        CHECK(v.effectiveRack() == (playing & (base::kScenes - 1)));
    }

    // isFocused boundaries.
    for (const auto& [scene, expected] : {std::pair {std::numeric_limits<int>::min(), false},
                                         std::pair {-2, false},
                                         std::pair {-1, false},
                                         std::pair {0, true},
                                         std::pair {15, true},
                                         std::pair {16, false},
                                         std::pair {std::numeric_limits<int>::max(), false}})
    {
        viewmodel::RackCursorView v;
        v.focusedScene = scene;
        CHECK(v.isFocused() == expected);
    }
}
