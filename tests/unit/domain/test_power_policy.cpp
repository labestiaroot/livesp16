// AUTO STANDBY / SCREEN SAVER / LCD BRIGHTNESS (manual p.43 UTILITY, p.44 "About the auto standby function";
// domain/PowerPolicy.h).
#include "domain/PowerPolicy.h"

#include <catch_amalgamated.hpp>

using domain::PowerPolicy;

namespace
{
constexpr double kMin = 60.0 * 1000.0;
constexpr double kHour = 60.0 * kMin;

// Ticks once a minute from `from` (exclusive) to `to` (inclusive), as the app does (more often, in fact); the time of
// the first standby decision, or -1.
double runUntil(PowerPolicy& p, double from, double to, const PowerPolicy::Activity& a = {})
{
    for (double t = from + kMin; t <= to + 1e-6; t += kMin)
        if (p.tick(t, a).enterStandby)
            return t;
    return -1;
}
} // namespace

TEST_CASE("power: defaults are the manual's (brightness 3, screen saver on, auto standby on)")
{
    PowerPolicy p;
    CHECK(p.settings().lcdBrightness == 3);
    CHECK(p.settings().screenSaver);
    CHECK(p.settings().autoStandby);
    CHECK(PowerPolicy::backlightOf(1) == Catch::Approx(0.2f));
    CHECK(PowerPolicy::backlightOf(3) == Catch::Approx(0.6f));
    CHECK(PowerPolicy::backlightOf(5) == Catch::Approx(1.0f));
    CHECK(PowerPolicy::backlightOf(0) == Catch::Approx(0.2f)); // clamped
    CHECK(PowerPolicy::backlightOf(9) == Catch::Approx(1.0f));
}

TEST_CASE("power: LCD BRIGHTNESS changes the backlight, clamped to 1..5")
{
    PowerPolicy p;
    auto s = p.settings();
    s.lcdBrightness = 5;
    auto d = p.apply(s, 0);
    CHECK(d.backlightChanged);
    CHECK(d.backlight == Catch::Approx(1.0f));
    d = p.apply(s, 1); // unchanged: nothing to do
    CHECK_FALSE(d.backlightChanged);
    s.lcdBrightness = -4;
    d = p.apply(s, 2);
    CHECK(p.settings().lcdBrightness == 1);
    CHECK(d.backlight == Catch::Approx(0.2f));
}

TEST_CASE("power: the screen saver starts after 5 minutes without an operation, even while playing")
{
    PowerPolicy p({3, true, false}, 0);
    PowerPolicy::Activity playing;
    playing.playing = true;
    CHECK_FALSE(p.tick(4.9 * kMin, playing).dimChanged);
    auto d = p.tick(5.0 * kMin, playing);
    CHECK(d.dimChanged);
    CHECK(d.dimmed);
    CHECK(p.dimmed());
    CHECK_FALSE(p.tick(6 * kMin, playing).dimChanged); // reported once

    // The waking operation is swallowed; the next one passes.
    PowerPolicy::Decision w;
    CHECK_FALSE(p.operation(7 * kMin, w));
    CHECK(w.dimChanged);
    CHECK_FALSE(w.dimmed);
    PowerPolicy::Decision w2;
    CHECK(p.operation(7.1 * kMin, w2));
    CHECK_FALSE(w2.dimChanged);

    // Operations keep it away.
    for (double t = 8 * kMin; t < 30 * kMin; t += 4 * kMin)
    {
        PowerPolicy::Decision x;
        CHECK(p.operation(t, x));
        CHECK_FALSE(p.tick(t + 3.9 * kMin, playing).dimChanged);
    }
}

TEST_CASE("power: SCREEN SAVER OFF never dims, and turning it off lights a dimmed screen")
{
    PowerPolicy p({3, true, false}, 0);
    CHECK(p.tick(5 * kMin, {}).dimmed);
    auto s = p.settings();
    s.screenSaver = false;
    auto d = p.apply(s, 6 * kMin);
    CHECK(d.dimChanged);
    CHECK_FALSE(d.dimmed);
    CHECK_FALSE(p.tick(60 * kMin, {}).dimChanged);
}

TEST_CASE("power: auto standby after 4 hours with every condition met")
{
    PowerPolicy p({3, false, true}, 0);
    CHECK(runUntil(p, 0, 5 * kHour) == Catch::Approx(4 * kHour));
    CHECK(p.inStandby());
    CHECK(runUntil(p, 5 * kHour, 6 * kHour) < 0); // once

    // WAKE UP: lit at the set brightness, the four hours start again.
    const auto d = p.woke(6 * kHour);
    CHECK_FALSE(p.inStandby());
    CHECK(d.backlightChanged);
    CHECK(d.backlight == Catch::Approx(0.6f));
    CHECK(runUntil(p, 6 * kHour, 11 * kHour) == Catch::Approx(10 * kHour));
}

TEST_CASE("power: each standby condition restarts the four hours")
{
    using A = PowerPolicy::Activity;
    const A breakers[] = {
        {true, false, false, false, false}, // playback running
        {false, true, false, false, false}, // a track level indicator lit
        {false, false, true, false, false}, // a PRO DJ LINK connection
        {false, false, false, true, false}, // a USB device in the slot
        {false, false, false, false, true}, // USB MASS STORAGE MODE
    };
    for (const auto& b : breakers)
    {
        PowerPolicy p({3, false, true}, 0);
        CHECK(runUntil(p, 0, 3 * kHour) < 0);
        CHECK(runUntil(p, 3 * kHour, 3.5 * kHour, b) < 0); // the condition holds for half an hour
        // Four hours after the condition ended (the last tick that saw it was at 3.5 h).
        CHECK(runUntil(p, 3.5 * kHour, 9 * kHour) == Catch::Approx(7.5 * kHour + kMin));
    }
    // While a condition holds, never.
    PowerPolicy p({3, false, true}, 0);
    A usb;
    usb.usbDevice = true;
    CHECK(runUntil(p, 0, 24 * kHour, usb) < 0);
}

TEST_CASE("power: an operation restarts the four hours; AUTO STANDBY OFF never sleeps")
{
    PowerPolicy p({3, false, true}, 0);
    CHECK(runUntil(p, 0, 3 * kHour) < 0);
    PowerPolicy::Decision d;
    CHECK(p.operation(3.5 * kHour, d));
    CHECK(runUntil(p, 3 * kHour, 9 * kHour) == Catch::Approx(7.5 * kHour));

    PowerPolicy off({3, true, false}, 0);
    CHECK(runUntil(off, 0, 48 * kHour) < 0);

    // Turning it on counts from that moment.
    PowerPolicy late({3, false, false}, 0);
    CHECK(runUntil(late, 0, 10 * kHour) < 0);
    auto s = late.settings();
    s.autoStandby = true;
    late.apply(s, 10 * kHour);
    CHECK(runUntil(late, 10 * kHour, 15 * kHour) == Catch::Approx(14 * kHour));
}
