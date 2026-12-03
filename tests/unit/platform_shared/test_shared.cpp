#include "platform/shared/Settings.h"
#include "platform/shared/display/MemorySurface.h"
#include "platform/shared/input/QueuedPanel.h"
#include "platform/shared/midi/LoopbackMidi.h"
#include "platform/shared/system/DesktopTuning.h"
#include "platform/shared/system/SensorParsers.h"
#include "platform/shared/system/VirtualClock.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <limits>
#include <vector>

using namespace platform::shared;

TEST_CASE("loopback MIDI returns what was written with its time")
{
    LoopbackMidiSystem midi(2);
    REQUIRE(midi.list().size() == 2);
    REQUIRE_FALSE(midi.open("loop:3").ok());
    auto port = midi.open("loop:1");
    REQUIRE(port.ok());
    auto& p = *port.value();
    REQUIRE(p.inputHandle() >= 0);
    const std::uint8_t msg[] = {0x90, 60, 100, 0xF8};
    REQUIRE(p.write(msg) == 4);
    std::array<std::uint8_t, 2> buf {};
    std::int64_t t = 0;
    REQUIRE(p.read(buf, t) == 2);
    REQUIRE(t > 0);
    REQUIRE(buf[0] == 0x90);
    REQUIRE(p.read(buf, t) == 2);
    REQUIRE(buf[1] == 0xF8);
    REQUIRE(p.read(buf, t) == 0);
    REQUIRE(p.writeRealtime(0xFA));
    REQUIRE(p.read(buf, t) == 1);
    REQUIRE(buf[0] == 0xFA);
}

namespace
{
struct Sink final : hal::TriggerSink
{
    std::vector<int> hits, releases;
    void padHit(base::PadIndex pad, int velocity, std::int64_t) noexcept override
    {
        hits.push_back(pad.number() * 1000 + velocity);
    }
    void padRelease(base::PadIndex pad, std::int64_t) noexcept override { releases.push_back(pad.number()); }
};
} // namespace

TEST_CASE("queued panel feeds the trigger sink and the UI queue")
{
    QueuedPanel panel;
    Sink sink;
    REQUIRE(panel.start(&sink).ok());
    panel.tap(hal::pad(5), 90);
    panel.tap(hal::Control::Play);
    REQUIRE(sink.hits == std::vector<int> {5090});
    REQUIRE(sink.releases == std::vector<int> {5});
    hal::ControlEvent e;
    int n = 0;
    while (panel.pop(e))
    {
        REQUIRE(e.timeNs > 0);
        REQUIRE(e.source == hal::kSourceScript);
        ++n;
    }
    REQUIRE(n == 4);
    panel.stop();
    panel.tap(hal::pad(1));
    REQUIRE(sink.hits.size() == 1);
}

TEST_CASE("virtual clock only moves when told")
{
    VirtualClock c(100);
    REQUIRE(c.monotonicNs() == 100);
    c.sleepUntilNs(50);
    REQUIRE(c.monotonicNs() == 100);
    c.sleepUntilNs(1'000);
    REQUIRE(c.monotonicNs() == 1'000);
    c.advance(5);
    REQUIRE(c.monotonicNs() == 1'005);
    REQUIRE(c.wallTrusted());
}

TEST_CASE("memory display gives a soft surface")
{
    MemoryDisplay d({16, 8});
    REQUIRE_FALSE(d.createSurface(hal::RenderBackend::Gles2).ok());
    auto s = d.createSurface(hal::RenderBackend::Soft);
    REQUIRE(s.ok());
    auto* fb = s.value()->backBuffer();
    REQUIRE(fb->size == hal::Size {16, 8});
    REQUIRE(fb->strideBytes == 64);
    static_cast<std::uint32_t*>(fb->pixels)[16 * 2 + 3] = 0xABCDEFu;
    const hal::Rect r {1, 1, 2, 2};
    s.value()->present({&r, 1});
    auto& m = static_cast<MemorySurface&>(*s.value());
    REQUIRE(m.frames() == 1);
    REQUIRE(m.pixel(3, 2) == 0xABCDEFu);
    REQUIRE(m.lastDamage().size() == 1);
}

TEST_CASE("desktop tuning honours realtime=off and thread_map")
{
    hal::PlatformSettings s {{"realtime", "off"}, {"thread_map", "worker:0@5"}};
    DesktopTuning t(s);
    auto map = t.threadMap();
    const auto report = t.apply(map);
    REQUIRE_FALSE(report.realtimeGranted);
    REQUIRE_FALSE(map[base::threads::Role::Audio].realtime);
    REQUIRE(map[base::threads::Role::Worker].priority == 5);
    REQUIRE(map[base::threads::Role::Worker].cores == 1);
}

TEST_CASE("settings helpers")
{
    hal::PlatformSettings s {{"a", "12"}, {"b", "x"}, {"c", "on"}};
    REQUIRE(settingInt(s, "a", 0) == 12);
    REQUIRE(settingInt(s, "b", 7) == 7);
    REQUIRE(settingBool(s, "c", false));
    REQUIRE(settingBool(s, "missing", true));
    REQUIRE(setting(s, "missing", "d") == "d");
}

TEST_CASE("sensor parsers: thermal caution classification, sysfs GPIO value and debugfs USB_H1_OC")
{
    CHECK(classifyThermal(std::nullopt) == ThermalState::Unknown);
    CHECK(classifyThermal(std::numeric_limits<float>::quiet_NaN()) == ThermalState::Unknown);
    CHECK(classifyThermal(79.9f) == ThermalState::Normal);
    CHECK(classifyThermal(80.0f) == ThermalState::Caution);
    CHECK(classifyThermal(85.0f) == ThermalState::Caution);

    CHECK(parseGpioSysfsValue("0\n"));
    CHECK(parseGpioSysfsValue("  0  \r\n"));
    CHECK_FALSE(parseGpioSysfsValue("1\n"));
    CHECK_FALSE(parseGpioSysfsValue(""));
    CHECK_FALSE(parseGpioSysfsValue("   \t\n"));
    CHECK_FALSE(parseGpioSysfsValue("2\n"));
    CHECK_FALSE(parseGpioSysfsValue("00\n"));
    CHECK_FALSE(parseGpioSysfsValue("lo\n"));

    CHECK(parseUsbOvercurrentDebugGpio(" gpio-110 (USB_H1_OC ) in  lo\n"));
    CHECK_FALSE(parseUsbOvercurrentDebugGpio(" gpio-110 (USB_H1_OC ) in  hi\n"));

    // Prefix collision check: gpio-11 must not match gpio-110.
    constexpr std::string_view kUnrelated =
        "GPIOs 96-127, platform/20a8000.gpio, 20a8000.gpio:\n"
        " gpio-11  (SOME_OTHER_PIN ) in  lo\n";
    CHECK_FALSE(findUsbOvercurrentDebugGpio(kUnrelated).has_value());
    CHECK_FALSE(parseUsbOvercurrentDebugGpio(kUnrelated));

    constexpr std::string_view kMixedHi =
        "GPIOs 96-127, platform/20a8000.gpio, 20a8000.gpio:\n"
        " gpio-11  (SOME_OTHER_PIN ) in  lo\n"
        " gpio-110 (USB_H1_OC      ) in  hi\n";
    REQUIRE(findUsbOvercurrentDebugGpio(kMixedHi).has_value());
    CHECK_FALSE(*findUsbOvercurrentDebugGpio(kMixedHi));
    CHECK_FALSE(parseUsbOvercurrentDebugGpio(kMixedHi));

    constexpr std::string_view kMixedLo =
        "GPIOs 96-127, platform/20a8000.gpio, 20a8000.gpio:\n"
        " gpio-11  (SOME_OTHER_PIN ) in  hi\n"
        " gpio-110 (USB_H1_OC      ) in  lo\n";
    REQUIRE(findUsbOvercurrentDebugGpio(kMixedLo).has_value());
    CHECK(*findUsbOvercurrentDebugGpio(kMixedLo));
    CHECK(parseUsbOvercurrentDebugGpio(kMixedLo));
    CHECK_FALSE(parseUsbOvercurrentDebugGpio(""));
}
