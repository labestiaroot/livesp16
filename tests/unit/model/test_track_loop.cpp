// PR-B6A Pass 2 Forensic QA: TrackLoop geometry, StepCondition evaluation, and PatternStepExtras coverage.
#include "base/Limits.h"
#include "model/Enums.h"
#include "model/Pattern.h"
#include "model/TrackLoop.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <string_view>

namespace
{
using model::kStepConditionCount;
using model::PatternStepExtras;
using model::PhaseReset;
using model::StepCondition;
using model::StepModifier;
using model::TrackLoops;
using model::TrackRate;
using model::trackloop::ceilExact;
using model::trackloop::effectiveLoop;
using model::trackloop::evalStepCondition;
using model::trackloop::floorDivNear;
using model::trackloop::floorExact;
using model::trackloop::Grid;
using model::trackloop::isTriplet;
using model::trackloop::LoopSpan;
using model::trackloop::makeGrid;
using model::trackloop::resetPeriodPpq;
using model::trackloop::stepAt;
using model::trackloop::stepConditionLabel;
using model::trackloop::stepPpq;

constexpr std::int64_t kMaxExactInt = 4503599627370496LL; // 2^52
constexpr double kMaxExact = 4503599627370496.0;
} // namespace

TEST_CASE("trackloop: TrackRate stepPpq and isTriplet cover all 6 values and fallback", "[model][trackloop][b6a]")
{
    struct RateCase
    {
        TrackRate rate;
        double ppq;
        bool triplet;
    };
    const std::array<RateCase, 6> cases{{
        {TrackRate::Div32, 0.125, false},
        {TrackRate::Div16T, 1.0 / 6.0, true},
        {TrackRate::Div16, 0.25, false},
        {TrackRate::Div8T, 1.0 / 3.0, true},
        {TrackRate::Div8, 0.5, false},
        {TrackRate::Div4, 1.0, false},
    }};

    for (const auto& c : cases)
    {
        const volatile TrackRate rate = c.rate;
        CHECK(stepPpq(rate) == Catch::Approx(c.ppq).epsilon(0.0).margin(1e-15));
        CHECK(isTriplet(rate) == c.triplet);
    }

    const volatile auto invalidLow = static_cast<TrackRate>(99);
    const volatile auto invalidMax = static_cast<TrackRate>(255);
    CHECK(stepPpq(invalidLow) == Catch::Approx(0.25).epsilon(0.0).margin(0.0));
    CHECK(stepPpq(invalidMax) == Catch::Approx(0.25).epsilon(0.0).margin(0.0));
    CHECK_FALSE(isTriplet(invalidLow));
    CHECK_FALSE(isTriplet(invalidMax));
}

TEST_CASE("trackloop: floorExact, ceilExact, and floorDivNear edge cases", "[model][trackloop][b6a]")
{
    const double nanValue = std::numeric_limits<double>::quiet_NaN();
    const double posInf = std::numeric_limits<double>::infinity();
    const double negInf = -posInf;

    CHECK(floorExact(nanValue) == 0);
    CHECK(floorExact(0.0) == 0);
    CHECK(floorExact(-0.0) == 0);
    CHECK(floorExact(1.0) == 1);
    CHECK(floorExact(-1.0) == -1);
    CHECK(floorExact(1.999999999) == 1);
    CHECK(floorExact(1e-12) == 0);
    CHECK(floorExact(-1e-12) == -1);
    CHECK(floorExact(0.1) == 0);
    CHECK(floorExact(-0.1) == -1);
    CHECK(floorExact(-1.0 - 1e-12) == -2);
    CHECK(floorExact(-1.9) == -2);
    CHECK(floorExact(42.0) == 42);
    CHECK(floorExact(-42.0) == -42);
    CHECK(floorExact(kMaxExact - 1.0) == kMaxExactInt - 1);
    CHECK(floorExact(kMaxExact) == kMaxExactInt);
    CHECK(floorExact(kMaxExact + 1.0) == kMaxExactInt);
    CHECK(floorExact(-kMaxExact) == -kMaxExactInt);
    CHECK(floorExact(-kMaxExact - 1.0) == -kMaxExactInt);
    CHECK(floorExact(posInf) == kMaxExactInt);
    CHECK(floorExact(negInf) == -kMaxExactInt);

    CHECK(ceilExact(nanValue) == 0);
    CHECK(ceilExact(0.0) == 0);
    CHECK(ceilExact(-0.0) == 0);
    CHECK(ceilExact(1.0) == 1);
    CHECK(ceilExact(-1.0) == -1);
    CHECK(ceilExact(0.000000001) == 1);
    CHECK(ceilExact(1e-12) == 1);
    CHECK(ceilExact(0.1) == 1);
    CHECK(ceilExact(1.1) == 2);
    CHECK(ceilExact(-1e-12) == 0);
    CHECK(ceilExact(-0.1) == 0);
    CHECK(ceilExact(-1.0 - 1e-12) == -1);
    CHECK(ceilExact(-1.9) == -1);
    CHECK(ceilExact(42.0) == 42);
    CHECK(ceilExact(-42.0) == -42);
    CHECK(ceilExact(kMaxExact - 1.0) == kMaxExactInt - 1);
    CHECK(ceilExact(kMaxExact) == kMaxExactInt);
    CHECK(ceilExact(kMaxExact + 1.0) == kMaxExactInt);
    CHECK(ceilExact(-kMaxExact) == -kMaxExactInt);
    CHECK(ceilExact(-kMaxExact - 1.0) == -kMaxExactInt);
    CHECK(ceilExact(posInf) == kMaxExactInt);
    CHECK(ceilExact(negInf) == -kMaxExactInt);

    CHECK(floorDivNear(4.0, 0.0) == 0);
    CHECK(floorDivNear(4.0, -0.0) == 0);
    CHECK(floorDivNear(4.0, -0.25) == 0);
    CHECK(floorDivNear(4.0, nanValue) == 0);
    CHECK(floorDivNear(4.0, posInf) == 0);
    CHECK(floorDivNear(nanValue, 0.25) == 0);
    CHECK(floorDivNear(posInf, 0.25) == kMaxExactInt);
    CHECK(floorDivNear(negInf, 0.25) == -kMaxExactInt);

    CHECK(floorDivNear(0.0, 0.25) == 0);
    CHECK(floorDivNear(-0.0, 0.25) == 0);
    CHECK(floorDivNear(1.0, 0.25) == 4);
    CHECK(floorDivNear(-1.0, 0.25) == -4);

    // Within 1e-9 quotient tolerance vs just outside 1e-9 tolerance.
    CHECK(floorDivNear(1.0 - 0.5e-9 * 0.25, 0.25) == 4);
    CHECK(floorDivNear(1.0 - 2.0e-9 * 0.25, 0.25) == 3);
    CHECK(floorDivNear(0.25 - 1.0e-10, 0.25) == 1);
    CHECK(floorDivNear(0.25 - 1.0e-8, 0.25) == 0);
    CHECK(floorDivNear(-1.0e-10, 0.25) == 0);
    CHECK(floorDivNear(-1.0e-8, 0.25) == -1);
    CHECK(floorDivNear(-0.25 - 0.5e-9 * 0.25, 0.25) == -1);
    CHECK(floorDivNear(-0.25 - 2.0e-9 * 0.25, 0.25) == -2);

    // Large PPQ values and triplet step accumulation.
    CHECK(floorDivNear(1.0e9, 0.25) == 4000000000LL);
    CHECK(floorDivNear(-1.0e9, 0.25) == -4000000000LL);
    CHECK(floorDivNear(1.0e6, 1.0 / 6.0) == 6000000LL);
    CHECK(floorDivNear(1.0e308, 1.0e-308) == kMaxExactInt);
}

TEST_CASE("trackloop: effectiveLoop handles bounds, clamps, and zero/negative inputs", "[model][trackloop][b6a]")
{
    CHECK(effectiveLoop(0, 0, 16) == LoopSpan{0, 16});
    CHECK(effectiveLoop(0, 16, 16) == LoopSpan{0, 16});
    CHECK(effectiveLoop(4, 8, 16) == LoopSpan{4, 8});
    CHECK(effectiveLoop(4, 0, 16) == LoopSpan{4, 12});
    CHECK(effectiveLoop(4, -3, 16) == LoopSpan{4, 12});
    CHECK(effectiveLoop(10, 12, 16) == LoopSpan{10, 6});
    CHECK(effectiveLoop(16, 4, 16) == LoopSpan{0, 16});
    CHECK(effectiveLoop(30, 5, 16) == LoopSpan{0, 16});
    CHECK(effectiveLoop(-1, 8, 16) == LoopSpan{0, 16});

    // patLen edge values: <= 0 clamps to 1, 1, 64, > 64 clamps to 64.
    CHECK(effectiveLoop(0, 0, 0) == LoopSpan{0, 1});
    CHECK(effectiveLoop(0, 8, -4) == LoopSpan{0, 1});
    CHECK(effectiveLoop(1, 1, 0) == LoopSpan{0, 1});
    CHECK(effectiveLoop(0, 0, 1) == LoopSpan{0, 1});
    CHECK(effectiveLoop(1, 4, 1) == LoopSpan{0, 1});
    CHECK(effectiveLoop(0, 0, 64) == LoopSpan{0, 64});
    CHECK(effectiveLoop(60, 10, 64) == LoopSpan{60, 4});
    CHECK(effectiveLoop(64, 4, 64) == LoopSpan{0, 64});
    CHECK(effectiveLoop(0, 0, 128) == LoopSpan{0, 64});
    CHECK(effectiveLoop(63, 10, 128) == LoopSpan{63, 1});
    CHECK(effectiveLoop(64, 10, 128) == LoopSpan{0, 64});

    // Out-of-bounds start in stored TrackLoops falls back in makeGrid without mutating TrackLoops.
    TrackLoops loops{};
    loops.start[2] = 20;
    loops.length[2] = 5;
    const TrackLoops snapshot = loops;
    const Grid g = makeGrid(loops, 2, 16);
    CHECK(g.start == 0);
    CHECK(g.len == 16);
    CHECK_FALSE(g.isOwn);
    CHECK(loops == snapshot);
}

TEST_CASE("trackloop: resetPeriodPpq, makeGrid, and stepAt across all 7 PhaseReset modes", "[model][trackloop][b6a]")
{
    CHECK(resetPeriodPpq(PhaseReset::Free, 16) == Catch::Approx(0.0).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Pattern, -5) == Catch::Approx(0.25).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Pattern, 0) == Catch::Approx(0.25).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Pattern, 1) == Catch::Approx(0.25).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Pattern, 16) == Catch::Approx(4.0).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Pattern, 64) == Catch::Approx(16.0).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Pattern, 100) == Catch::Approx(16.0).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Bar1, 16) == Catch::Approx(4.0).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Bars2, 16) == Catch::Approx(8.0).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Bars4, 16) == Catch::Approx(16.0).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Bars8, 16) == Catch::Approx(32.0).margin(0.0));
    CHECK(resetPeriodPpq(PhaseReset::Bars16, 16) == Catch::Approx(64.0).margin(0.0));
    CHECK(resetPeriodPpq(static_cast<PhaseReset>(99), 16) == Catch::Approx(0.0).margin(0.0));

    // Default TrackLoops yields isOwn == false.
    const TrackLoops defaults{};
    const Grid defGrid = makeGrid(defaults, 0, 16);
    CHECK(defGrid.start == 0);
    CHECK(defGrid.len == 16);
    CHECK(defGrid.stepPpq == Catch::Approx(0.25).margin(0.0));
    CHECK(defGrid.periodPpq == Catch::Approx(4.0).margin(0.0));
    CHECK(defGrid.pointsPerPeriod == 16);
    CHECK_FALSE(defGrid.isTriplet);
    CHECK_FALSE(defGrid.isOwn);

    // Track index clamping in makeGrid.
    TrackLoops trackClamp{};
    trackClamp.start[0] = 2;
    trackClamp.start[static_cast<std::size_t>(base::kTracks - 1)] = 5;
    CHECK(makeGrid(trackClamp, -3, 16).start == 2);
    CHECK(makeGrid(trackClamp, base::kTracks + 4, 16).start == 5);
    CHECK(makeGrid(trackClamp, 0, 0).len == 1);
    CHECK(makeGrid(trackClamp, 0, 200).len == base::kStepsPerPattern - 2);

    // Each loop field independently marks isOwn == true.
    {
        TrackLoops l{};
        l.start[0] = 1;
        CHECK(makeGrid(l, 0, 16).isOwn);
    }
    {
        TrackLoops l{};
        l.length[0] = 8;
        CHECK(makeGrid(l, 0, 16).isOwn);
    }
    {
        TrackLoops l{};
        l.rate[0] = TrackRate::Div8;
        CHECK(makeGrid(l, 0, 16).isOwn);
    }
    {
        TrackLoops l{};
        l.reset = PhaseReset::Bar1;
        CHECK(makeGrid(l, 0, 16).isOwn);
    }

    // Triplet and non-integer ratio pointsPerPeriod calculation.
    {
        TrackLoops l{};
        l.rate[0] = TrackRate::Div16T;
        l.reset = PhaseReset::Bar1;
        const Grid g = makeGrid(l, 0, 16);
        CHECK(g.isTriplet);
        CHECK(g.periodPpq == Catch::Approx(4.0).margin(0.0));
        CHECK(g.pointsPerPeriod == 24);
    }
    {
        TrackLoops l{};
        l.rate[0] = TrackRate::Div8T;
        l.reset = PhaseReset::Bar1;
        const Grid g = makeGrid(l, 0, 16);
        CHECK(g.isTriplet);
        CHECK(g.pointsPerPeriod == 12);
    }
    {
        TrackLoops l{};
        l.rate[0] = TrackRate::Div4;
        l.reset = PhaseReset::Pattern;
        CHECK(makeGrid(l, 0, 1).pointsPerPeriod == 1);
        CHECK(makeGrid(l, 0, 3).pointsPerPeriod == 1);
        CHECK(makeGrid(l, 0, 5).pointsPerPeriod == 2);
    }

    // stepAt across all 7 PhaseReset values with non-dividing loop length (start=3, len=5, patLen=12).
    struct ResetCase
    {
        PhaseReset reset;
        double periodPpq;
        int expectedPts;
    };
    const std::array<ResetCase, 7> resetCases{{
        {PhaseReset::Free, 1.25, 5},
        {PhaseReset::Pattern, 3.0, 12},
        {PhaseReset::Bar1, 4.0, 16},
        {PhaseReset::Bars2, 8.0, 32},
        {PhaseReset::Bars4, 16.0, 64},
        {PhaseReset::Bars8, 32.0, 128},
        {PhaseReset::Bars16, 64.0, 256},
    }};

    for (const auto& rc : resetCases)
    {
        CAPTURE(static_cast<int>(rc.reset));
        TrackLoops l{};
        l.start[1] = 3;
        l.length[1] = 5;
        l.rate[1] = TrackRate::Div16;
        l.reset = rc.reset;
        const Grid g = makeGrid(l, 1, 12);
        CHECK(g.periodPpq == Catch::Approx(rc.periodPpq).margin(1e-12));
        CHECK(g.pointsPerPeriod == rc.expectedPts);

        // At origin and right after wrapping within the first period.
        CHECK(stepAt(g, 0.0) == 3);
        CHECK(stepAt(g, 0.25) == 4);
        CHECK(stepAt(g, 1.0) == 7);
        CHECK(stepAt(g, 1.25) == 3);

        // Right before period boundary vs exact period boundary (reset to start=3).
        const int expectedBeforeReset = 3 + ((rc.expectedPts - 1) % 5);
        CHECK(stepAt(g, rc.periodPpq - 0.25) == expectedBeforeReset);
        CHECK(stepAt(g, rc.periodPpq - 1.0e-7) == expectedBeforeReset);
        CHECK(stepAt(g, rc.periodPpq - 1.0e-11) == 3);
        CHECK(stepAt(g, rc.periodPpq) == 3);
        CHECK(stepAt(g, rc.periodPpq + 0.25) == 4);
        CHECK(stepAt(g, 2.0 * rc.periodPpq - 0.25) == expectedBeforeReset);
        CHECK(stepAt(g, 2.0 * rc.periodPpq) == 3);

        // Before-origin negative timestamps wrap cleanly from the end of the preceding period.
        CHECK(stepAt(g, -0.25) == expectedBeforeReset);
        CHECK(stepAt(g, -rc.periodPpq) == 3);
        CHECK(stepAt(g, -rc.periodPpq - 0.25) == expectedBeforeReset);
        CHECK(stepAt(g, -1.0e-11) == 3);
    }

    // stepAt non-finite inputs and manually constructed fallback/clamped Grids.
    {
        const double nanValue = std::numeric_limits<double>::quiet_NaN();
        const double posInf = std::numeric_limits<double>::infinity();
        const double negInf = -posInf;
        TrackLoops l{};
        l.start[0] = 3;
        l.length[0] = 5;
        const Grid g = makeGrid(l, 0, 16);
        CHECK(stepAt(g, nanValue) == 3);
        CHECK(stepAt(g, posInf) == 7);
        CHECK(stepAt(g, negInf) == 3);

        Grid zeroed{};
        zeroed.start = 2;
        zeroed.len = 0;
        zeroed.stepPpq = 0.0;
        zeroed.periodPpq = 0.0;
        zeroed.pointsPerPeriod = 0;
        CHECK(stepAt(zeroed, 0.0) == 2);
        CHECK(stepAt(zeroed, 0.5) == 2);

        Grid negStart{};
        negStart.start = -5;
        negStart.len = 4;
        negStart.stepPpq = 0.25;
        negStart.periodPpq = 1.0;
        negStart.pointsPerPeriod = 4;
        CHECK(stepAt(negStart, 0.0) == 0);

        Grid highStart{};
        highStart.start = 60;
        highStart.len = 10;
        highStart.stepPpq = 0.25;
        highStart.periodPpq = 2.5;
        highStart.pointsPerPeriod = 10;
        CHECK(stepAt(highStart, 2.0) == base::kStepsPerPattern - 1);
    }
}

TEST_CASE("trackloop: all 38 StepCondition values evaluation and labels", "[model][trackloop][b6a]")
{
    struct CondCase
    {
        StepCondition cond;
        std::string_view label;
        int period;   // 0 = Always/First/NotFirst
        int matching; // 0-based remainder for periodic ratios
    };
    const std::array<CondCase, static_cast<std::size_t>(kStepConditionCount)> cases{{
        {StepCondition::Always, "ALWAYS", 0, 0}, {StepCondition::First, "1ST", 0, 0},
        {StepCondition::NotFirst, "!1ST", 0, 0}, {StepCondition::R1of2, "1:2", 2, 0},
        {StepCondition::R2of2, "2:2", 2, 1},     {StepCondition::R1of3, "1:3", 3, 0},
        {StepCondition::R2of3, "2:3", 3, 1},     {StepCondition::R3of3, "3:3", 3, 2},
        {StepCondition::R1of4, "1:4", 4, 0},     {StepCondition::R2of4, "2:4", 4, 1},
        {StepCondition::R3of4, "3:4", 4, 2},     {StepCondition::R4of4, "4:4", 4, 3},
        {StepCondition::R1of5, "1:5", 5, 0},     {StepCondition::R2of5, "2:5", 5, 1},
        {StepCondition::R3of5, "3:5", 5, 2},     {StepCondition::R4of5, "4:5", 5, 3},
        {StepCondition::R5of5, "5:5", 5, 4},     {StepCondition::R1of6, "1:6", 6, 0},
        {StepCondition::R2of6, "2:6", 6, 1},     {StepCondition::R3of6, "3:6", 6, 2},
        {StepCondition::R4of6, "4:6", 6, 3},     {StepCondition::R5of6, "5:6", 6, 4},
        {StepCondition::R6of6, "6:6", 6, 5},     {StepCondition::R1of7, "1:7", 7, 0},
        {StepCondition::R2of7, "2:7", 7, 1},     {StepCondition::R3of7, "3:7", 7, 2},
        {StepCondition::R4of7, "4:7", 7, 3},     {StepCondition::R5of7, "5:7", 7, 4},
        {StepCondition::R6of7, "6:7", 7, 5},     {StepCondition::R7of7, "7:7", 7, 6},
        {StepCondition::R1of8, "1:8", 8, 0},     {StepCondition::R2of8, "2:8", 8, 1},
        {StepCondition::R3of8, "3:8", 8, 2},     {StepCondition::R4of8, "4:8", 8, 3},
        {StepCondition::R5of8, "5:8", 8, 4},     {StepCondition::R6of8, "6:8", 8, 5},
        {StepCondition::R7of8, "7:8", 8, 6},     {StepCondition::R8of8, "8:8", 8, 7},
    }};

    std::set<std::string_view> seenLabels;
    const std::uint64_t maxPass = std::numeric_limits<std::uint64_t>::max();

    for (std::size_t i = 0; i < cases.size(); ++i)
    {
        const auto& c = cases[i];
        CAPTURE(static_cast<int>(c.cond), c.label);
        CHECK(static_cast<std::size_t>(c.cond) == i);

        const std::string_view label = stepConditionLabel(c.cond);
        CHECK_FALSE(label.empty());
        CHECK(label == c.label);
        seenLabels.insert(label);

        if (c.cond == StepCondition::Always)
        {
            for (std::uint64_t p = 0; p < 24; ++p)
                CHECK(evalStepCondition(p, c.cond));
            CHECK(evalStepCondition(maxPass, c.cond));
        }
        else if (c.cond == StepCondition::First)
        {
            CHECK(evalStepCondition(0, c.cond));
            for (std::uint64_t p = 1; p < 24; ++p)
                CHECK_FALSE(evalStepCondition(p, c.cond));
            CHECK_FALSE(evalStepCondition(maxPass, c.cond));
        }
        else if (c.cond == StepCondition::NotFirst)
        {
            CHECK_FALSE(evalStepCondition(0, c.cond));
            for (std::uint64_t p = 1; p < 24; ++p)
                CHECK(evalStepCondition(p, c.cond));
            CHECK(evalStepCondition(maxPass, c.cond));
        }
        else
        {
            const auto period = static_cast<std::uint64_t>(c.period);
            const auto matching = static_cast<std::uint64_t>(c.matching);
            for (std::uint64_t p = 0; p < period * 3u; ++p)
                CHECK(evalStepCondition(p, c.cond) == ((p % period) == matching));
            CHECK(evalStepCondition(maxPass, c.cond) == ((maxPass % period) == matching));
        }
    }

    CHECK(seenLabels.size() == static_cast<std::size_t>(kStepConditionCount));

    const volatile auto invalidCond = static_cast<StepCondition>(kStepConditionCount);
    const volatile auto maxCond = static_cast<StepCondition>(255);
    CHECK(evalStepCondition(0, invalidCond));
    CHECK(evalStepCondition(7, maxCond));
    CHECK(stepConditionLabel(invalidCond) == "ALWAYS");
    CHECK(stepConditionLabel(maxCond) == "ALWAYS");
}

TEST_CASE("trackloop: PatternStepExtras overrides, defaults, clamping, and pruning", "[model][trackloop][b6a]")
{
    const StepModifier a{1, 2, 100, StepCondition::Always};
    const StepModifier b{1, 3, 100, StepCondition::Always};
    const StepModifier c{2, 0, 100, StepCondition::Always};
    const StepModifier aDup{1, 2, 50, StepCondition::First};
    CHECK(StepModifier::before(a, b));
    CHECK_FALSE(StepModifier::before(b, a));
    CHECK(StepModifier::before(b, c));
    CHECK_FALSE(StepModifier::before(c, b));
    CHECK_FALSE(StepModifier::before(a, a));
    CHECK_FALSE(StepModifier::before(a, aDup));
    CHECK_FALSE(StepModifier::before(aDup, a));

    PatternStepExtras extras{};
    CHECK(extras.overrides.empty());
    for (int t = 0; t < base::kTracks; ++t)
    {
        CHECK(extras.effectiveProb(0, t) == 100);
        CHECK(extras.effectiveCond(0, t) == StepCondition::Always);
        CHECK(extras.findOverride(0, t) == nullptr);
    }

    // Out-of-range lookups and writes.
    CHECK(extras.findOverride(-1, 0) == nullptr);
    CHECK(extras.findOverride(base::kStepsPerPattern, 0) == nullptr);
    CHECK(extras.findOverride(0, -1) == nullptr);
    CHECK(extras.findOverride(0, base::kTracks) == nullptr);
    CHECK(extras.effectiveProb(0, -1) == 100);
    CHECK(extras.effectiveProb(0, base::kTracks) == 100);
    CHECK(extras.effectiveCond(0, -1) == StepCondition::Always);
    CHECK(extras.effectiveCond(0, base::kTracks) == StepCondition::Always);

    extras.setOverride(-1, 0, 50, StepCondition::R1of2);
    extras.setOverride(base::kStepsPerPattern, 0, 50, StepCondition::R1of2);
    extras.setOverride(0, -1, 50, StepCondition::R1of2);
    extras.setOverride(0, base::kTracks, 50, StepCondition::R1of2);
    CHECK(extras.overrides.empty());

    // Setting default values when absent does not insert an override.
    extras.setOverride(4, 2, 100, StepCondition::Always);
    CHECK(extras.overrides.empty());

    // Clamping > 100 and sanitizing invalid condition to track defaults avoids inserting.
    extras.setOverride(4, 2, 150, static_cast<StepCondition>(kStepConditionCount));
    CHECK(extras.overrides.empty());

    // Out-of-order inserts remain strictly sorted by (step, track).
    extras.setOverride(10, 1, 75, StepCondition::Always);
    extras.setOverride(2, 5, 100, StepCondition::R2of4);
    extras.setOverride(2, 1, 50, StepCondition::First);
    extras.setOverride(63, base::kTracks - 1, 0, StepCondition::R8of8);
    REQUIRE(extras.overrides.size() == 4);
    for (std::size_t i = 1; i < extras.overrides.size(); ++i)
        CHECK(StepModifier::before(extras.overrides[i - 1], extras.overrides[i]));

    CHECK(extras.findOverride(2, 3) == nullptr);
    CHECK(extras.findOverride(2, 1) != nullptr);
    CHECK(extras.effectiveProb(2, 1) == 50);
    CHECK(extras.effectiveCond(2, 1) == StepCondition::First);
    CHECK(extras.effectiveProb(2, 5) == 100);
    CHECK(extras.effectiveCond(2, 5) == StepCondition::R2of4);
    CHECK(extras.effectiveProb(10, 1) == 75);
    CHECK(extras.effectiveCond(10, 1) == StepCondition::Always);
    CHECK(extras.effectiveProb(63, base::kTracks - 1) == 0);
    CHECK(extras.effectiveCond(63, base::kTracks - 1) == StepCondition::R8of8);

    // Updating an existing override to clamped/sanitized track defaults erases it.
    extras.setOverride(2, 1, 200, static_cast<StepCondition>(255));
    CHECK(extras.overrides.size() == 3);
    CHECK(extras.findOverride(2, 1) == nullptr);

    // Updating an existing override in place clamps prob and preserves vector size.
    extras.setOverride(2, 5, 150, StepCondition::R3of4);
    REQUIRE(extras.overrides.size() == 3);
    CHECK(extras.effectiveProb(2, 5) == 100);
    CHECK(extras.effectiveCond(2, 5) == StepCondition::R3of4);

    // Non-default trackProb / trackCond fallback and out-of-range step fallback.
    extras.setOverride(2, 5, 25, StepCondition::R3of4);
    extras.trackProb[1] = 75;
    extras.trackCond[1] = StepCondition::Always;
    extras.trackProb[5] = 25;
    extras.trackCond[5] = StepCondition::R1of2; // differs from override's R3of4 -> must remain after prune
    CHECK(extras.effectiveProb(-1, 1) == 75);
    CHECK(extras.effectiveProb(base::kStepsPerPattern, 1) == 75);
    CHECK(extras.effectiveCond(-1, 5) == StepCondition::R1of2);
    CHECK(extras.effectiveCond(base::kStepsPerPattern, 5) == StepCondition::R1of2);

    // Injecting corrupted entries directly into overrides (kept sorted) and track defaults checks defensive reads.
    extras.trackProb[3] = 250;
    extras.trackCond[3] = static_cast<StepCondition>(200);
    CHECK(extras.effectiveProb(0, 3) == 100);
    CHECK(extras.effectiveCond(0, 3) == StepCondition::Always);
    std::vector<StepModifier> unsorted;
    unsorted.reserve(extras.overrides.size() + 1);
    unsorted.push_back(StepModifier{0, 3, 180, static_cast<StepCondition>(199)});
    for (const auto& m : extras.overrides)
        unsorted.push_back(m);
    extras.overrides = std::move(unsorted);
    extras.overrides.push_back(
        StepModifier{static_cast<std::uint8_t>(base::kStepsPerPattern), 0, 10, StepCondition::First});
    extras.overrides.push_back(StepModifier{static_cast<std::uint8_t>(base::kStepsPerPattern),
                                            static_cast<std::uint8_t>(base::kTracks), 10, StepCondition::First});
    CHECK(extras.effectiveProb(0, 3) == 100);
    CHECK(extras.effectiveCond(0, 3) == StepCondition::Always);

    // Prune drops (10,1) matching new track default and both out-of-bounds entries, preserving single-field mismatch.
    extras.pruneDefaultOverrides();
    CHECK(extras.findOverride(10, 1) == nullptr);
    CHECK(extras.findOverride(2, 5) != nullptr);
    CHECK(extras.findOverride(63, base::kTracks - 1) != nullptr);
    CHECK(extras.findOverride(0, 3) != nullptr);
    CHECK(extras.effectiveProb(0, 3) == 100);
    CHECK(extras.effectiveCond(0, 3) == StepCondition::Always);
    for (std::size_t i = 0; i < extras.overrides.size(); ++i)
    {
        CHECK(extras.overrides[i].step < base::kStepsPerPattern);
        CHECK(extras.overrides[i].track < base::kTracks);
        if (i > 0)
            CHECK(StepModifier::before(extras.overrides[i - 1], extras.overrides[i]));
    }

    // Setting an override back to the non-default track base erases it cleanly.
    extras.setOverride(2, 5, 25, StepCondition::R1of2);
    CHECK(extras.findOverride(2, 5) == nullptr);
    CHECK(extras.effectiveProb(2, 5) == 25);
    CHECK(extras.effectiveCond(2, 5) == StepCondition::R1of2);
}
