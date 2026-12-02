// app::PowerHost (manual p.43–44): the UTILITY settings LCD BRIGHTNESS / SCREEN SAVER / AUTO STANDBY reach the policy,
// the engine's feed and the sources feed its conditions, the screen saver blanks / wakes through the dim hook, and
// AUTO STANDBY asks the app's standby hook (the boot menu's handoff) instead of cutting the power.
#include "app/PowerHost.h"
#include "app/SettingsValues.h"
#include "engine/Engine.h"

#include <catch_amalgamated.hpp>

using app::PowerHost;

namespace
{
constexpr double kMin = 60.0 * 1000.0;
constexpr double kHour = 60.0 * kMin;

// Frames every second from `from` to `to`; the number of dim changes seen.
void run(PowerHost& p, double from, double to, const engine::UiFeed* feed = nullptr)
{
    for (double t = from; t <= to; t += 1000.0)
        p.frame(t, feed);
}
} // namespace

TEST_CASE("power host: the UTILITY settings exist with the manual's defaults")
{
    app::SettingsValues s;
    REQUIRE(s.spec("system.lcdBrightness") != nullptr);
    REQUIRE(s.spec("system.screenSaver") != nullptr);
    REQUIRE(s.spec("system.autoStandby") != nullptr);
    CHECK(s.get("system.lcdBrightness", 0) == 3.0f);
    CHECK(s.get("system.screenSaver", 0) == 1.0f);
    CHECK(s.get("system.autoStandby", 0) == 1.0f);
    PowerHost p(nullptr, &s, 0);
    CHECK(p.policy().settings().lcdBrightness == 3);
    CHECK(p.policy().settings().screenSaver);
    CHECK(p.policy().settings().autoStandby);
}

TEST_CASE("power host: the screen saver blanks after 5 minutes and the waking operation is dropped")
{
    app::SettingsValues s;
    PowerHost p(nullptr, &s, 0);
    int changes = 0;
    bool dimmed = false;
    p.setDimHook([&](bool on) {
        ++changes;
        dimmed = on;
    });
    run(p, 0, 4.9 * kMin);
    CHECK(changes == 0);
    run(p, 4.9 * kMin, 5.1 * kMin);
    CHECK(changes == 1);
    CHECK(dimmed);
    CHECK_FALSE(p.operation(6 * kMin)); // wakes only
    CHECK(changes == 2);
    CHECK_FALSE(dimmed);
    CHECK(p.operation(6.1 * kMin)); // passes on
}

TEST_CASE("power host: SCREEN SAVER OFF in UTILITY is read within a frame or two")
{
    app::SettingsValues s;
    s.set("system.screenSaver", 0, 0.0f);
    PowerHost p(nullptr, &s, 0);
    bool dimmed = false;
    p.setDimHook([&](bool on) { dimmed = on; });
    run(p, 0, 20 * kMin);
    CHECK_FALSE(dimmed);
    s.set("system.screenSaver", 0, 1.0f);
    run(p, 20 * kMin, 26 * kMin); // the change counts as an operation: 5 minutes from it
    CHECK(dimmed);
}

TEST_CASE("power host: playback, a lit level and the sources keep the unit out of standby")
{
    app::SettingsValues s;
    s.set("system.screenSaver", 0, 0.0f);
    bool usb = true;
    PowerHost p(nullptr, &s, 0);
    p.setSources({{}, [&] { return usb; }, {}});
    engine::UiFeed feed {};
    feed.playing = true;
    for (double t = 0; t <= 5 * kHour; t += kMin)
        p.frame(t, &feed);
    CHECK_FALSE(p.policy().inStandby());

    feed.playing = false;
    feed.peak[0][0] = 0.1f; // a level indicator lit
    for (double t = 5 * kHour; t <= 10 * kHour; t += kMin)
        p.frame(t, &feed);
    CHECK_FALSE(p.policy().inStandby());

    feed.peak[0][0] = 0.0f; // silent, but a USB device is in the slot
    for (double t = 10 * kHour; t <= 15 * kHour; t += kMin)
        p.frame(t, &feed);
    CHECK_FALSE(p.policy().inStandby());

    usb = false;
    for (double t = 15 * kHour; t <= 18.9 * kHour; t += kMin)
        p.frame(t, &feed);
    CHECK_FALSE(p.policy().inStandby());
    for (double t = 18.9 * kHour; t <= 19.1 * kHour; t += kMin) // four hours after the device left
        p.frame(t, &feed);
    CHECK(p.policy().inStandby()); // reported; no standby hook here, so nothing else happens

    p.woke(20.5 * kHour);
    CHECK_FALSE(p.policy().inStandby());
}

TEST_CASE("power host: AUTO STANDBY asks the app's standby once; a refused one starts the four hours again")
{
    app::SettingsValues s;
    s.set("system.screenSaver", 0, 0.0f);
    PowerHost p(nullptr, &s, 0);
    int asked = 0;
    p.setStandbyHook([&] { ++asked; });
    for (double t = 0; t <= 3.9 * kHour; t += kMin)
        p.frame(t, nullptr);
    CHECK(asked == 0);
    for (double t = 3.9 * kHour; t <= 6 * kHour; t += kMin)
        p.frame(t, nullptr);
    CHECK(asked == 1); // once, not on every frame after the four hours

    p.woke(6 * kHour); // the app refused it (a write failed, or no boot menu handoff)
    CHECK_FALSE(p.policy().inStandby());
    for (double t = 6 * kHour; t <= 9.9 * kHour; t += kMin)
        p.frame(t, nullptr);
    CHECK(asked == 1);
    for (double t = 9.9 * kHour; t <= 10.1 * kHour; t += kMin)
        p.frame(t, nullptr);
    CHECK(asked == 2);
}
