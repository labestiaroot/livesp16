#include "hal/Controls.h"
#include "hal/Platform.h" // every hal interface must compile on its own and together

#include <catch_amalgamated.hpp>

#include <set>
#include <string>

using namespace hal;

TEST_CASE("control names are unique and round-trip")
{
    std::set<std::string_view> names;
    for (std::size_t i = 0; i < kControlCount; ++i)
    {
        const auto c = static_cast<Control>(i);
        const auto name = nameOf(c);
        REQUIRE_FALSE(name.empty());
        REQUIRE(names.insert(name).second);
        const auto back = controlFromName(name);
        REQUIRE(back.has_value());
        REQUIRE(*back == c);
    }
    REQUIRE_FALSE(controlFromName("pad.17").has_value());
    REQUIRE_FALSE(controlFromName("").has_value());
}

TEST_CASE("control helpers index the numbered groups")
{
    for (int n = 1; n <= 16; ++n)
    {
        REQUIRE(isPad(pad(n)));
        REQUIRE(indexOf(pad(n)) == n);
        REQUIRE(nameOf(pad(n)) == "pad." + std::to_string(n));
        REQUIRE(isStep(step(n)));
        REQUIRE(indexOf(step(n)) == n);
    }
    for (int n = 1; n <= 6; ++n)
    {
        REQUIRE(isKnob(knob(n)));
        REQUIRE(nameOf(knob(n)) == "enc." + std::to_string(n));
    }
    REQUIRE_FALSE(isPad(Control::Play));
    REQUIRE(indexOf(Control::Play) == 0);
}

TEST_CASE("control table is consistent")
{
    int padModes = 0;
    for (const auto& c : kControls)
    {
        if (c.kind == ControlKind::Pad)
            REQUIRE(c.maxValue == 127);
        if (c.kind == ControlKind::Absolute)
            REQUIRE(c.maxValue == 1023);
        if (c.kind == ControlKind::LampOnly)
            REQUIRE(c.lamp != LampKind::None);
        if (c.group == 1)
            ++padModes;
        if (c.name.starts_with("ext."))
            REQUIRE_FALSE(c.reference);
    }
    REQUIRE(padModes == 4);
    REQUIRE(info(Control::MainVolume).kind == ControlKind::Absolute);
    REQUIRE(kindName(ControlEvent::Kind::Pressure) == "pressure");
}

TEST_CASE("board profile bits")
{
    constexpr BoardProfile b {"t", "test", bit(OutputPort::Main) | bit(OutputPort::Phones), bit(InputPort::LineIn)};
    STATIC_REQUIRE(b.has(OutputPort::Main));
    STATIC_REQUIRE_FALSE(b.has(OutputPort::Out34));
    STATIC_REQUIRE(b.has(InputPort::LineIn));
}

TEST_CASE("system clock is monotonic and trusted on a host")
{
    SystemClock clock;
    const auto a = clock.monotonicNs();
    clock.sleepUntilNs(a + 1'000'000);
    REQUIRE(clock.monotonicNs() - a >= 1'000'000);
    REQUIRE(clock.wallTrusted());
}
