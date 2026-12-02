#include "base/threads/Heartbeat.h"
#include "base/threads/Spawn.h"
#include "base/threads/ThreadMap.h"
#include "base/time/Dll.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <random>

using namespace base::threads;

TEST_CASE("ThreadMap: unit default follows the plan's core map")
{
    const ThreadMap m = unitThreadMap();
    REQUIRE(m[Role::Audio].realtime);
    REQUIRE(m[Role::Audio].priority == 80);
    REQUIRE(m[Role::Audio].cores == 0b0010);
    REQUIRE(m[Role::Dsp].cores == 0b1000);
    REQUIRE(m[Role::Clock].priority > m[Role::Audio].priority);
    REQUIRE(m[Role::Audio].priority > m[Role::Dsp].priority);
    REQUIRE(m[Role::Dsp].priority > m[Role::MidiIn].priority);
    for (std::size_t i = 0; i < kRoleCount; ++i)
        REQUIRE(m[static_cast<Role>(i)].priority < 99); // never 99 in user space
}

TEST_CASE("ThreadMap: parse overrides, report bad entries, describe")
{
    ThreadMap m = desktopThreadMap();
    std::string note;
    REQUIRE(m.apply("audio:1@75, worker:0+3@15", note));
    REQUIRE(m[Role::Audio].priority == 75);
    REQUIRE(m[Role::Audio].cores == 0b10);
    REQUIRE(m[Role::Worker].cores == 0b1001);
    REQUIRE(m[Role::Worker].priority == 15);
    REQUIRE_FALSE(m.apply("bogus:1, clock:x, audio:*@99", note));
    REQUIRE(note == "bogus:1, clock:x, audio:*@99");
    REQUIRE(m[Role::Audio].priority == 75); // bad entry left it alone
    REQUIRE(m.describe().find("audio:1@75") != std::string::npos);
}

TEST_CASE("ThreadMap: fitToLimit keeps the real-time order inside a small range")
{
    ThreadMap m = unitThreadMap();
    m.fitToLimit(20);
    REQUIRE(m[Role::Watchdog].priority == 20);
    REQUIRE(m[Role::Clock].priority == 19);
    REQUIRE(m[Role::Audio].priority == 18);
    REQUIRE(m[Role::Dsp].priority == 17);
    REQUIRE(m[Role::Recorder].priority >= 1);
    REQUIRE(m[Role::Clock].priority > m[Role::Audio].priority);
    REQUIRE(m[Role::UsbAudio].priority > m[Role::Strip].priority);

    ThreadMap roomy = unitThreadMap();
    roomy.fitToLimit(95); // enough room: the planned priorities stay
    REQUIRE(roomy[Role::Audio].priority == 80);
    REQUIRE(roomy[Role::Watchdog].priority == 90);
    REQUIRE(roomy[Role::Recorder].priority == 40);

    ThreadMap none = unitThreadMap();
    none.fitToLimit(0);
    REQUIRE_FALSE(none[Role::Audio].realtime);
}

TEST_CASE("spawn: runs the body with the role applied and DSP roles flush denormals")
{
    const ThreadMap m = desktopThreadMap();
    std::atomic<bool> ran {false};
    std::atomic<bool> ftz {false};
    std::atomic<bool> appliedSeen {false};
    {
        auto t = spawn(
            m, Role::Dsp,
            [&] {
                volatile float tiny = 1e-39f; // a denormal
                volatile float r = tiny * 0.5f;
                ftz = (r == 0.0f);
                ran = true;
            },
            "dsp-test", [&](const base::os::Applied&) { appliedSeen = true; });
        REQUIRE(t.ok());
        REQUIRE(t.value().id() != 0);
    }
    REQUIRE(ran);
    REQUIRE(appliedSeen);
#if defined(__x86_64__) || defined(__aarch64__) || defined(__arm__)
    REQUIRE(ftz);
#endif
}

TEST_CASE("Heartbeats: lateness grows when a role stops beating")
{
    Heartbeats h;
    h.enable(Role::Audio, 10'000'000);
    h.beat(Role::Audio);
    const auto s = h.status(Role::Audio);
    REQUIRE(s.registered);
    REQUIRE(s.beats == 1);
    REQUIRE(h.lateness(Role::Audio, s.lastNs + 5'000'000) == 0);
    REQUIRE(h.lateness(Role::Audio, s.lastNs + 25'000'000) == 15'000'000);
    REQUIRE(h.lateness(Role::Panel, s.lastNs + 1'000'000'000) == 0); // not registered
}

TEST_CASE("Dll: converges to the true period length under wake-up jitter")
{
    base::time::Dll dll;
    constexpr int kPeriod = 256;
    constexpr double kRate = 44100.0;
    const double trueNsPerFrame = 1e9 / (kRate * (1.0 + 120e-6)); // a device 120 ppm fast
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> jitter(0.0, 400'000.0); // up to 0.4 ms late wake-ups
    dll.reset(0, kPeriod, kRate, 0.5);
    double t = 0;
    std::int64_t lastFiltered = 0;
    for (int i = 1; i <= 4000; ++i) // ~23 s
    {
        t += kPeriod * trueNsPerFrame;
        lastFiltered = dll.update(static_cast<std::int64_t>(t + jitter(rng)));
    }
    REQUIRE(dll.nsPerFrame() == Catch::Approx(trueNsPerFrame).epsilon(2e-5));
    // The filtered time sits near the mean of the jitter (≈ 0.2 ms late), not on individual samples.
    REQUIRE(std::abs(static_cast<double>(lastFiltered) - t - 200'000.0) < 100'000.0);
}

TEST_CASE("ThreadMap & Role: Stream/Recorder/Watchdog pinning and runsDsp classification", "[threads]")
{
    const ThreadMap m = unitThreadMap();

    // Stream and Recorder run on Core 2 (never Core 3) with planned RT priorities.
    CHECK(m[Role::Stream].cores == 0b0100);
    CHECK(m[Role::Stream].cores != 0b1000);
    CHECK(m[Role::Stream].priority == 45);
    CHECK(m[Role::Stream].realtime);

    CHECK(m[Role::Recorder].cores == 0b0100);
    CHECK(m[Role::Recorder].cores != 0b1000);
    CHECK(m[Role::Recorder].priority == 40);
    CHECK(m[Role::Recorder].realtime);

    // Watchdog runs on Core 0 (never Core 2 or Core 3) at RT priority 90.
    CHECK(m[Role::Watchdog].cores == 0b0001);
    CHECK((m[Role::Watchdog].cores & (0b0100u | 0b1000u)) == 0);
    CHECK(m[Role::Watchdog].priority == 90);
    CHECK(m[Role::Watchdog].realtime);

    // runsDsp(): true only for DSP-executing roles.
    CHECK(runsDsp(Role::Audio));
    CHECK(runsDsp(Role::Dsp));
    CHECK(runsDsp(Role::UsbAudio));
    CHECK(runsDsp(Role::Stream));
    CHECK(runsDsp(Role::Recorder));
    CHECK(runsDsp(Role::BeatSync));

    CHECK_FALSE(runsDsp(Role::Ui));
    CHECK_FALSE(runsDsp(Role::Render));
    CHECK_FALSE(runsDsp(Role::Worker));
    CHECK_FALSE(runsDsp(Role::Watchdog));
    CHECK_FALSE(runsDsp(Role::Panel));
    CHECK_FALSE(runsDsp(Role::Strip));
    CHECK_FALSE(runsDsp(Role::Clock));
    CHECK_FALSE(runsDsp(Role::MidiIn));
    CHECK_FALSE(runsDsp(Role::MidiOut));
    CHECK_FALSE(runsDsp(Role::DevMgr));
    CHECK_FALSE(runsDsp(Role::Hotplug));
    CHECK_FALSE(runsDsp(Role::Pdjl));
}
