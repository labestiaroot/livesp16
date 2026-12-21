// PR-COV-1 QA (Partition 4 — model): edge-case and regression coverage for EnvTime, MusicTime, PlaybackGrid,
// SliceTable, LfoLaw, Scales, and PluginStates.
#include "model/EnvTime.h"
#include "model/LfoLaw.h"
#include "model/MusicTime.h"
#include "model/PlaybackGrid.h"
#include "model/PluginStates.h"
#include "model/Project.h"
#include "model/Scales.h"
#include "model/SliceTable.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
std::string envText(model::ampenv::EnvStage stage, std::uint8_t index, bool sync)
{
    char buf[32]{};
    const int n = model::ampenv::formatEnvTime(stage, index, sync, buf, static_cast<int>(sizeof(buf)));
    REQUIRE(n > 0);
    return std::string(buf, static_cast<std::size_t>(n));
}

std::string posText(const model::musictime::Position& p)
{
    char buf[32]{};
    const int n = model::musictime::formatPosition(p, buf, static_cast<int>(sizeof(buf)));
    REQUIRE(n > 0);
    return std::string(buf, static_cast<std::size_t>(n));
}
} // namespace

TEST_CASE("cov1.model.envtime: clampIndex handles NaN, +-Inf and bounds; formatEnvTime covers all branches",
          "[cov1][model]")
{
    using model::ampenv::clampIndex;
    using model::ampenv::envSecondsExact;
    using model::ampenv::EnvStage;
    using model::ampenv::envUnits;
    using model::ampenv::formatEnvTime;
    using model::ampenv::indexFromStored;
    using model::ampenv::kInfinityIndex;

    const float nanF = std::numeric_limits<float>::quiet_NaN();
    const float posInfF = std::numeric_limits<float>::infinity();
    const float negInfF = -posInfF;
    const double nanD = std::numeric_limits<double>::quiet_NaN();
    const double posInfD = std::numeric_limits<double>::infinity();
    const double negInfD = -posInfD;

    CHECK(clampIndex(EnvStage::Attack, nanF) == 0);
    CHECK(clampIndex(EnvStage::Hold, nanF) == 0);
    CHECK(clampIndex(EnvStage::Release, nanF) == 0);
    CHECK(clampIndex(EnvStage::Attack, negInfF) == 0);
    CHECK(clampIndex(EnvStage::Hold, negInfF) == 0);
    CHECK(clampIndex(EnvStage::Release, negInfF) == 0);
    CHECK(clampIndex(EnvStage::Attack, posInfF) == 127);
    CHECK(clampIndex(EnvStage::Hold, posInfF) == kInfinityIndex);
    CHECK(clampIndex(EnvStage::Release, posInfF) == kInfinityIndex);
    CHECK(clampIndex(EnvStage::Attack, -0.0f) == 0);
    CHECK(clampIndex(EnvStage::Hold, 127.4f) == 127);
    CHECK(clampIndex(EnvStage::Hold, 127.5f) == kInfinityIndex);
    CHECK(clampIndex(EnvStage::Attack, 127.5f) == 127);

    CHECK(indexFromStored(EnvStage::Attack, nanD) == 0);
    CHECK(indexFromStored(EnvStage::Attack, negInfD) == 0);
    CHECK(indexFromStored(EnvStage::Attack, posInfD) == 127);
    CHECK(indexFromStored(EnvStage::Hold, posInfD) == kInfinityIndex);
    CHECK(indexFromStored(EnvStage::Release, negInfD) == 0);

    CHECK(envUnits(EnvStage::Hold, kInfinityIndex) == Catch::Approx(envUnits(EnvStage::Hold, 127)).margin(0.0));
    CHECK(envSecondsExact(EnvStage::Attack, 20, true, nanD) ==
          Catch::Approx(envSecondsExact(EnvStage::Attack, 20, true, 120.0)).epsilon(1e-12));
    CHECK(envSecondsExact(EnvStage::Attack, 20, true, posInfD) ==
          Catch::Approx(envSecondsExact(EnvStage::Attack, 20, true, 120.0)).epsilon(1e-12));
    CHECK(envSecondsExact(EnvStage::Attack, 20, true, 5000.0) ==
          Catch::Approx(envSecondsExact(EnvStage::Attack, 20, true, 999.0)).epsilon(1e-12));
    CHECK(std::isfinite(envSecondsExact(EnvStage::Attack, kInfinityIndex, false, 120.0)));

    CHECK(envText(EnvStage::Attack, 0, false) == "0 ms");
    CHECK(envText(EnvStage::Attack, 1, false) == "6.2 ms");
    CHECK(envText(EnvStage::Hold, 18, false) == "112 ms");
    CHECK(envText(EnvStage::Attack, 64, false) == "1.12 s");
    CHECK(envText(EnvStage::Attack, 127, false) == "8.00 s");
    CHECK(envText(EnvStage::Attack, kInfinityIndex, false) == "8.00 s");
    CHECK(envText(EnvStage::Hold, kInfinityIndex, false) == "INF");
    CHECK(envText(EnvStage::Release, kInfinityIndex, true) == "INF");
    CHECK(envText(EnvStage::Release, 20, true) == "1 ST");
    CHECK(envText(EnvStage::Release, 1, true) == "0.05 ST");
    CHECK(envText(EnvStage::Release, 127, true) == "65 ST");

    CHECK(formatEnvTime(EnvStage::Hold, kInfinityIndex, false, nullptr, 0) == 3);
    CHECK(formatEnvTime(EnvStage::Hold, kInfinityIndex, false, nullptr, -4) == 3);
}

TEST_CASE("cov1.model.musictime: floorToInt, pre-count toPosition, formatPosition guards, grid and TapTempo edge cases",
          "[cov1][model]")
{
    namespace mt = model::musictime;
    const double nanD = std::numeric_limits<double>::quiet_NaN();
    const double posInfD = std::numeric_limits<double>::infinity();
    const double negInfD = -posInfD;
    constexpr long long kLLMin = std::numeric_limits<long long>::min();
    constexpr long long kLLMax = std::numeric_limits<long long>::max();

    CHECK(mt::detail::isFinite(0.0));
    CHECK_FALSE(mt::detail::isFinite(nanD));
    CHECK_FALSE(mt::detail::isFinite(posInfD));
    CHECK_FALSE(mt::detail::isFinite(negInfD));

    CHECK(mt::detail::floorToInt(nanD) == 0);
    CHECK(mt::detail::floorToInt(negInfD) == kLLMin);
    CHECK(mt::detail::floorToInt(posInfD) == kLLMax);
    CHECK(mt::detail::floorToInt(-9223372036854775808.0) == kLLMin);
    CHECK(mt::detail::floorToInt(-1e30) == kLLMin);
    CHECK(mt::detail::floorToInt(9223372036854774784.0) == kLLMax);
    CHECK(mt::detail::floorToInt(1e30) == kLLMax);
    CHECK(mt::detail::floorToInt(3.9) == 3);
    CHECK(mt::detail::floorToInt(-0.1) == -1);
    CHECK(mt::detail::floorToInt(-2.0) == -2);

    // Negative pre-count positions and NaN.
    CHECK(mt::toPosition(-8.0) == mt::Position{-2, 1, 1});
    CHECK(mt::toPosition(-4.0) == mt::Position{-1, 1, 1});
    CHECK(mt::toPosition(-0.25) == mt::Position{-1, 4, 4});
    CHECK(mt::toPosition(-4.25) == mt::Position{-2, 4, 4});
    CHECK(mt::toPosition(-0.0001) == mt::Position{-1, 4, 4});
    CHECK(mt::toPosition(nanD) == mt::Position{1, 1, 1});

    // formatPosition guards (size <= 0, null buf) and extreme negative bar (INT_MIN, no UB).
    char sentinel[4] = {'X', 'Y', 'Z', '\0'};
    CHECK(mt::formatPosition({1, 2, 3}, sentinel, 0) == 0);
    CHECK(mt::formatPosition({1, 2, 3}, sentinel, -7) == 0);
    CHECK(sentinel[0] == 'X');
    CHECK(mt::formatPosition({1, 2, 3}, nullptr, 16) == 0);
    CHECK(posText({1, 1, 1}) == "001:01:01");
    CHECK(posText({100000, 120, -3}) == "99999:99:00");
    CHECK(posText({-2, 1, 1}) == "-02:01:01");
    CHECK(posText({-999, 1, 1}) == "-999:01:01");
    CHECK(posText({-5000, 1, 1}) == "-999:01:01");
    CHECK(posText({std::numeric_limits<int>::min(), 1, 1}) == "-999:01:01");

    // clampBpm and frameOf caps.
    CHECK(mt::clampBpm(nanD) == Catch::Approx(120.0).margin(0.0));
    CHECK(mt::clampBpm(negInfD) == Catch::Approx(40.0).margin(0.0));
    CHECK(mt::clampBpm(posInfD) == Catch::Approx(300.0).margin(0.0));
    const double ppf = mt::ppqPerFrame(120.0, 44100.0);
    CHECK(mt::frameOf(nanD, 0.0, ppf) == 0);
    CHECK(mt::frameOf(1e9, 0.0, ppf) == (1 << 30));

    // forEachGridPoint guard branches and normal firing.
    int calls = 0;
    auto count = [&](double, int) { ++calls; };
    mt::forEachGridPoint(0.0, 0.0, 64, 0.25, count);
    mt::forEachGridPoint(0.0, -ppf, 64, 0.25, count);
    mt::forEachGridPoint(0.0, nanD, 64, 0.25, count);
    mt::forEachGridPoint(0.0, ppf, 64, 0.0, count);
    mt::forEachGridPoint(0.0, ppf, 64, -1.0, count);
    mt::forEachGridPoint(0.0, ppf, 64, nanD, count);
    mt::forEachGridPoint(0.0, ppf, 0, 0.25, count);
    CHECK(calls == 0);

    std::vector<std::pair<double, int>> hits;
    mt::forEachGridPoint(1.0 - 2.0 * ppf, ppf, 8, 1.0, [&](double k, int f) { hits.emplace_back(k, f); });
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].first == Catch::Approx(1.0).margin(0.0));
    CHECK(hits[0].second == 2);

    // TapTempo: NaN/Inf, > 2 s reset, backward clock, duplicate timestamp, and overflow BPM guard.
    mt::TapTempo tap;
    CHECK_FALSE(tap.tap(nanD).has_value());
    CHECK_FALSE(tap.tap(posInfD).has_value());
    CHECK_FALSE(tap.tap(negInfD).has_value());
    CHECK(tap.taps() == 0);

    CHECK_FALSE(tap.tap(1000.0).has_value());
    CHECK(tap.taps() == 1);
    REQUIRE(tap.tap(1500.0).has_value());
    CHECK(tap.taps() == 2);

    // Non-finite tap mid-series is ignored without destroying the active series.
    CHECK_FALSE(tap.tap(nanD).has_value());
    CHECK_FALSE(tap.tap(posInfD).has_value());
    CHECK(tap.taps() == 2);

    // Exactly kResetMs (2000 ms) does not reset.
    const auto atBoundary = tap.tap(3500.0);
    REQUIRE(atBoundary.has_value());
    CHECK(tap.taps() == 3);

    // Gap > 2000 ms resets to 1 tap.
    CHECK_FALSE(tap.tap(5500.1).has_value());
    CHECK(tap.taps() == 1);

    // Backward clock resets to 1 tap.
    CHECK_FALSE(tap.tap(5000.0).has_value());
    CHECK(tap.taps() == 1);

    // Same timestamp (dt == 0) yields nullopt without division by zero.
    CHECK_FALSE(tap.tap(5000.0).has_value());

    // Subnormal/tiny interval causing 60000 / ms to overflow to +Inf returns nullopt.
    mt::TapTempo tiny;
    CHECK_FALSE(tiny.tap(0.0).has_value());
    CHECK_FALSE(tiny.tap(1e-307).has_value());

    // Huge finite jump resets cleanly without NaN/Inf.
    mt::TapTempo huge;
    CHECK_FALSE(huge.tap(-1e308).has_value());
    CHECK_FALSE(huge.tap(1e308).has_value());
    CHECK(huge.taps() == 1);
}

TEST_CASE("cov1.model.playbackgrid: clampRegion and grid helpers cover all boundary conditions", "[cov1][model]")
{
    namespace pb = model::playback;

    // frames <= 0 produces empty invalid region.
    CHECK(pb::clampRegion({10, 20, 30}, 0) == pb::RegionFrames{0, 0, 0});
    CHECK(pb::clampRegion({10, 20, 30}, -5) == pb::RegionFrames{0, 0, 0});
    CHECK(pb::clampRegion({0, 0, 1}, std::numeric_limits<std::int64_t>::min()) == pb::RegionFrames{0, 0, 0});
    CHECK_FALSE(pb::validRegion({0, 0, 0}, 0));

    // frames == 1 forces {0, 0, 1}.
    const auto one = pb::clampRegion({99, 99, 99}, 1);
    CHECK(one == pb::RegionFrames{0, 0, 1});
    CHECK(pb::validRegion(one, 1));

    // Start wins over length, length wins over loopStart.
    const auto startPastEnd = pb::clampRegion({500, 10, 200}, 100);
    CHECK(startPastEnd == pb::RegionFrames{99, 99, 1});
    CHECK(pb::validRegion(startPastEnd, 100));

    const auto negStart = pb::clampRegion({-50, -10, 0}, 100);
    CHECK(negStart == pb::RegionFrames{0, 0, 1});
    CHECK(pb::validRegion(negStart, 100));

    const auto defaultLen = pb::clampRegion({25, 10, pb::kWholeSample}, 100);
    CHECK(defaultLen == pb::RegionFrames{25, 25, 75});
    CHECK(pb::validRegion(defaultLen, 100));

    const auto loopPastEnd = pb::clampRegion({20, 99, 30}, 100);
    CHECK(loopPastEnd == pb::RegionFrames{20, 49, 30});
    CHECK(pb::validRegion(loopPastEnd, 100));

    CHECK(pb::coarseStep(0) == 1);
    CHECK(pb::coarseStep(127) == 1);
    CHECK(pb::coarseStep(128) == 1);
    CHECK(pb::coarseStep(1024) == 8);

    CHECK(pb::ccToFrame(64, 0) == 0);
    CHECK(pb::ccToFrame(-5, 1270) == 0);
    CHECK(pb::ccToFrame(127, 1270) == 1270);
    CHECK(pb::ccToFrame(200, 1270) == 1270);

    CHECK(pb::clampGridCount(0) == 1);
    CHECK(pb::clampGridCount(100) == pb::kMaxGridCount);
    CHECK(pb::gridFrame(0, 0, 100) == 0);
    CHECK(pb::gridFrame(99, 4, 100) == 75);
    CHECK(pb::gridFrame(2, 4, 0) == 0);
    CHECK(pb::gridPosition(50, 4, 0) == 1);
    CHECK(pb::gridPosition(-10, 4, 100) == 1);
    CHECK(pb::gridPosition(200, 4, 100) == 4);
    // Midpoint tie (12.5 between 0 and 25) goes to earlier position (1).
    CHECK(pb::gridPosition(12, 4, 100) == 1);
    CHECK(pb::gridPosition(13, 4, 100) == 2);
    CHECK(pb::snapToGrid(13, 4, 100) == 25);
}

TEST_CASE("cov1.model.slicetable: snap, region and sliceForPad handle empty, ties and out-of-range inputs",
          "[cov1][model]")
{
    model::slice::SliceTable empty;
    CHECK(empty.snap(-50) == -50);
    CHECK(empty.snap(0) == 0);
    CHECK(empty.snap(500) == 500);
    CHECK(empty.region(0) == model::slice::SliceRegion{0, 0});
    CHECK(empty.sliceForPad(0, 0) == -1);

    model::slice::SliceTable t;
    t.slices = 4;
    t.frames = 1600;
    t.points[0] = 100;
    t.points[1] = 300;
    t.points[2] = 600;
    t.points[3] = 1000;
    t.points[4] = 1600;

    CHECK(t.snap(0) == 100);
    CHECK(t.snap(99) == 100);
    CHECK(t.snap(100) == 100);
    CHECK(t.snap(199) == 100);
    CHECK(t.snap(200) == 100); // exact tie picks earlier point
    CHECK(t.snap(201) == 300);
    CHECK(t.snap(450) == 300); // exact tie
    CHECK(t.snap(451) == 600);
    CHECK(t.snap(800) == 600);
    CHECK(t.snap(801) == 1000);
    CHECK(t.snap(1300) == 1000);
    CHECK(t.snap(1301) == 1600);
    CHECK(t.snap(1600) == 1600);
    CHECK(t.snap(99999) == 1600);

    CHECK(t.region(-1) == model::slice::SliceRegion{0, 0});
    CHECK(t.region(0) == model::slice::SliceRegion{100, 300});
    CHECK(t.region(3) == model::slice::SliceRegion{1000, 1600});
    CHECK(t.region(4) == model::slice::SliceRegion{0, 0});
    CHECK(t.sliceForPad(-1, 0) == -1);
    CHECK(t.sliceForPad(16, 0) == -1);
    CHECK(t.sliceForPad(0, -1) == -1);
    CHECK(t.sliceForPad(2, 0) == 2);
    CHECK(t.sliceForPad(4, 0) == -1);
}

TEST_CASE("cov1.model.lfolaw: speedHz, sync divisions, depth/phase clamps, seedOf, xorshift32 and bipolar",
          "[cov1][model]")
{
    namespace lfo = model::lfo;
    const float nanF = std::numeric_limits<float>::quiet_NaN();
    const float posInfF = std::numeric_limits<float>::infinity();
    const float negInfF = -posInfF;

    CHECK(static_cast<double>(lfo::speedHz(nanF)) == Catch::Approx(0.01).epsilon(1e-5));
    CHECK(static_cast<double>(lfo::speedHz(negInfF)) == Catch::Approx(0.01).epsilon(1e-5));
    CHECK(static_cast<double>(lfo::speedHz(-10.0f)) == Catch::Approx(0.01).epsilon(1e-5));
    CHECK(static_cast<double>(lfo::speedHz(0.0f)) == Catch::Approx(0.01).epsilon(1e-5));
    CHECK(static_cast<double>(lfo::speedHz(127.0f)) == Catch::Approx(40.0).epsilon(1e-4));
    CHECK(static_cast<double>(lfo::speedHz(200.0f)) == Catch::Approx(40.0).epsilon(1e-4));
    CHECK(static_cast<double>(lfo::speedHz(posInfF)) == Catch::Approx(40.0).epsilon(1e-4));
    CHECK(lfo::speedHz(63.5f) > lfo::kMinHz);
    CHECK(lfo::speedHz(63.5f) < lfo::kMaxHz);

    CHECK(lfo::divisions(lfo::SyncTable::Steps).size() == 12);
    CHECK(lfo::divisions(lfo::SyncTable::Musical).size() == 17);

    for (const auto table : {lfo::SyncTable::Steps, lfo::SyncTable::Musical})
    {
        const auto divs = lfo::divisions(table);
        const int n = static_cast<int>(divs.size());
        CHECK(lfo::syncDivisionIndex(nanF, table) == 0);
        CHECK(lfo::syncDivisionIndex(negInfF, table) == 0);
        CHECK(lfo::syncDivisionIndex(-5.0f, table) == 0);
        CHECK(lfo::syncDivisionIndex(127.0f, table) == n - 1);
        CHECK(lfo::syncDivisionIndex(999.0f, table) == n - 1);
        CHECK(lfo::syncDivisionIndex(posInfF, table) == n - 1);
        CHECK(lfo::syncQuarters(-1.0f, table) == Catch::Approx(divs.front().quarters).margin(0.0));
        CHECK(lfo::syncQuarters(200.0f, table) == Catch::Approx(divs.back().quarters).margin(0.0));
        CHECK(static_cast<double>(lfo::syncDivisionKnob(-1, table)) == Catch::Approx(0.0).margin(0.0));
        CHECK(static_cast<double>(lfo::syncDivisionKnob(n + 5, table)) ==
              Catch::Approx(static_cast<double>(lfo::syncDivisionKnob(n - 1, table))).margin(0.0));
    }

    CHECK(static_cast<double>(lfo::depth01(nanF)) == Catch::Approx(0.0).margin(0.0));
    CHECK(static_cast<double>(lfo::depth01(-5.0f)) == Catch::Approx(0.0).margin(0.0));
    CHECK(static_cast<double>(lfo::depth01(127.0f)) == Catch::Approx(1.0).margin(0.0));
    CHECK(static_cast<double>(lfo::depth01(posInfF)) == Catch::Approx(1.0).margin(0.0));

    CHECK(static_cast<double>(lfo::phase01(nanF)) == Catch::Approx(0.0).margin(0.0));
    CHECK(static_cast<double>(lfo::phase01(-5.0f)) == Catch::Approx(0.0).margin(0.0));
    CHECK(static_cast<double>(lfo::phase01(127.0f)) == Catch::Approx(127.0 / 128.0).epsilon(1e-6));
    CHECK(static_cast<double>(lfo::phase01(200.0f)) == Catch::Approx(127.0 / 128.0).epsilon(1e-6));

    const std::uint32_t s0 = lfo::seedOf(0);
    const std::uint32_t s1 = lfo::seedOf(1);
    CHECK(s0 != 0u);
    CHECK(s1 != 0u);
    CHECK(s0 != s1);
    CHECK(lfo::seedOf(std::numeric_limits<int>::min()) != 0u);
    CHECK(lfo::seedOf(std::numeric_limits<int>::max()) != 0u);
    CHECK(lfo::xorshift32(0u) == 0u);
    CHECK(lfo::xorshift32(s0) != s0);
    CHECK(static_cast<double>(lfo::bipolar(0u)) == Catch::Approx(-1.0).margin(0.0));
    CHECK(static_cast<double>(lfo::bipolar(0x80000000u)) == Catch::Approx(0.0).margin(0.0));
    CHECK(lfo::bipolar(0xFFFFFF00u) > 0.999f);
    CHECK(lfo::bipolar(0xFFFFFF00u) < 1.0f);
}

TEST_CASE("cov1.model.scales: INT_MIN/INT_MAX in degreeSemitones and degreeOf, midiPadNote saturation", "[cov1][model]")
{
    namespace sc = model::scales;
    constexpr int kMin = std::numeric_limits<int>::min();
    constexpr int kMax = std::numeric_limits<int>::max();
    constexpr std::uint16_t kRootOnly = 0x001u;
    constexpr std::uint16_t kChromatic = sc::scaleMask(0);
    constexpr std::uint16_t kIonian = sc::scaleMask(1);

    CHECK(sc::scaleMask(-1) == kChromatic);
    CHECK(sc::scaleMask(sc::kScales) == kChromatic);
    CHECK(sc::degreeCount(0) == 1);

    // Saturation in degreeSemitones for extreme negative/positive degrees (no signed overflow / UB).
    CHECK(sc::degreeSemitones(kMin, kRootOnly) == kMin);
    CHECK(sc::degreeSemitones(kMax, kRootOnly) == kMax);
    CHECK(sc::degreeSemitones(-200'000'000, kRootOnly) == kMin);
    CHECK(sc::degreeSemitones(200'000'000, kRootOnly) == kMax);
    CHECK(sc::degreeSemitones(kMin, kIonian) == kMin);
    CHECK(sc::degreeSemitones(kMax, kIonian) == kMax);
    CHECK(sc::degreeSemitones(-7, kIonian) == -12);
    CHECK(sc::degreeSemitones(-1, kIonian) == -1);
    CHECK(sc::degreeSemitones(0, kIonian) == 0);
    CHECK(sc::degreeSemitones(7, kIonian) == 12);

    // degreeOf with INT_MIN / INT_MAX (both within-scale and absent-note paths).
    CHECK(sc::degreeOf(kMin, kChromatic) == kMin);
    CHECK(sc::degreeOf(kMax, kChromatic) == kMax);
    const std::int64_t expectedMinIonian = ((-2147483648LL - 4LL) / 12LL) * 7LL + 2LL; // E (-2147483648 mod 12 == 4)
    const std::int64_t expectedMaxIonian = ((2147483647LL - 7LL) / 12LL) * 7LL + 4LL;  // G (2147483647 mod 12 == 7)
    CHECK(sc::degreeOf(kMin, kIonian) == static_cast<int>(expectedMinIonian));
    CHECK(sc::degreeOf(kMax, kIonian) == static_cast<int>(expectedMaxIonian));
    CHECK(sc::degreeOf(kMin + 2, kIonian) == sc::kNoDegree); // F# is not in Ionian

    // midiPadNote saturation at 0 and 127.
    CHECK(sc::midiPadNote(0, kIonian, 0, -24) == 0);
    CHECK(sc::midiPadNote(-5, kIonian, -10, -100) == 0);
    CHECK(sc::midiPadNote(15, kIonian, 127, 12) == 127);
    CHECK(sc::midiPadNote(50, kIonian, 200, 100) == 127);
    CHECK(sc::midiPadNote(7, kIonian, 60, 0) == 72);

    // isRootPad and padTable sanity across extreme windowOffset/keyShift.
    CHECK(sc::isRootPad(0, kIonian, 0));
    CHECK(sc::isRootPad(7, kIonian, 0));
    CHECK_FALSE(sc::isRootPad(1, kIonian, 0));
    const auto tbl = sc::padTable(kIonian, 12, 12);
    CHECK(static_cast<int>(tbl[0]) == 33);  // degree 12 (1 oct + 6th = 21) + keyShift 12
    CHECK(static_cast<int>(tbl[15]) == 59); // degree 27 (3 oct + 7th = 47) + keyShift 12
}

TEST_CASE("cov1.model.pluginstates: forEachPluginState walks containers and full Project, skipping empty states",
          "[cov1][model]")
{
    std::vector<std::string> ids;
    auto collect = [&](const std::string& id) { ids.push_back(id); };

    // Non-plugin types short-circuit via !mayName<T>().
    model::forEachPluginState(42, collect);
    model::forEachPluginState(model::AmpEnvelope{}, collect);
    model::forEachPluginState(std::pair<int, int>{1, 2}, collect);
    CHECK(ids.empty());

    // Direct PluginInstrument / PluginFx.
    model::PluginInstrument inst;
    model::forEachPluginState(inst, collect);
    CHECK(ids.empty());
    inst.state = "s-inst";
    model::forEachPluginState(inst, collect);

    model::PluginFx fx;
    model::forEachPluginState(fx, collect);
    fx.state = "s-fx";
    model::forEachPluginState(fx, collect);

    // Containers: vector, array, optional (empty & engaged), pair (first & second).
    std::vector<model::PluginFx> vec(2);
    vec[1].state = "s-vec";
    model::forEachPluginState(vec, collect);

    std::array<model::PluginInstrument, 2> arr{};
    arr[0].state = "s-arr";
    model::forEachPluginState(arr, collect);

    std::optional<model::PluginFx> opt;
    model::forEachPluginState(opt, collect);
    opt.emplace();
    opt->state = "s-opt";
    model::forEachPluginState(opt, collect);

    model::forEachPluginState(std::make_pair(inst, 7), collect);
    model::forEachPluginState(std::make_pair(7, fx), collect);

    CHECK(ids == std::vector<std::string>{"s-inst", "s-fx", "s-vec", "s-arr", "s-opt", "s-inst", "s-fx"});

    // Full heap-allocated Project (~1.2 MB).
    auto project = model::newProject();
    ids.clear();
    model::forEachPluginState(*project, collect);
    CHECK(ids.empty());

    project->scenes[0].tracks[0].plugin.state = "proj-inst-0";
    project->scenes[0].tracks[0].insertFx[0].plugin.state = "proj-ins-fx-0";
    project->scenes[0].tracks[0].extraInsertFx[0].plugin.state = "proj-extra-ins-fx-0";
    project->scenes[0].bus.deviceChain[0].plugin.state = "proj-rack-bus-0";
    project->sendFx.plugin.state = "proj-send-a";
    project->extraSendFx[0].plugin.state = "proj-send-a-extra";
    project->sendBFx.plugin.state = "proj-send-b";
    project->extraSendBFx[0].plugin.state = "proj-send-b-extra";
    project->masterFx.plugin.state = "proj-master";
    project->extraMasterFx[0].plugin.state = "proj-master-extra";

    model::forEachPluginState(*project, collect);
    const std::set<std::string> got(ids.begin(), ids.end());
    const std::set<std::string> expected{"proj-inst-0", "proj-ins-fx-0",     "proj-extra-ins-fx-0", "proj-rack-bus-0",
                                         "proj-send-a", "proj-send-a-extra", "proj-send-b",         "proj-send-b-extra",
                                         "proj-master", "proj-master-extra"};
    CHECK(ids.size() == expected.size());
    CHECK(got == expected);
}
