// app::PowerHost (manual p.43–44): the UTILITY settings LCD BRIGHTNESS / SCREEN SAVER / AUTO STANDBY reach the policy,
// the engine's feed and the sources feed its conditions, the screen saver blanks / wakes through the dim hook, and
// AUTO STANDBY asks the app's standby hook (the boot menu's handoff) instead of cutting the power.
#include "app/PowerHost.h"
#include "app/SettingsValues.h"
#include "app/Telemetry.h"
#include "engine/Engine.h"
#include "hal/Platform.h"

#include <catch_amalgamated.hpp>

#include <limits>
#include <optional>
#include <string>
#include <vector>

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

namespace
{
class FakeSensors final : public hal::Sensors
{
public:
    std::optional<float> socTemperatureC() override { return tempC; }
    bool usbOvercurrent() override { return usbOc; }

    std::optional<float> tempC;
    bool usbOc = false;
};

class SensorTestPlatform final : public hal::Platform
{
public:
    explicit SensorTestPlatform(hal::Platform& inner) : inner_(inner) {}
    std::string_view id() const noexcept override { return inner_.id(); }
    std::string describe() const override { return inner_.describe(); }
    hal::Capabilities caps() const noexcept override { return inner_.caps(); }
    const hal::BoardProfile& board() const noexcept override { return inner_.board(); }
    hal::Clock& clock() noexcept override { return inner_.clock(); }
    hal::AudioSystem& audio() noexcept override { return inner_.audio(); }
    hal::MidiSystem& midi() noexcept override { return inner_.midi(); }
    hal::Storage& storage() noexcept override { return inner_.storage(); }
    hal::Power& power() noexcept override { return inner_.power(); }
    hal::Sensors& sensors() noexcept override { return sensors_; }
    hal::SystemTuning& tuning() noexcept override { return inner_.tuning(); }
    base::threads::ThreadMap& threadMap() noexcept override { return inner_.threadMap(); }

    FakeSensors sensors_;

private:
    hal::Platform& inner_;
};
} // namespace

TEST_CASE("power host: pollSensors thermal caution >= 80 C hysteresis (< 75 C clear) and USB-A OC rising edge")
{
    auto base = hal::createPlatform({{"clock", "virtual"}, {"display", "offscreen"}});
    REQUIRE(base.ok());
    SensorTestPlatform plat(*base.value());
    app::SettingsValues s;
    PowerHost p(&plat, &s, 0.0);

    std::vector<std::string> cautions;
    p.setCautionHook([&](std::string_view msg) { cautions.emplace_back(msg); });

    plat.sensors_.tempC = 79.9f;
    p.pollSensors(0.0);
    CHECK_FALSE(p.thermalCaution());
    CHECK_FALSE(p.usbOvercurrent());
    CHECK(cautions.empty());

    // Within kSensorEveryMs (1000 ms), pollSensors is throttled.
    plat.sensors_.tempC = 85.0f;
    p.pollSensors(500.0);
    CHECK_FALSE(p.thermalCaution());
    CHECK(cautions.empty());

    // Exact >= 80 C threshold fires caution once.
    plat.sensors_.tempC = 80.0f;
    p.pollSensors(1000.0);
    CHECK(p.thermalCaution());
    REQUIRE(cautions.size() == 1);
    CHECK(cautions[0] == "THERMAL CAUTION: >= 80 C");

    // Duplicate alerts suppressed at >= 80 C and in hysteresis band [75, 80).
    plat.sensors_.tempC = 85.0f;
    p.pollSensors(2000.0);
    CHECK(p.thermalCaution());
    CHECK(cautions.size() == 1);

    plat.sensors_.tempC = 76.0f;
    p.pollSensors(3000.0);
    CHECK(p.thermalCaution());
    CHECK(cautions.size() == 1);

    // Exact 75.0 C does NOT clear (must be strictly < 75 C).
    plat.sensors_.tempC = 75.0f;
    p.pollSensors(4000.0);
    CHECK(p.thermalCaution());
    CHECK(cautions.size() == 1);

    // Below 75 C re-arms the hysteresis latch.
    plat.sensors_.tempC = 74.9f;
    p.pollSensors(5000.0);
    CHECK_FALSE(p.thermalCaution());
    CHECK(cautions.size() == 1);

    // Crossing >= 80 C again fires a fresh caution.
    plat.sensors_.tempC = 82.0f;
    p.pollSensors(6000.0);
    CHECK(p.thermalCaution());
    REQUIRE(cautions.size() == 2);
    CHECK(cautions[1] == "THERMAL CAUTION: >= 80 C");

    // nullopt / NaN temperature readings are safely ignored.
    plat.sensors_.tempC = std::nullopt;
    p.pollSensors(7000.0);
    CHECK(p.thermalCaution());
    plat.sensors_.tempC = std::numeric_limits<float>::quiet_NaN();
    p.pollSensors(8000.0);
    CHECK(p.thermalCaution());

    // USB-A overcurrent: fires on rising edge, suppresses while latched, clears cleanly, re-arms.
    plat.sensors_.usbOc = true;
    p.pollSensors(9000.0);
    CHECK(p.usbOvercurrent());
    REQUIRE(cautions.size() == 3);
    CHECK(cautions[2] == "USB-A OVERCURRENT DETECTED");

    p.pollSensors(10000.0);
    CHECK(p.usbOvercurrent());
    CHECK(cautions.size() == 3);

    plat.sensors_.usbOc = false;
    p.pollSensors(11000.0);
    CHECK_FALSE(p.usbOvercurrent());
    CHECK(cautions.size() == 3);

    plat.sensors_.usbOc = true;
    p.pollSensors(12000.0);
    CHECK(p.usbOvercurrent());
    REQUIRE(cautions.size() == 4);
    CHECK(cautions[3] == "USB-A OVERCURRENT DETECTED");
}

TEST_CASE("telemetry: normalizeSocTempC classifies kernel 3.0.101 degC integers vs millidegC", "[app][telemetry]")
{
    CHECK(app::normalizeSocTempC(31) == Catch::Approx(31.0));
    CHECK(app::normalizeSocTempC(42) == Catch::Approx(42.0));
    CHECK(app::normalizeSocTempC(0) == Catch::Approx(0.0));
    CHECK(app::normalizeSocTempC(-5) == Catch::Approx(-5.0));
    CHECK(app::normalizeSocTempC(42500) == Catch::Approx(42.5));
    CHECK(app::normalizeSocTempC(-4500) == Catch::Approx(-4.5));
    CHECK(app::normalizeSocTempC(999) == Catch::Approx(999.0));
    CHECK(app::normalizeSocTempC(1000) == Catch::Approx(1.0));
    CHECK(app::normalizeSocTempC(-1000) == Catch::Approx(-1.0));
}
