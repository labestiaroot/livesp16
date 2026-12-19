// PR-R2 forensic: viewmodel layer type identity, boundary fuzzing, and EngineFeeds/UiState integration.
#include "viewmodel/FeedsView.h"
#include "viewmodel/UiStateView.h"
#include "gui/core/Feeds.h"
#include "gui/core/UiState.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>

namespace
{
template <std::size_t N>
void verifyFixedTextBoundaries()
{
    viewmodel::FixedText<N> ft;
    REQUIRE(ft.length == 0);
    REQUIRE(ft.text[0] == '\0');
    REQUIRE(ft.view().empty());

    ft.set("");
    REQUIRE(ft.length == 0);
    REQUIRE(ft.text[0] == '\0');
    REQUIRE(ft.view().empty());

    ft.format("%s", "");
    REQUIRE(ft.length == 0);
    REQUIRE(ft.text[0] == '\0');
    REQUIRE(ft.view().empty());

    if constexpr (N > 1)
    {
        const std::string exact(N - 1, 'a');
        ft.set(exact);
        REQUIRE(ft.length == static_cast<int>(N - 1));
        REQUIRE(ft.text[N - 1] == '\0');
        REQUIRE(ft.view() == exact);

        const std::string exactOverflow(N, 'b');
        ft.set(exactOverflow);
        REQUIRE(ft.length == static_cast<int>(N - 1));
        REQUIRE(ft.text[N - 1] == '\0');
        REQUIRE(ft.view() == std::string_view(exactOverflow).substr(0, N - 1));

        const std::string largeOverflow(N + 17, 'c');
        ft.set(largeOverflow);
        REQUIRE(ft.length == static_cast<int>(N - 1));
        REQUIRE(ft.text[N - 1] == '\0');
        REQUIRE(ft.view() == std::string_view(largeOverflow).substr(0, N - 1));

        ft.set("x");
        REQUIRE(ft.length == 1);
        REQUIRE(ft.text[1] == '\0');
        REQUIRE(ft.view() == "x");

        ft.format("%s", largeOverflow.c_str());
        REQUIRE(ft.length == static_cast<int>(N - 1));
        REQUIRE(ft.text[N - 1] == '\0');
        REQUIRE(ft.view() == std::string_view(largeOverflow).substr(0, N - 1));

        ft.format("%s", "z");
        REQUIRE(ft.length == 1);
        REQUIRE(ft.text[1] == '\0');
        REQUIRE(ft.view() == "z");
    }
    else
    {
        ft.set("abc");
        REQUIRE(ft.length == 0);
        REQUIRE(ft.text[0] == '\0');
        REQUIRE(ft.view().empty());

        ft.format("%s", "abc");
        REQUIRE(ft.length == 0);
        REQUIRE(ft.text[0] == '\0');
        REQUIRE(ft.view().empty());
    }
}

// ---------- 1. Type identity & zero-duplication aliases ----------

TEST_CASE("pr_r2: std::is_same_v type identity between gui and viewmodel", "[pr_r2][viewmodel]")
{
    STATIC_REQUIRE(std::is_same_v<gui::MeterSnapshot, viewmodel::MeterSnapshot>);
    STATIC_REQUIRE(std::is_same_v<gui::PlayheadSnapshot, viewmodel::PlayheadSnapshot>);
    STATIC_REQUIRE(std::is_same_v<gui::TrackSummary, viewmodel::TrackSummary>);
    STATIC_REQUIRE(std::is_same_v<gui::RackSummary, viewmodel::RackSummary>);
    STATIC_REQUIRE(std::is_same_v<gui::SceneBpmPrompt, viewmodel::SceneBpmPrompt>);
    STATIC_REQUIRE(std::is_same_v<gui::UiState::SceneBpmPrompt, viewmodel::SceneBpmPrompt>);

    STATIC_REQUIRE(std::is_default_constructible_v<viewmodel::MeterSnapshot>);
    STATIC_REQUIRE(std::is_default_constructible_v<viewmodel::PlayheadSnapshot>);
    STATIC_REQUIRE(std::is_default_constructible_v<viewmodel::TrackSummary>);
    STATIC_REQUIRE(std::is_default_constructible_v<viewmodel::RackSummary>);
    STATIC_REQUIRE(std::is_default_constructible_v<viewmodel::SceneBpmPrompt>);
    STATIC_REQUIRE(std::is_trivially_copyable_v<viewmodel::SceneBpmPrompt>);

    STATIC_REQUIRE(std::is_same_v<gui::FixedText<4>, viewmodel::FixedText<4>>);
    STATIC_REQUIRE(std::is_same_v<gui::FixedText<9>, viewmodel::FixedText<9>>);
    STATIC_REQUIRE(std::is_same_v<gui::FixedText<12>, viewmodel::FixedText<12>>);
    STATIC_REQUIRE(std::is_same_v<gui::FixedText<20>, viewmodel::FixedText<20>>);
    STATIC_REQUIRE(std::is_same_v<gui::FixedText<24>, viewmodel::FixedText<24>>);
    STATIC_REQUIRE(std::is_same_v<gui::FixedText<96>, viewmodel::FixedText<96>>);
}

// ---------- 2. viewmodel::FixedText<N> boundary & truncation fuzzing ----------

TEST_CASE("pr_r2: FixedText<N> boundary and truncation fuzzing", "[pr_r2][viewmodel][fixedtext]")
{
    SECTION("empty, exact capacity, overflow, format, and NUL termination")
    {
        verifyFixedTextBoundaries<1>();
        verifyFixedTextBoundaries<4>();
        verifyFixedTextBoundaries<12>();
        verifyFixedTextBoundaries<24>();
        verifyFixedTextBoundaries<96>();
    }

    SECTION("constructor truncation and numeric formatting")
    {
        viewmodel::FixedText<4> f4("abcd");
        REQUIRE(f4.length == 3);
        REQUIRE(f4.text[3] == '\0');
        REQUIRE(f4.view() == "abc");

        viewmodel::FixedText<12> bpm;
        bpm.format("%.1f", 123.4);
        REQUIRE(bpm.length == 5);
        REQUIRE(bpm.text[5] == '\0');
        REQUIRE(bpm.view() == "123.4");
    }

    SECTION("assignment, self-assignment, and embedded NUL")
    {
        using Fixed4 = viewmodel::FixedText<4>;
        Fixed4 a{"hello"};
        Fixed4 b{"hello"};
        Fixed4 c{"world"};

        REQUIRE(a.view() == "hel");
        REQUIRE(a.view() == b.view());
        REQUIRE(a.view() != c.view());

        a = Fixed4{"assigned"};
        REQUIRE(a.length == 3);
        REQUIRE(a.text[3] == '\0');
        REQUIRE(a.view() == "ass");

        Fixed4& alias = a;
        a = alias;
        REQUIRE(a.length == 3);
        REQUIRE(a.view() == "ass");

        Fixed4 brief{"hi"};
        Fixed4 longText{"a much longer string"};
        REQUIRE(brief.length == 2);
        REQUIRE(brief.text[2] == '\0');
        REQUIRE(longText.length == 3);
        REQUIRE(longText.text[3] == '\0');

        const std::string_view embedded("a\0b", 3);
        Fixed4 withNul(embedded);
        REQUIRE(withNul.length == 3);
        REQUIRE(withNul.text[3] == '\0');
        REQUIRE(withNul.view().size() == 3);
        REQUIRE(withNul.view()[0] == 'a');
        REQUIRE(withNul.view()[1] == '\0');
        REQUIRE(withNul.view()[2] == 'b');
    }
}

// ---------- 3. viewmodel snapshot fields and sameSceneBpmPrompt ----------

TEST_CASE("pr_r2: MeterSnapshot default invariants", "[pr_r2][viewmodel][snapshot]")
{
    viewmodel::MeterSnapshot s;

    for (const auto& row : s.trackPeak)
        for (float v : row)
            REQUIRE(v == 0.0f);

    REQUIRE(s.masterPeak[0] == 0.0f);
    REQUIRE(s.masterPeak[1] == 0.0f);
    REQUIRE(s.sendPeak[0] == 0.0f);
    REQUIRE(s.sendPeak[1] == 0.0f);
    REQUIRE(s.sendBPeak[0] == 0.0f);
    REQUIRE(s.sendBPeak[1] == 0.0f);
    REQUIRE(s.headphonePeak[0] == 0.0f);
    REQUIRE(s.headphonePeak[1] == 0.0f);

    for (const auto& row : s.rackPeak)
        for (float v : row)
            REQUIRE(v == 0.0f);

    for (float v : s.rackGrDb)
        REQUIRE(v == 0.0f);
}

TEST_CASE("pr_r2: PlayheadSnapshot default invariants", "[pr_r2][viewmodel][snapshot]")
{
    viewmodel::PlayheadSnapshot s;

    for (float v : s.trackPosition)
        REQUIRE(v == -1.0f);
}

TEST_CASE("pr_r2: TrackSummary default invariants", "[pr_r2][viewmodel][snapshot]")
{
    viewmodel::TrackSummary s;

    REQUIRE(s.name.empty());
    REQUIRE(s.typeBadge == "SMPL");
    REQUIRE(s.stretchBadge == "OFF");
    REQUIRE(s.loopGlyph == "\xE2\x86\x92");
    REQUIRE(!s.hasContent);
    REQUIRE(!s.muted);
    REQUIRE(!s.soloed);
    REQUIRE(!s.missing);
    REQUIRE(!s.unsavedTake);
    REQUIRE(s.lastHitMs == -1e9);
    REQUIRE(s.scaleKey == viewmodel::TrackSummary::kNoKey);
    REQUIRE(s.levelDb == -120.0f);
    REQUIRE(s.loading == -1.0f);
    REQUIRE(s.activePattern == 1);
    REQUIRE(s.rackBus == -1);
    REQUIRE(s.deviceCount == 0);
}

TEST_CASE("pr_r2: RackSummary default invariants", "[pr_r2][viewmodel][snapshot]")
{
    viewmodel::RackSummary s;

    REQUIRE(s.name.view().empty());
    REQUIRE(s.colour == -1);
    REQUIRE(s.volume == 100);
    REQUIRE(s.pan == 0);
    REQUIRE(s.sendA == 0);
    REQUIRE(s.sendB == 0);
    REQUIRE(!s.mute);
    REQUIRE(!s.solo);
    REQUIRE(!s.hasContent);
    REQUIRE(s.assignedTrackCount == 0);
    REQUIRE(s.deviceCount == 0);
    REQUIRE(s.levelDb == -120.0f);
    REQUIRE(s.peakDb == -120.0f);
    REQUIRE(s.grDb == 0.0f);
}

TEST_CASE("pr_r2: SceneBpmPrompt default invariants", "[pr_r2][viewmodel][snapshot]")
{
    viewmodel::SceneBpmPrompt s;

    REQUIRE(!s.pending);
    REQUIRE(s.scene == -1);
    REQUIRE(s.pattern == -1);
    REQUIRE(s.bpm == 0.0f);
}

TEST_CASE("pr_r2: sameSceneBpmPrompt boundary cases", "[pr_r2][viewmodel][snapshot]")
{
    using namespace viewmodel;
    constexpr std::int8_t kMinIdx = std::numeric_limits<std::int8_t>::min();
    constexpr std::int8_t kMaxIdx = std::numeric_limits<std::int8_t>::max();
    constexpr float kMinFloat = std::numeric_limits<float>::min();
    constexpr float kLowestFloat = std::numeric_limits<float>::lowest();
    constexpr float kMaxFloat = std::numeric_limits<float>::max();
    constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float kInf = std::numeric_limits<float>::infinity();

    SECTION("pending equivalence and mismatch")
    {
        REQUIRE(sameSceneBpmPrompt({true, 0, 0, 120.0f}, {true, 0, 0, 120.0f}));
        REQUIRE(sameSceneBpmPrompt({false, -1, -1, 0.0f}, {false, -1, -1, 0.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, 120.0f}, {false, 0, 0, 120.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, 120.0f}, {false, -1, -1, 0.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({false, 0, 0, 120.0f}, {false, 1, 0, 120.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({false, 0, 0, 120.0f}, {false, 0, 1, 120.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({false, 0, 0, 120.0f}, {false, 0, 0, 130.0f}));
    }

    SECTION("scene and pattern int8 min/max boundaries")
    {
        REQUIRE(sameSceneBpmPrompt({true, kMinIdx, kMaxIdx, 120.0f}, {true, kMinIdx, kMaxIdx, 120.0f}));
        REQUIRE(sameSceneBpmPrompt({true, kMaxIdx, kMinIdx, 120.0f}, {true, kMaxIdx, kMinIdx, 120.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, kMinIdx, 0, 120.0f}, {true, kMaxIdx, 0, 120.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, kMinIdx, 120.0f}, {true, 0, kMaxIdx, 120.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, 120.0f}, {true, 1, 0, 120.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, 120.0f}, {true, 0, 1, 120.0f}));
    }

    SECTION("BPM NaN, zero, min, max, infinity, and precision boundaries")
    {
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, kNaN}, {true, 0, 0, kNaN}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, kNaN}, {true, 0, 0, 120.0f}));
        REQUIRE(sameSceneBpmPrompt({true, 0, 0, 0.0f}, {true, 0, 0, 0.0f}));
        REQUIRE(sameSceneBpmPrompt({true, 0, 0, 0.0f}, {true, 0, 0, -0.0f}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, 0.0f}, {true, 0, 0, kMinFloat}));
        REQUIRE(sameSceneBpmPrompt({true, 0, 0, kMinFloat}, {true, 0, 0, kMinFloat}));
        REQUIRE(sameSceneBpmPrompt({true, 0, 0, kLowestFloat}, {true, 0, 0, kLowestFloat}));
        REQUIRE(sameSceneBpmPrompt({true, 0, 0, kMaxFloat}, {true, 0, 0, kMaxFloat}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, kLowestFloat}, {true, 0, 0, kMaxFloat}));
        REQUIRE(sameSceneBpmPrompt({true, 0, 0, kInf}, {true, 0, 0, kInf}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, kInf}, {true, 0, 0, -kInf}));
        REQUIRE_FALSE(sameSceneBpmPrompt({true, 0, 0, 120.0f},
                                         {true, 0, 0, std::nextafter(120.0f, 121.0f)}));
    }

    SECTION("formatted BPM text consistency")
    {
        const SceneBpmPrompt a{true, 0, 0, 120.0f};
        const SceneBpmPrompt same{true, 0, 0, 120.0f};
        const SceneBpmPrompt diff{true, 0, 0, 130.0f};

        FixedText<12> textA, textSame, textDiff;
        textA.format("%.1f", static_cast<double>(a.bpm));
        textSame.format("%.1f", static_cast<double>(same.bpm));
        textDiff.format("%.1f", static_cast<double>(diff.bpm));

        REQUIRE(sameSceneBpmPrompt(a, same));
        REQUIRE(textA.view() == "120.0");
        REQUIRE(textA.view() == textSame.view());
        REQUIRE_FALSE(sameSceneBpmPrompt(a, diff));
        REQUIRE(textDiff.view() == "130.0");
        REQUIRE(textA.view() != textDiff.view());
    }
}

// ---------- 4. EngineFeeds & UiState integration with viewmodel projections ----------

TEST_CASE("pr_r2: EngineFeeds supply, poll, mute gating, fallback, and reset", "[pr_r2][viewmodel][integration]")
{
    gui::EngineFeeds feeds;
    gui::UiState state;

    REQUIRE_FALSE(feeds.live());
    REQUIRE(feeds.frames() == 0);
    REQUIRE(feeds.position(1) == -1.0f);
    REQUIRE(feeds.rackGrDb(1) == 0.0f);

    // Unsupplied fallback uses UiState master/rack fields.
    state.masterDb[0] = -12.0f;
    state.masterDb[1] = -15.0f;
    state.masterPeakDb[0] = -6.0f;
    state.masterPeakDb[1] = -9.0f;
    state.racks[0].levelDb = -18.0f;
    state.racks[0].peakDb = -10.0f;
    state.racks[0].grDb = -3.5f;
    feeds.poll(100.0, &state);
    REQUIRE_FALSE(feeds.live());
    REQUIRE(feeds.frames() == 1);
    REQUIRE(feeds.master().db[0] == Catch::Approx(-12.0f));
    REQUIRE(feeds.master().peakDb[0] == Catch::Approx(-6.0f));
    REQUIRE(feeds.rack(1).db[0] == Catch::Approx(-18.0f));
    REQUIRE(feeds.rack(1).peakDb[0] == Catch::Approx(-10.0f));
    REQUIRE(feeds.rackGrDb(1) == Catch::Approx(-3.5f));

    // Supplied live snapshots override fallback; UiState rack mute/volume=0 silences racks.
    feeds.reset();
    state = gui::UiState{};
    state.racks[0].mute = true;
    state.racks[1].volume = 0;

    viewmodel::MeterSnapshot meterSnap{};
    viewmodel::PlayheadSnapshot headSnap{};
    for (auto& row : meterSnap.trackPeak)
    {
        row[0] = 0.5f;
        row[1] = 0.25f;
    }
    meterSnap.masterPeak = {0.75f, 0.5f};
    meterSnap.sendPeak = {0.2f, 0.1f};
    meterSnap.sendBPeak = {0.15f, 0.05f};
    meterSnap.headphonePeak = {0.4f, 0.3f};
    for (auto& row : meterSnap.rackPeak)
        row = {0.6f, 0.4f};
    meterSnap.rackGrDb[0] = -6.0f;
    meterSnap.rackGrDb[1] = -4.0f;
    meterSnap.rackGrDb[2] = std::numeric_limits<float>::quiet_NaN();
    meterSnap.rackGrDb[3] = -5.5f;
    headSnap.trackPosition.fill(0.5f);

    feeds.supply(meterSnap, headSnap);
    REQUIRE(feeds.live());
    feeds.poll(200.0, &state);
    REQUIRE(feeds.frames() == 1);
    REQUIRE(feeds.position(1) == Catch::Approx(0.5f));
    REQUIRE(feeds.position(base::kTracks) == Catch::Approx(0.5f));
    REQUIRE(feeds.track(1).db[0] == Catch::Approx(gui::toDb(0.5f)).margin(1e-4f));
    REQUIRE(feeds.track(1).db[1] == Catch::Approx(gui::toDb(0.25f)).margin(1e-4f));
    REQUIRE(feeds.master().db[0] == Catch::Approx(gui::toDb(0.75f)).margin(1e-4f));
    REQUIRE(feeds.send().db[0] == Catch::Approx(gui::toDb(0.2f)).margin(1e-4f));
    REQUIRE(feeds.sendB().db[0] == Catch::Approx(gui::toDb(0.15f)).margin(1e-4f));
    REQUIRE(feeds.headphone().db[0] == Catch::Approx(gui::toDb(0.4f)).margin(1e-4f));

    // Rack 1 (muted) and Rack 2 (volume 0) are gated to silence; Rack 3 NaN GR becomes 0; Rack 4 passes through.
    REQUIRE(feeds.rack(1).db[0] == Catch::Approx(-120.0f));
    REQUIRE(feeds.rackGrDb(1) == Catch::Approx(0.0f));
    REQUIRE(feeds.rack(2).db[0] == Catch::Approx(-120.0f));
    REQUIRE(feeds.rackGrDb(2) == Catch::Approx(0.0f));
    REQUIRE(feeds.rack(3).db[0] == Catch::Approx(gui::toDb(0.6f)).margin(1e-4f));
    REQUIRE(feeds.rackGrDb(3) == Catch::Approx(0.0f));
    REQUIRE(feeds.rack(4).db[0] == Catch::Approx(gui::toDb(0.6f)).margin(1e-4f));
    REQUIRE(feeds.rackGrDb(4) == Catch::Approx(-5.5f));

    feeds.reset();
    REQUIRE_FALSE(feeds.live());
    REQUIRE(feeds.frames() == 0);
    REQUIRE(feeds.position(1) == -1.0f);
    REQUIRE(feeds.rackGrDb(4) == 0.0f);
}

TEST_CASE("pr_r2: UiState summary fields consistency with viewmodel types", "[pr_r2][viewmodel][integration]")
{
    gui::UiState state;

    REQUIRE(state.tracks.size() == base::kTracks);
    REQUIRE(state.racks.size() == base::kRackBuses);

    REQUIRE(state.bpm.view() == "120.0");
    REQUIRE(state.bpm.length == 5);
    REQUIRE(state.quantize.view() == "1/16");
    REQUIRE(state.position.view() == "001:01:01");
    REQUIRE(state.cpu.view().empty());
    REQUIRE(state.cpu.length == 0);
    REQUIRE(state.notice.view().empty());
    REQUIRE(state.notice.length == 0);

    const auto& firstTrack = state.tracks[0];
    REQUIRE(firstTrack.name.empty());
    REQUIRE(firstTrack.typeBadge == "SMPL");
    REQUIRE(firstTrack.stretchBadge == "OFF");
    REQUIRE(firstTrack.loopGlyph == "\xE2\x86\x92");
    REQUIRE(!firstTrack.hasContent);
    REQUIRE(!firstTrack.muted);
    REQUIRE(!firstTrack.soloed);
    REQUIRE(!firstTrack.missing);
    REQUIRE(!firstTrack.unsavedTake);
    REQUIRE(firstTrack.lastHitMs == -1e9);
    REQUIRE(firstTrack.scaleKey == viewmodel::TrackSummary::kNoKey);
    REQUIRE(firstTrack.levelDb == -120.0f);
    REQUIRE(firstTrack.loading == -1.0f);
    REQUIRE(firstTrack.activePattern == 1);
    REQUIRE(firstTrack.rackBus == -1);
    REQUIRE(firstTrack.deviceCount == 0);

    const auto& firstRack = state.racks[0];
    REQUIRE(firstRack.name.view().empty());
    REQUIRE(firstRack.colour == -1);
    REQUIRE(firstRack.volume == 100);
    REQUIRE(firstRack.pan == 0);
    REQUIRE(firstRack.sendA == 0);
    REQUIRE(firstRack.sendB == 0);
    REQUIRE(!firstRack.mute);
    REQUIRE(!firstRack.solo);
    REQUIRE(!firstRack.hasContent);
    REQUIRE(firstRack.assignedTrackCount == 0);
    REQUIRE(firstRack.deviceCount == 0);
    REQUIRE(firstRack.levelDb == -120.0f);
    REQUIRE(firstRack.peakDb == -120.0f);
    REQUIRE(firstRack.grDb == 0.0f);

    const auto& sbp = state.sceneBpmPrompt;
    REQUIRE(!sbp.pending);
    REQUIRE(sbp.scene == -1);
    REQUIRE(sbp.pattern == -1);
    REQUIRE(sbp.bpm == 0.0f);

    REQUIRE(state.masterDb[0] == -120.0f);
    REQUIRE(state.masterDb[1] == -120.0f);
    REQUIRE(state.masterPeakDb[0] == -120.0f);
    REQUIRE(state.masterPeakDb[1] == -120.0f);
    REQUIRE(!state.xyFxActive);
}
} // namespace
