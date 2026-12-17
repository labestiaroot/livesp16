// app::SystemMonitor (PR-HF3): ONE source of truth for CPU / temperature / RAM & pools.
// Exercises the pure sampleFrom() computation, the stateful update()/sample()/snapshot() API,
// and PowerHost consumption of the shared snapshot temperature.
#include "app/PowerHost.h"
#include "app/SettingsValues.h"
#include "app/SystemMonitor.h"

#include "base/os/Cpu.h"

#include "hal/Platform.h"
#include "hal/System.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace
{
constexpr std::string_view kPrevStat =
    "cpu  1000 0 200 2800 0 0 0 0 0 0\n"
    "cpu0 100 0 0 900 0 0 0 0 0 0\n"
    "cpu1 200 50 50 700 0 0 0 0 0 0\n"
    "cpu2 500 0 0 500 0 0 0 0 0 0\n"
    "cpu3 100 0 0 900 0 0 0 0 0 0\n"
    "intr 12345 0 0 0\n"
    "ctxt 67890\n"
    "btime 1700000000\n"
    "processes 420\n"
    "procs_running 2\n"
    "procs_blocked 0\n"
    "softirq 99 10 20 0\n";

constexpr std::string_view kCurStat =
    "cpu  2550 0 400 5050 0 0 0 0 0 0\n"
    "cpu0 100 0 0 1900 0 0 0 0 0 0\n"
    "cpu1 600 50 150 1200 0 0 0 0 0 0\n"
    "cpu2 1400 0 100 500 0 0 0 0 0 0\n"
    "cpu3 300 0 50 1650 0 0 0 0 0 0\n"
    "intr 22345 0 0 0\n"
    "ctxt 99999\n"
    "btime 1700000000\n";

class CountingSensors final : public hal::Sensors
{
public:
    std::optional<float> socTemperatureC() override
    {
        ++socCalls;
        return platformTemp;
    }
    bool usbOvercurrent() override { return usbOc; }

    int socCalls = 0;
    std::optional<float> platformTemp = 10.0f;
    bool usbOc = false;
};

class CountingPlatform final : public hal::Platform
{
public:
    explicit CountingPlatform(hal::Platform& inner) : inner_(inner) {}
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

    CountingSensors sensors_;

private:
    hal::Platform& inner_;
};
} // namespace

TEST_CASE("system monitor: sampleFrom injects CPU deltas, temp, RSS and pool bytes", "[app][system-monitor]")
{
    const base::os::ProcStatSample prev = base::os::parseProcStat(kPrevStat);
    const base::os::ProcStatSample cur = base::os::parseProcStat(kCurStat);

    const auto snap = app::SystemMonitor::sampleFrom(prev, cur, 42.5f, 123456u, 987654u, 654321u);
    CHECK(snap.cpuPct == 44);
    CHECK(snap.corePct[0] == 0);
    CHECK(snap.corePct[1] == 50);
    CHECK(snap.corePct[2] == 100);
    CHECK(snap.corePct[3] == 25);
    CHECK(snap.coreCount == 4);
    CHECK(snap.tempC == Catch::Approx(42.5f));
    CHECK(snap.rssKb == 123456u);
    CHECK(snap.samplePoolBytes == 987654u);
    CHECK(snap.onDemandFxBytes == 654321u);
}

TEST_CASE("system monitor: sampleFrom optional/double temp overloads", "[app][system-monitor]")
{
    const base::os::ProcStatSample prev = base::os::parseProcStat(kPrevStat);
    const base::os::ProcStatSample cur = base::os::parseProcStat(kCurStat);

    const auto a = app::SystemMonitor::sampleFrom(prev, cur, std::optional<double>(42.5), 1u, 2u, 3u);
    CHECK(a.tempC == Catch::Approx(42.5f));

    const auto b = app::SystemMonitor::sampleFrom(prev, cur, std::optional<float>(), 1u, 2u, 3u);
    CHECK(b.tempC == Catch::Approx(-1.0f));

    const auto c = app::SystemMonitor::sampleFrom(prev, cur, 7.0, 1u, 2u, 3u);
    CHECK(c.tempC == Catch::Approx(7.0f));
}

TEST_CASE("system monitor: update() stores snapshot and CPU delta state", "[app][system-monitor]")
{
    app::SystemMonitor mon;
    mon.reset();
    const base::os::ProcStatSample prev = base::os::parseProcStat(kPrevStat);
    const base::os::ProcStatSample cur = base::os::parseProcStat(kCurStat);

    mon.update(prev, cur, 31.0, 555u, 777u, 888u);
    CHECK(mon.hasPrevious());
    const auto snap = mon.snapshot();
    CHECK(snap.cpuPct == 44);
    CHECK(snap.tempC == Catch::Approx(31.0f));
    CHECK(snap.rssKb == 555u);
    CHECK(snap.samplePoolBytes == 777u);
    CHECK(snap.onDemandFxBytes == 888u);

    const base::os::ProcStatSample& p = mon.previous();
    CHECK(p.aggBusy == cur.aggBusy);
    CHECK(p.aggTotal == cur.aggTotal);
    CHECK(p.count == cur.count);
}

TEST_CASE("system monitor: update(SystemSnapshot) overwrites latest", "[app][system-monitor]")
{
    app::SystemMonitor mon;
    mon.reset();
    app::SystemSnapshot s;
    s.cpuPct = 50;
    s.corePct = {10, 20, 30, 40};
    s.coreCount = 4;
    s.tempC = 21.0f;
    s.rssKb = 999u;
    s.samplePoolBytes = 123u;
    s.onDemandFxBytes = 456u;
    mon.update(s);
    const auto out = mon.snapshot();
    CHECK(out.cpuPct == 50);
    CHECK(out.corePct[2] == 30);
    CHECK(out.tempC == Catch::Approx(21.0f));
    CHECK(out.rssKb == 999u);
    CHECK(out.samplePoolBytes == 123u);
    CHECK(out.onDemandFxBytes == 456u);
}

TEST_CASE("system monitor: snapshot() is immutable and does not mutate CPU delta state", "[app][system-monitor]")
{
    app::SystemMonitor mon([]() { return std::optional<float>(37.25f); });
    const base::os::ProcStatSample prev = base::os::parseProcStat(kPrevStat);
    const base::os::ProcStatSample cur = base::os::parseProcStat(kCurStat);
    mon.update(prev, cur, 37.25f, 1024u, 2048u, 4096u);

    REQUIRE(mon.hasPrevious());
    const base::os::ProcStatSample before = mon.previous();

    const auto s1 = mon.snapshot();
    const auto s2 = mon.snapshot();
    CHECK(s1.cpuPct == s2.cpuPct);
    CHECK(s1.tempC == Catch::Approx(37.25f));
    CHECK(s1.samplePoolBytes == 2048u);
    CHECK(s1.onDemandFxBytes == 4096u);
    CHECK(s2.samplePoolBytes == 2048u);

    CHECK(mon.hasPrevious());
    const base::os::ProcStatSample after = mon.previous();
    CHECK(after.count == before.count);
    CHECK(after.aggBusy == before.aggBusy);
    CHECK(after.aggTotal == before.aggTotal);
    for (int i = 0; i < 4; ++i)
    {
        CHECK(after.busy[static_cast<std::size_t>(i)] == before.busy[static_cast<std::size_t>(i)]);
        CHECK(after.total[static_cast<std::size_t>(i)] == before.total[static_cast<std::size_t>(i)]);
    }
}

TEST_CASE("system monitor: sample() records pool bytes and temperature", "[app][system-monitor]")
{
    app::SystemMonitor mon([]() { return std::optional<float>(25.0f); });
    mon.sample(111u, 222u);
    const auto snap = mon.snapshot();
    CHECK(snap.samplePoolBytes == 111u);
    CHECK(snap.onDemandFxBytes == 222u);
    CHECK(snap.tempC == Catch::Approx(25.0f));
}

TEST_CASE("system monitor: reset() clears state", "[app][system-monitor]")
{
    app::SystemMonitor mon;
    const base::os::ProcStatSample prev = base::os::parseProcStat(kPrevStat);
    const base::os::ProcStatSample cur = base::os::parseProcStat(kCurStat);
    mon.update(prev, cur, 1.0f, 2u, 3u, 4u);
    REQUIRE(mon.hasPrevious());
    mon.reset();
    CHECK_FALSE(mon.hasPrevious());
    CHECK(mon.snapshot().cpuPct == 0);
    CHECK(mon.snapshot().samplePoolBytes == 0u);
}

TEST_CASE("power host: consumes SystemMonitor snapshot temperature without platform thermal sensor",
          "[app][system-monitor]")
{
    auto base = hal::createPlatform({{"clock", "virtual"}, {"display", "offscreen"}});
    REQUIRE(base.ok());
    CountingPlatform plat(*base.value());

    app::SettingsValues s;
    app::SystemMonitor mon([]() { return std::optional<float>(82.0f); });
    app::PowerHost p(&plat, &s, 0.0);
    p.setSystemMonitor(&mon);

    const int callsBefore = plat.sensors_.socCalls;
    mon.sample(0u, 0u);
    p.pollSensors(2.0);
    CHECK(p.thermalCaution());
    CHECK(plat.sensors_.socCalls == callsBefore);
}