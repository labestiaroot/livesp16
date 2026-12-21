// PR-COV-1 QA (Partition 4 — hal): bounds, invalid-enum, overflow-safe LoadMeter, and SystemClock::wallTrusted checks.
#include "hal/Audio.h"
#include "hal/Clock.h"
#include "hal/Controls.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace
{
class DefaultClockStub final : public hal::Clock
{
public:
    std::int64_t monotonicNs() const noexcept override { return 0; }
    std::int64_t wallNs() const noexcept override { return 0; }
    void sleepUntilNs(std::int64_t) noexcept override {}
};
} // namespace

TEST_CASE("cov1.hal.controls: info and nameOf guard Control::Count and out-of-range values", "[cov1][hal]")
{
    for (const auto c :
         {hal::Control::Count, static_cast<hal::Control>(hal::kControlCount + 1), static_cast<hal::Control>(0xFFFFu)})
    {
        const auto& meta = hal::info(c);
        CHECK(meta.name.empty());
        CHECK(meta.kind == hal::ControlKind::LampOnly);
        CHECK(meta.lamp == hal::LampKind::None);
        CHECK(meta.maxValue == 0);
        CHECK(meta.group == 0);
        CHECK_FALSE(meta.reference);
        CHECK(hal::nameOf(c).empty());
    }

    const auto& first = hal::info(hal::Control::Pad1);
    CHECK(first.name == "pad.1");
    CHECK(first.kind == hal::ControlKind::Pad);
    CHECK(first.lamp == hal::LampKind::Rgb);
    CHECK(first.maxValue == 127);
    CHECK(first.group == 0);
    CHECK(first.reference);

    const auto& last = hal::info(static_cast<hal::Control>(hal::kControlCount - 1));
    CHECK_FALSE(last.name.empty());
    CHECK(last.name == "ext.project");
    CHECK_FALSE(last.reference);
}

TEST_CASE("cov1.hal.controls: kindName covers all valid kinds and returns empty for invalid values", "[cov1][hal]")
{
    CHECK(hal::kindName(hal::ControlEvent::Kind::Press) == "press");
    CHECK(hal::kindName(hal::ControlEvent::Kind::Release) == "release");
    CHECK(hal::kindName(hal::ControlEvent::Kind::Turn) == "turn");
    CHECK(hal::kindName(hal::ControlEvent::Kind::Value) == "value");
    CHECK(hal::kindName(hal::ControlEvent::Kind::Touch) == "touch");
    CHECK(hal::kindName(hal::ControlEvent::Kind::Pressure) == "pressure");

    CHECK(hal::kindName(static_cast<hal::ControlEvent::Kind>(6)).empty());
    CHECK(hal::kindName(static_cast<hal::ControlEvent::Kind>(128)).empty());
    CHECK(hal::kindName(static_cast<hal::ControlEvent::Kind>(255)).empty());
}

TEST_CASE("cov1.hal.controls: controlFromName round-trips valid entries and rejects invalid names", "[cov1][hal]")
{
    for (std::size_t i = 0; i < hal::kControlCount; ++i)
    {
        const auto c = static_cast<hal::Control>(i);
        const auto name = hal::nameOf(c);
        const auto parsed = hal::controlFromName(name);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == c);
    }

    for (const std::string_view bad :
         {"", "pad.0", "pad.17", "PAD.1", "step.0", "step.17", "enc.0", "enc.7", "pad.1 ", "unknown", "ext.missing"})
    {
        CHECK_FALSE(hal::controlFromName(bad).has_value());
    }
}

TEST_CASE("cov1.hal.controls: indexOf, isPad, isStep and isKnob across full and out-of-range values", "[cov1][hal]")
{
    int pads = 0;
    int steps = 0;
    int knobs = 0;

    for (std::size_t i = 0; i < hal::kControlCount; ++i)
    {
        const auto c = static_cast<hal::Control>(i);
        const bool p = hal::isPad(c);
        const bool s = hal::isStep(c);
        const bool k = hal::isKnob(c);
        const int idx = hal::indexOf(c);

        if (c >= hal::Control::Pad1 && c <= hal::Control::Pad16)
        {
            CHECK(p);
            CHECK_FALSE(s);
            CHECK_FALSE(k);
            CHECK(idx == static_cast<int>(c) - static_cast<int>(hal::Control::Pad1) + 1);
            ++pads;
        }
        else if (c >= hal::Control::Step1 && c <= hal::Control::Step16)
        {
            CHECK_FALSE(p);
            CHECK(s);
            CHECK_FALSE(k);
            CHECK(idx == static_cast<int>(c) - static_cast<int>(hal::Control::Step1) + 1);
            ++steps;
        }
        else if (c >= hal::Control::Knob1 && c <= hal::Control::Knob6)
        {
            CHECK_FALSE(p);
            CHECK_FALSE(s);
            CHECK(k);
            CHECK(idx == static_cast<int>(c) - static_cast<int>(hal::Control::Knob1) + 1);
            ++knobs;
        }
        else
        {
            CHECK_FALSE(p);
            CHECK_FALSE(s);
            CHECK_FALSE(k);
            CHECK(idx == 0);
        }
    }
    CHECK(pads == 16);
    CHECK(steps == 16);
    CHECK(knobs == 6);

    for (const auto bad :
         {hal::Control::Count, static_cast<hal::Control>(hal::kControlCount + 5), static_cast<hal::Control>(0xFFFFu)})
    {
        CHECK_FALSE(hal::isPad(bad));
        CHECK_FALSE(hal::isStep(bad));
        CHECK_FALSE(hal::isKnob(bad));
        CHECK(hal::indexOf(bad) == 0);
    }

    CHECK_FALSE(hal::isPad(hal::pad(0)));
    CHECK(hal::nameOf(hal::pad(0)).empty());
    CHECK_FALSE(hal::isPad(hal::pad(17)));
    CHECK_FALSE(hal::isStep(hal::step(0)));
    CHECK_FALSE(hal::isStep(hal::step(17)));
    CHECK_FALSE(hal::isKnob(hal::knob(0)));
    CHECK_FALSE(hal::isKnob(hal::knob(7)));
    CHECK(hal::indexOf(hal::pad(1)) == 1);
    CHECK(hal::indexOf(hal::pad(16)) == 16);
    CHECK(hal::indexOf(hal::step(1)) == 1);
    CHECK(hal::indexOf(hal::step(16)) == 16);
    CHECK(hal::indexOf(hal::knob(1)) == 1);
    CHECK(hal::indexOf(hal::knob(6)) == 6);
}

TEST_CASE("cov1.hal.loadmeter: empty take, non-positive periods, over-100% clamp and overflow-safe huge spentNs",
          "[cov1][hal]")
{
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
    constexpr std::int64_t kThreshold = kMax / 1000;

    hal::LoadMeter empty;
    CHECK(static_cast<double>(empty.last()) == Catch::Approx(0.0).margin(0.0));
    CHECK(static_cast<double>(empty.take()) == Catch::Approx(-1.0).margin(0.0));

    // periodNs <= 0 is ignored and leaves the window empty.
    hal::LoadMeter badPeriod;
    badPeriod.record(500, 0);
    badPeriod.record(500, -1);
    badPeriod.record(-500, -1000);
    badPeriod.record(kMax, kMin);
    CHECK(static_cast<double>(badPeriod.last()) == Catch::Approx(0.0).margin(0.0));
    CHECK(static_cast<double>(badPeriod.take()) == Catch::Approx(-1.0).margin(0.0));

    // Negative spentNs clamps to 0 while still counting the period.
    hal::LoadMeter negSpent;
    negSpent.record(-42, 1'000'000);
    CHECK(static_cast<double>(negSpent.last()) == Catch::Approx(0.0).margin(0.0));
    CHECK(static_cast<double>(negSpent.take()) == Catch::Approx(0.0).margin(0.0));
    CHECK(static_cast<double>(negSpent.take()) == Catch::Approx(-1.0).margin(0.0));

    // > 100% load: last() tracks up to 10.0 (10000 permille), take() keeps true ratio.
    hal::LoadMeter over;
    over.record(1'500'000, 1'000'000);
    CHECK(static_cast<double>(over.last()) == Catch::Approx(1.5).epsilon(1e-5));
    CHECK(static_cast<double>(over.take()) == Catch::Approx(1.5).epsilon(1e-5));
    over.record(15'000'000, 1'000'000);
    CHECK(static_cast<double>(over.last()) == Catch::Approx(10.0).margin(0.0));
    CHECK(static_cast<double>(over.take()) == Catch::Approx(15.0).epsilon(1e-5));

    // Exact safe-multiply boundary (if branch: kThreshold * 1000 < kMax, so integer permille truncates to 0)
    // vs overflow-safe double branch (else branch: (kThreshold + 1) * 1000.0 > kMax, so permille is 1).
    hal::LoadMeter atBoundary;
    atBoundary.record(kThreshold, kMax);
    CHECK(static_cast<double>(atBoundary.last()) == Catch::Approx(0.0).margin(0.0));
    CHECK(static_cast<double>(atBoundary.take()) == Catch::Approx(0.001).epsilon(1e-3));

    hal::LoadMeter pastBoundary;
    pastBoundary.record(kThreshold + 1, kMax);
    CHECK(static_cast<double>(pastBoundary.last()) == Catch::Approx(0.001).epsilon(1e-5));
    CHECK(static_cast<double>(pastBoundary.take()) == Catch::Approx(0.001).epsilon(1e-3));

    hal::LoadMeter hugeEqual;
    hugeEqual.record(kMax, kMax);
    CHECK(static_cast<double>(hugeEqual.last()) == Catch::Approx(1.0).margin(0.0));
    CHECK(static_cast<double>(hugeEqual.take()) == Catch::Approx(1.0).epsilon(1e-5));

    // Huge spentNs with ratio >= 10000.0 in the overflow-safe branch clamps last() to 10.0 without UB.
    hal::LoadMeter hugeOver;
    hugeOver.record(kMax, 1);
    CHECK(static_cast<double>(hugeOver.last()) == Catch::Approx(10.0).margin(0.0));
    const double hugeAvg = static_cast<double>(hugeOver.take());
    CHECK(std::isfinite(hugeAvg));
    CHECK(hugeAvg > 1000.0);

    hal::LoadMeter hugeMidOver;
    hugeMidOver.record(kMax, kMax / 20'000);
    CHECK(static_cast<double>(hugeMidOver.last()) == Catch::Approx(10.0).margin(0.0));
    const double midOverAvg = static_cast<double>(hugeMidOver.take());
    CHECK(std::isfinite(midOverAvg));
    CHECK(midOverAvg == Catch::Approx(20000.0).epsilon(1e-2));
}

TEST_CASE("cov1.hal.clock: SystemClock::wallTrusted matches 2020-01-01 threshold and base default is true",
          "[cov1][hal]")
{
    constexpr std::int64_t kTrustedEpochNs = 1'577'836'800'000'000'000LL;
    hal::SystemClock sys;
    const std::int64_t wall = sys.wallNs();
    const bool trusted = sys.wallTrusted();
    CHECK(trusted == (wall > kTrustedEpochNs));
    CHECK(trusted);
    CHECK(sys.monotonicNs() > 0);

    DefaultClockStub stub;
    CHECK(stub.wallTrusted());
}
