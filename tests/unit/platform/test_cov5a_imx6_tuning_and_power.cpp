// COV-5A: the unit's system tuning and power sequencing.
//
// The tuning tests always run against a temporary proc/sys root through TuningOps; the power tests use an adopted
// socket pair for the panel and never touch /dev, /sys or /proc directly. The display is always null: this binary
// already links the Imx6Display stubs from test_d2_imx6_standby_spi_midi_safety.cpp (ODR).
#include "base/os/Process.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "hal/System.h"
#include "platform/imx6/io/PanelCodec.h"
#include "platform/imx6/io/PanelLink.h"
#include "platform/imx6/io/SpiDevice.h"
#include "platform/imx6/system/Imx6Power.h"
#include "platform/imx6/system/Imx6Tuning.h"
#include "platform/shared/linux/system/LinuxStorage.h"

#include <catch_amalgamated.hpp>

#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace pio = platform::imx6::io;
using platform::imx6::Imx6Power;
using platform::imx6::Imx6Tuning;
using platform::imx6::TuningOps;

namespace
{
namespace fs = std::filesystem;
namespace threads = base::threads;

constexpr std::int64_t kMs = 1'000'000;

// A fresh artifact tree with proc/ and sys/ roots; removed on scope exit.
class Scratch
{
public:
    explicit Scratch(std::string_view name) : root_(fs::path(APP_ARTIFACT_DIR) / "cov5a" / std::string(name))
    {
        std::error_code ec;
        fs::remove_all(root_, ec);
        proc = root_ / "proc";
        sys = root_ / "sys";
        fs::create_directories(proc, ec);
        fs::create_directories(sys, ec);
    }
    ~Scratch()
    {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    const fs::path& root() const noexcept { return root_; }
    fs::path proc;
    fs::path sys;

private:
    fs::path root_;
};

void writeFile(const fs::path& path, std::string_view text)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    REQUIRE(out);
    out << text;
    out.flush();
    REQUIRE(out);
}

std::string readFile(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::string text;
    in >> text;
    return text;
}

// /proc/<pid>/stat: pid (comm) state, ppid..cmajflt (10 fields), utime, stime. utime is index 13.
std::string taskStat(const std::string& comm, std::uint64_t utime, std::uint64_t stime = 0)
{
    std::string line = "101 (" + comm + ") S";
    for (int i = 1; i <= 10; ++i)
        line += " " + std::to_string(i);
    line += " " + std::to_string(utime) + " " + std::to_string(stime) + "\n";
    return line;
}

// /proc/<pid>/stat with rt_priority/policy in fields 40/41: fields[0]=pid, [1]=(comm), then 39 tokens.
std::string driverStat(const std::string& comm, int rtPriority = 50, int policy = 1)
{
    std::vector<std::string> tokens(std::size_t{39}, "0");
    tokens[0] = "S";
    tokens[37] = std::to_string(rtPriority);
    tokens[38] = std::to_string(policy);
    std::string line = "123 (" + comm + ")";
    for (const auto& token : tokens)
        line += " " + token;
    return line + "\n";
}

struct MonotonicSequence
{
    std::vector<std::int64_t> values;
    std::size_t next = 0;
    std::int64_t operator()() noexcept
    {
        if (values.empty())
            return 0;
        const std::size_t at = next < values.size() ? next++ : values.size() - 1;
        return values[at];
    }
};

std::function<std::int64_t()> sequence(std::vector<std::int64_t> values)
{
    auto state = std::make_shared<MonotonicSequence>();
    state->values = std::move(values);
    return [state]() noexcept { return (*state)(); };
}

// RAII: saves one environment variable through base::os::environment and restores it on scope exit.
class ScopedEnv
{
public:
    explicit ScopedEnv(const char* name) : name_(name), previous_(base::os::environment(name)) {}
    ~ScopedEnv()
    {
        if (previous_)
            (void)::setenv(name_.c_str(), previous_->c_str(), 1);
        else
            (void)::unsetenv(name_.c_str());
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    std::string name_;
    std::optional<std::string> previous_;
};

template <typename F> bool waitFor(F&& f)
{
    for (int i = 0; i < 400; ++i)
    {
        if (f())
            return true;
        base::os::sleepForNs(5 * kMs);
    }
    return false;
}

bool widenTrue() noexcept
{
    return true;
}
bool widenFalse() noexcept
{
    return false;
}
int rtLimit99() noexcept
{
    return 99;
}
int rtLimit0() noexcept
{
    return 0;
}
bool lockTrue() noexcept
{
    return true;
}
bool lockFalse() noexcept
{
    return false;
}
std::int64_t monoZero() noexcept
{
    return 0;
}
long clkTck100() noexcept
{
    return 100;
}
long clkTck0() noexcept
{
    return 0;
}

struct AffinityRecord
{
    pid_t pid = 0;
    cpu_set_t set{};
};
std::vector<AffinityRecord> gAffinity;

int recordAffinity(pid_t pid, std::size_t, const cpu_set_t* set) noexcept
{
    gAffinity.push_back({pid, *set});
    return 0;
}

int failAffinity(pid_t, std::size_t, const cpu_set_t*) noexcept
{
    errno = EPERM;
    return -1;
}

fs::path taskDir(const fs::path& proc, int tid)
{
    return proc / "self" / "task" / std::to_string(tid);
}

void writeTask(const fs::path& proc, int tid, const std::string& comm, std::uint64_t ticks, std::string_view sched = {},
               std::string_view status = {})
{
    const auto dir = taskDir(proc, tid);
    writeFile(dir / "stat", taskStat(comm, ticks));
    if (! sched.empty())
        writeFile(dir / "sched", sched);
    if (! status.empty())
        writeFile(dir / "status", status);
}

// Three 1 s watchdog passes with growing ticks: returns how many demotions the counter text allows.
int watchdogDemotionsFor(const fs::path& proc, const fs::path& sys, std::string_view schedText)
{
    std::atomic<int> demotes{0};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.clkTck = &clkTck100;
    ops.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL, 3'000'000'000LL});
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
    ops.schedSetScheduler = [&demotes](pid_t, int, const struct sched_param*) noexcept
    {
        demotes.fetch_add(1);
        return 0;
    };
    Imx6Tuning tuning(hal::PlatformSettings{}, proc.string(), sys.string(), ops);
    for (int i = 0; i < 3; ++i)
    {
        writeTask(proc, 10, "worker", static_cast<std::uint64_t>(1000 + i * 100));
        writeFile(taskDir(proc, 10) / "sched", schedText);
        tuning.checkRtWatchdog();
    }
    return demotes.load();
}

struct PanelFrames
{
    std::mutex mutex;
    std::vector<std::array<std::uint8_t, pio::kFrameBytes>> tx;
};
PanelFrames gPanelFrames;

int panelIoctl(int, unsigned long request, void* arg) noexcept
{
    if (request == pio::kReqTransfer)
    {
        const auto* transfer = static_cast<const pio::SpiTransfer*>(arg);
        std::array<std::uint8_t, pio::kFrameBytes> frame{};
        std::memcpy(frame.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(transfer->txBuf)),
                    frame.size());
        std::lock_guard<std::mutex> lock(gPanelFrames.mutex);
        gPanelFrames.tx.push_back(frame);
    }
    return 0;
}

template <typename F> bool anyFrame(F&& predicate)
{
    std::lock_guard<std::mutex> lock(gPanelFrames.mutex);
    return std::any_of(gPanelFrames.tx.begin(), gPanelFrames.tx.end(), std::forward<F>(predicate));
}

void clearFrames()
{
    std::lock_guard<std::mutex> lock(gPanelFrames.mutex);
    gPanelFrames.tx.clear();
}

struct FdGuard
{
    int fd;
    explicit FdGuard(int value) : fd(value) {}
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;
    ~FdGuard()
    {
        if (fd >= 0)
            (void)::close(fd);
    }
};

struct Sink final : hal::TriggerSink
{
    void padHit(base::PadIndex, int, std::int64_t) noexcept override {}
    void padRelease(base::PadIndex, std::int64_t) noexcept override {}
};

pio::PanelLinkOptions panelOptions(pio::IoctlFn ioctl, int fd)
{
    pio::PanelLinkOptions options;
    options.ioctl = ioctl;
    options.adoptFd = fd;
    return options;
}

// ThreadMap has no valid(): its invariant is every role's priority in its class's range.
bool valid(const threads::ThreadMap& map)
{
    for (std::size_t i = 0; i < threads::kRoleCount; ++i)
    {
        const auto& spec = map[static_cast<threads::Role>(i)];
        if (spec.realtime ? (spec.priority < 1 || spec.priority > 98) : (spec.priority < -20 || spec.priority > 19))
            return false;
    }
    return true;
}
} // namespace

// ---------------------------------------------------------------------------------------------------------------
// Imx6Tuning::apply: affinity, realtime limit, thread_map, cpufreq, memory
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("cov5a tuning: apply widens the mask and reports both outcomes", "[cov5a][tuning]")
{
    Scratch s("tuning-widen");
    const hal::PlatformSettings base{{"realtime", "0"}, {"lock_memory", "0"}, {"irq_pinning", "0"}};
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        Imx6Tuning tuning(base, s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        CHECK(tuning.apply(map).text.find("cores: every online core") != std::string::npos);
    }
    {
        TuningOps ops;
        ops.widenAffinity = &widenFalse;
        Imx6Tuning tuning(base, s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        CHECK(tuning.apply(map).text.find("mask could not be widened") != std::string::npos);
    }
}

TEST_CASE("cov5a tuning: realtime off, zero and the 98 clamp", "[cov5a][tuning]")
{
    Scratch s("tuning-rt");
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.rtLimit = &rtLimit99;
        Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "0"}, {"lock_memory", "0"}, {"irq_pinning", "0"}},
                          s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        const auto report = tuning.apply(map);
        CHECK(report.text.find("real-time off (setting)") != std::string::npos);
        CHECK_FALSE(report.realtimeGranted);
        CHECK(report.realtimeLimit == 0);
    }
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.rtLimit = &rtLimit0;
        Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "1"}, {"lock_memory", "0"}, {"irq_pinning", "0"}},
                          s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        const auto report = tuning.apply(map);
        CHECK(report.realtimeLimit == 0);
        CHECK_FALSE(report.realtimeGranted);
        CHECK(report.text.find("no real-time rights") != std::string::npos);
    }
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.rtLimit = &rtLimit99;
        Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "1"}, {"lock_memory", "0"}, {"irq_pinning", "0"}},
                          s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        const auto report = tuning.apply(map);
        CHECK(report.realtimeLimit == 98);
        CHECK(report.realtimeGranted);
        CHECK(report.text.find("up to 98") != std::string::npos);
    }
}

TEST_CASE("cov5a tuning: thread_map overrides the map after the limit fit", "[cov5a][tuning]")
{
    Scratch s("tuning-map");
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.rtLimit = &rtLimit99;
    Imx6Tuning tuning(
        hal::PlatformSettings{
            {"realtime", "1"}, {"thread_map", "audio:1@50"}, {"lock_memory", "0"}, {"irq_pinning", "0"}},
        s.proc.string(), s.sys.string(), ops);
    auto map = threads::desktopThreadMap();
    const auto report = tuning.apply(map);
    CHECK(report.text.find("thread_map: applied") != std::string::npos);
    CHECK(map[threads::Role::Audio].cores == 2u); // bit 1 = core 1
    CHECK(map[threads::Role::Audio].priority == 50);
    CHECK(map[threads::Role::Audio].realtime);
}

TEST_CASE("cov5a tuning: cpufreq missing, performance and ondemand with restore", "[cov5a][tuning]")
{
    Scratch s("tuning-cpufreq");
    const auto cpu0 = s.sys / "devices" / "system" / "cpu" / "cpu0" / "cpufreq" / "scaling_governor";
    const hal::PlatformSettings base{{"realtime", "0"}, {"lock_memory", "0"}, {"irq_pinning", "0"}};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    {
        Imx6Tuning tuning(base, s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        CHECK(tuning.apply(map).text.find("cpufreq governor") == std::string::npos); // no governor file
    }
    writeFile(cpu0, "performance\n");
    {
        Imx6Tuning tuning(base, s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        const auto report = tuning.apply(map);
        CHECK(report.text.find("cpufreq governor: performance") != std::string::npos);
        tuning.restore();
        CHECK(readFile(cpu0) == "performance");
    }
    for (int cpu = 0; cpu < 4; ++cpu)
        writeFile(s.sys / "devices" / "system" / "cpu" / ("cpu" + std::to_string(cpu)) / "cpufreq" / "scaling_governor",
                  "ondemand\n");
    {
        Imx6Tuning tuning(base, s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        const auto report = tuning.apply(map);
        CHECK(report.text.find("cpufreq governor: performance (was ondemand)") != std::string::npos);
        CHECK(readFile(cpu0) == "performance");
        tuning.restore();
        for (int cpu = 0; cpu < 4; ++cpu)
            CHECK(readFile(s.sys / "devices" / "system" / "cpu" / ("cpu" + std::to_string(cpu)) / "cpufreq" /
                           "scaling_governor") == "ondemand");
    }
}

TEST_CASE("cov5a tuning: a refused cpufreq switch is reported", "[cov5a][tuning]")
{
    if (::geteuid() == 0)
        SKIP("root bypasses the governor file's permission bits");
    Scratch s("tuning-cpufreq-refused");
    const auto cpu0 = s.sys / "devices" / "system" / "cpu" / "cpu0" / "cpufreq" / "scaling_governor";
    writeFile(cpu0, "powersave\n");
    std::error_code ec;
    fs::permissions(cpu0, fs::perms::owner_read, ec);
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "0"}, {"lock_memory", "0"}, {"irq_pinning", "0"}},
                      s.proc.string(), s.sys.string(), ops);
    auto map = threads::desktopThreadMap();
    const auto report = tuning.apply(map);
    CHECK(report.text.find("powersave (switch to performance refused)") != std::string::npos);
    fs::permissions(cpu0, fs::perms::owner_all, ec);
}

TEST_CASE("cov5a tuning: interrupt placement, core 0 pinning and the refused list", "[cov5a][tuning]")
{
    Scratch s("tuning-irq");
    writeFile(s.proc / "interrupts", " 16:  1 2 GIC 16 timer\n 40:  1 2 GIC 40 sdma\n"
                                     " 59:  1 2 GIC 59 UART2\n 80:  1 2 GIC 80 foo\n");
    for (const int irq : {40, 59, 80})
        writeFile(s.proc / "irq" / std::to_string(irq) / "smp_affinity", "0\n");
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "0"}, {"irq_pinning", "1"}, {"lock_memory", "0"}},
                      s.proc.string(), s.sys.string(), ops);
    auto map = threads::desktopThreadMap();
    const auto report = tuning.apply(map);
    CHECK(tuning.refusedIrqs().empty());
    CHECK(report.text.find("2 placed beside their threads") != std::string::npos);
    CHECK(report.text.find("1 pinned to core 0") != std::string::npos);
    CHECK(readFile(s.proc / "irq" / "40" / "smp_affinity") == "2");
    CHECK(readFile(s.proc / "irq" / "59" / "smp_affinity") == "4");
    CHECK(readFile(s.proc / "irq" / "80" / "smp_affinity") == "1");

    Scratch refused("tuning-irq-refused");
    writeFile(refused.proc / "interrupts", " 59:  1 2 GIC 59 UART2\n 72:  1 2 GIC 72 spi_imx0\n"
                                           " 80:  1 2 GIC 80 foo\n");
    for (const int irq : {59, 72, 80})
        fs::create_directories(refused.proc / "irq" / std::to_string(irq) / "smp_affinity"); // writes fail
    Imx6Tuning refusedTuning(hal::PlatformSettings{{"realtime", "0"}, {"irq_pinning", "1"}, {"lock_memory", "0"}},
                             refused.proc.string(), refused.sys.string(), ops);
    auto refusedMap = threads::desktopThreadMap();
    const auto refusedReport = refusedTuning.apply(refusedMap);
    REQUIRE(refusedTuning.refusedIrqs().size() == 2u);
    CHECK(refusedTuning.refusedIrqs()[0] == 59);
    CHECK(refusedTuning.refusedIrqs()[1] == 72);
    CHECK(refusedReport.text.find("2 refused (irqs: 59,72)") != std::string::npos);
}

TEST_CASE("cov5a tuning: a duplicate IRQ is saved once and an empty prev restores 1", "[cov5a][tuning]")
{
    Scratch s("tuning-irq-dedup");
    writeFile(s.proc / "interrupts", " 68:  1 2 GIC 68 spi_imx0\n 68:  1 2 GIC 68 spi_imx0\n");
    writeFile(s.proc / "irq" / "68" / "smp_affinity", "2\n");
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "0"}, {"irq_pinning", "1"}, {"lock_memory", "0"}},
                      s.proc.string(), s.sys.string(), ops);
    auto map = threads::desktopThreadMap();
    (void)tuning.apply(map);
    tuning.restore();
    CHECK(readFile(s.proc / "irq" / "68" / "smp_affinity") == "2"); // the first previous value, not the mask

    Scratch empty("tuning-irq-empty");
    writeFile(empty.proc / "interrupts", " 68:  1 2 GIC 68 spi_imx0\n");
    writeFile(empty.proc / "irq" / "68" / "smp_affinity", "");
    Imx6Tuning emptyTuning(hal::PlatformSettings{{"realtime", "0"}, {"irq_pinning", "1"}, {"lock_memory", "0"}},
                           empty.proc.string(), empty.sys.string(), ops);
    auto emptyMap = threads::desktopThreadMap();
    (void)emptyTuning.apply(emptyMap);
    emptyTuning.restore();
    CHECK(readFile(empty.proc / "irq" / "68" / "smp_affinity") == "1");
}

TEST_CASE("cov5a tuning: lock_memory true, false and the setting off", "[cov5a][tuning]")
{
    Scratch s("tuning-lock");
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.lockCurrentMemory = &lockTrue;
        Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "0"}, {"lock_memory", "1"}, {"irq_pinning", "0"}},
                          s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        CHECK(tuning.apply(map).text.find("memory locked") != std::string::npos);
    }
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.lockCurrentMemory = &lockFalse;
        Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "0"}, {"lock_memory", "1"}, {"irq_pinning", "0"}},
                          s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        CHECK(tuning.apply(map).text.find("memory lock refused") != std::string::npos);
    }
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "0"}, {"lock_memory", "0"}, {"irq_pinning", "0"}},
                          s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        CHECK(tuning.apply(map).text.find("memory lock") == std::string::npos);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Imx6Tuning: the RT watchdog's apply-side start/stop and sched_rt_runtime_us
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("cov5a tuning: the watchdog starts on apply and stops on restore", "[cov5a][tuning]")
{
    Scratch s("tuning-watchdog-start");
    std::atomic<int> affinities{0};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.rtLimit = &rtLimit99;
    ops.clkTck = &clkTck100;
    ops.monotonicNs = &monoZero;
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_OTHER; };
    ops.schedSetAffinity = [&affinities](pid_t, std::size_t, const cpu_set_t*) noexcept
    {
        affinities.fetch_add(1);
        return 0;
    };
    Imx6Tuning tuning(
        hal::PlatformSettings{
            {"realtime", "1"}, {"rt_watchdog", "1"}, {"rt_unlimited", "0"}, {"lock_memory", "0"}, {"irq_pinning", "0"}},
        s.proc.string(), s.sys.string(), ops);
    auto map = threads::desktopThreadMap();
    CHECK(tuning.apply(map).realtimeGranted);
    REQUIRE(waitFor([&] { return affinities.load() > 0; })); // the watchdog thread pinned itself
    tuning.restore();
    const int settled = affinities.load();
    tuning.restore(); // idempotent: nothing restarts or pins again
    CHECK(affinities.load() == settled);
}

TEST_CASE("cov5a tuning: sched_rt_runtime_us at -1, blocked, switched, restored", "[cov5a][tuning]")
{
    Scratch s("tuning-rt-runtime");
    const auto runtime = s.proc / "sys" / "kernel" / "sched_rt_runtime_us";
    writeFile(runtime, "-1\n");
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.rtLimit = &rtLimit99;
        ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_OTHER; };
        ops.schedSetAffinity = [](pid_t, std::size_t, const cpu_set_t*) noexcept { return 0; };
        Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "1"},
                                                {"rt_watchdog", "1"},
                                                {"rt_unlimited", "1"},
                                                {"lock_memory", "0"},
                                                {"irq_pinning", "0"}},
                          s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        const auto report = tuning.apply(map);
        CHECK(report.text.find("sched_rt_runtime_us: -1") != std::string::npos);
        CHECK(report.text.find("(was") == std::string::npos);
        CHECK(readFile(runtime) == "-1");
    }
    writeFile(runtime, "950000\n");
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.rtLimit = &rtLimit99;
        Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "1"},
                                                {"rt_watchdog", "0"},
                                                {"rt_unlimited", "1"},
                                                {"lock_memory", "0"},
                                                {"irq_pinning", "0"}},
                          s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        const auto report = tuning.apply(map);
        CHECK(report.text.find("requires realtime + rt_watchdog") != std::string::npos);
        CHECK(readFile(runtime) == "950000");
    }
    {
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.rtLimit = &rtLimit99;
        ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_OTHER; };
        ops.schedSetAffinity = [](pid_t, std::size_t, const cpu_set_t*) noexcept { return 0; };
        Imx6Tuning tuning(hal::PlatformSettings{{"realtime", "1"},
                                                {"rt_watchdog", "1"},
                                                {"rt_unlimited", "1"},
                                                {"lock_memory", "0"},
                                                {"irq_pinning", "0"}},
                          s.proc.string(), s.sys.string(), ops);
        auto map = threads::desktopThreadMap();
        const auto report = tuning.apply(map);
        CHECK(report.text.find("sched_rt_runtime_us: -1 (was 950000)") != std::string::npos);
        CHECK(readFile(runtime) == "-1");
        tuning.restore();
        CHECK(readFile(runtime) == "950000");
        writeFile(runtime, "777777\n"); // mutate the saved file
        tuning.restore();               // the saved value is gone: the mutation must survive
        CHECK(readFile(runtime) == "777777");
    }
}

TEST_CASE("cov5a tuning: an unwritable sched_rt_runtime_us is refused", "[cov5a][tuning]")
{
    if (::geteuid() == 0)
        SKIP("root bypasses sched_rt_runtime_us's permission bits");
    Scratch s("tuning-rt-unwritable");
    const auto runtime = s.proc / "sys" / "kernel" / "sched_rt_runtime_us";
    writeFile(runtime, "950000\n");
    std::error_code ec;
    fs::permissions(runtime, fs::perms::owner_read, ec);
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.rtLimit = &rtLimit99;
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_OTHER; };
    ops.schedSetAffinity = [](pid_t, std::size_t, const cpu_set_t*) noexcept { return 0; };
    Imx6Tuning tuning(
        hal::PlatformSettings{
            {"realtime", "1"}, {"rt_watchdog", "1"}, {"rt_unlimited", "1"}, {"lock_memory", "0"}, {"irq_pinning", "0"}},
        s.proc.string(), s.sys.string(), ops);
    auto map = threads::desktopThreadMap();
    const auto report = tuning.apply(map);
    CHECK(report.text.find("unlimited refused") != std::string::npos);
    CHECK(readFile(runtime) == "950000");
    fs::permissions(runtime, fs::perms::owner_all, ec);
}

TEST_CASE("cov5a tuning: empty TuningOps keeps the defaults; the 2-arg ctor has a map without apply", "[cov5a][tuning]")
{
    Scratch s("tuning-defaults");
    const hal::PlatformSettings settings{{"realtime", "0"}, {"lock_memory", "0"}, {"irq_pinning", "0"}};
    Imx6Tuning tuning(settings, s.proc.string(), s.sys.string(), TuningOps{});
    auto map = threads::desktopThreadMap();
    CHECK(tuning.apply(map).text.find("cores:") != std::string::npos);
    Imx6Tuning direct(settings, TuningOps{});
    const auto directMap = direct.threadMap();
    CHECK(valid(directMap)); // usable before any apply()
    CHECK(directMap.describe().find("audio:1@80") != std::string::npos);
    CHECK(directMap[threads::Role::Audio].cores == 2u);
    CHECK(directMap[threads::Role::Dsp].cores == 8u);
}

// ---------------------------------------------------------------------------------------------------------------
// Imx6Tuning::pinInputDriverThreads
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("cov5a tuning: pinInputDriverThreads filters and pins the SPI input threads", "[cov5a][tuning]")
{
    Scratch s("tuning-pin");
    {
        Imx6Tuning tuning(hal::PlatformSettings{}, (s.root() / "missing").string(), s.sys.string(), TuningOps{});
        CHECK(tuning.pinInputDriverThreads(1) == 0);
    }
    writeFile(s.proc / "123" / "stat", driverStat("subucom", 50, 1));
    writeFile(s.proc / "124" / "stat", driverStat("cdc_spi", 60, 2));
    writeFile(s.proc / "125" / "stat", driverStat("unrelated", 50, 1));
    writeFile(s.proc / "126" / "stat", driverStat("subucom", 50, 0)); // not FIFO/RR
    writeFile(s.proc / "abc" / "stat", driverStat("subucom", 50, 1)); // not a pid
    writeFile(s.proc / "0" / "stat", driverStat("subucom", 50, 1));   // pid 0 is skipped
    {
        Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), TuningOps{});
        CHECK(tuning.pinInputDriverThreads(0) == 0); // no cores
    }
    TuningOps ops;
    ops.schedSetAffinity = &recordAffinity;
    Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
    gAffinity.clear();
    CHECK(tuning.pinInputDriverThreads(0b101) == 2);
    REQUIRE(gAffinity.size() == 2u);
    for (const auto& record : gAffinity)
    {
        CHECK(CPU_ISSET(0, &record.set));
        CHECK_FALSE(CPU_ISSET(1, &record.set));
        CHECK(CPU_ISSET(2, &record.set));
    }
    std::sort(gAffinity.begin(), gAffinity.end(), [](const auto& a, const auto& b) { return a.pid < b.pid; });
    CHECK(gAffinity[0].pid == 123);
    CHECK(gAffinity[1].pid == 124);
    TuningOps failing;
    failing.schedSetAffinity = &failAffinity;
    Imx6Tuning failingTuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), failing);
    CHECK(failingTuning.pinInputDriverThreads(1) == 0);
}

// ---------------------------------------------------------------------------------------------------------------
// Imx6Tuning::checkRtWatchdog
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("cov5a tuning: the watchdog warns first and demotes on the unchanged second pass", "[cov5a][tuning]")
{
    Scratch s("watchdog-demote");
    std::atomic<int> demotes{0};
    int demotePolicy = -1;
    int demotePriority = -1;
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.clkTck = &clkTck100;
    ops.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL, 3'000'000'000LL});
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
    ops.schedSetScheduler = [&](pid_t, int policy, const struct sched_param* param) noexcept
    {
        demotes.fetch_add(1);
        demotePolicy = policy;
        demotePriority = param->sched_priority;
        return 0;
    };
    Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
    writeTask(s.proc, 10, "worker", 1000, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog(); // baseline
    CHECK(demotes.load() == 0);
    writeTask(s.proc, 10, "worker", 1100, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog(); // high CPU, counter recorded, no demotion yet
    CHECK(demotes.load() == 0);
    writeTask(s.proc, 10, "worker", 1200, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog(); // unchanged counter: demote
    CHECK(demotes.load() == 1);
    CHECK(demotePolicy == SCHED_OTHER);
    CHECK(demotePriority == 0);
}

TEST_CASE("cov5a tuning: the watchdog uses 100 Hz when clkTck is unusable", "[cov5a][tuning]")
{
    Scratch s("watchdog-clk");
    std::atomic<int> demotes{0};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.clkTck = &clkTck0; // fallback 100
    ops.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL, 3'000'000'000LL});
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
    ops.schedSetScheduler = [&demotes](pid_t, int, const struct sched_param*) noexcept
    {
        demotes.fetch_add(1);
        return 0;
    };
    Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
    writeTask(s.proc, 10, "worker", 1000, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog();
    writeTask(s.proc, 10, "worker", 1080, "nr_voluntary_switches: 5\n"); // 80 ticks = 80% at 100 Hz
    tuning.checkRtWatchdog();
    writeTask(s.proc, 10, "worker", 1160, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog();
    CHECK(demotes.load() == 1);
}

TEST_CASE("cov5a tuning: the watchdog filters non-RT threads and malformed stats", "[cov5a][tuning]")
{
    Scratch s("watchdog-filter");
    std::atomic<int> demotes{0};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.clkTck = &clkTck100;
    ops.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL, 3'000'000'000LL});
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_OTHER; }; // filtered out
    ops.schedSetScheduler = [&demotes](pid_t, int, const struct sched_param*) noexcept
    {
        demotes.fetch_add(1);
        return 0;
    };
    Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
    for (int i = 0; i < 3; ++i)
    {
        writeTask(s.proc, 10, "worker", static_cast<std::uint64_t>(1000 + i * 100), "nr_voluntary_switches: 5\n");
        tuning.checkRtWatchdog();
    }
    CHECK(demotes.load() == 0);

    TuningOps malformedOps = ops;
    malformedOps.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
    malformedOps.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL, 3'000'000'000LL});
    Imx6Tuning malformed(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), malformedOps);
    writeFile(taskDir(s.proc, 10) / "stat", "not a task stat\n");
    for (int i = 0; i < 3; ++i)
        malformed.checkRtWatchdog();
    CHECK(demotes.load() == 0);
}

TEST_CASE("cov5a tuning: a comm with spaces and parentheses still parses", "[cov5a][tuning]")
{
    Scratch s("watchdog-comm");
    std::atomic<int> demotes{0};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.clkTck = &clkTck100;
    ops.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL, 3'000'000'000LL});
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
    ops.schedSetScheduler = [&demotes](pid_t, int, const struct sched_param*) noexcept
    {
        demotes.fetch_add(1);
        return 0;
    };
    Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
    writeTask(s.proc, 10, "my (weird) thread", 1000, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog();
    writeTask(s.proc, 10, "my (weird) thread", 1100, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog();
    writeTask(s.proc, 10, "my (weird) thread", 1200, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog();
    CHECK(demotes.load() == 1);
}

TEST_CASE("cov5a tuning: a window shorter than 500 ms never computes CPU use", "[cov5a][tuning]")
{
    Scratch s("watchdog-short");
    std::atomic<int> demotes{0};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.clkTck = &clkTck100;
    ops.monotonicNs = sequence({1'000'000'000LL, 1'100'000'000LL, 1'200'000'000LL});
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
    ops.schedSetScheduler = [&demotes](pid_t, int, const struct sched_param*) noexcept
    {
        demotes.fetch_add(1);
        return 0;
    };
    Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
    writeTask(s.proc, 10, "worker", 1000, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog();
    writeTask(s.proc, 10, "worker", 1100, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog();
    writeTask(s.proc, 10, "worker", 1200, "nr_voluntary_switches: 5\n");
    tuning.checkRtWatchdog();
    CHECK(demotes.load() == 0);
}

TEST_CASE("cov5a tuning: a status fallback counter that advances spares the thread", "[cov5a][tuning]")
{
    Scratch s("watchdog-status");
    std::atomic<int> demotes{0};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.clkTck = &clkTck100;
    ops.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL, 3'000'000'000LL, 4'000'000'000LL});
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
    ops.schedSetScheduler = [&demotes](pid_t, int, const struct sched_param*) noexcept
    {
        demotes.fetch_add(1);
        return 0;
    };
    Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
    writeTask(s.proc, 10, "worker", 1000, "other: 1\n", "voluntary_ctxt_switches: 5\n");
    tuning.checkRtWatchdog();
    writeTask(s.proc, 10, "worker", 1100, "other: 1\n", "voluntary_ctxt_switches: 5\n");
    tuning.checkRtWatchdog(); // records 5 through the status fallback
    writeTask(s.proc, 10, "worker", 1200, "other: 1\n", "voluntary_ctxt_switches: 6\n");
    tuning.checkRtWatchdog(); // advanced: no demote
    CHECK(demotes.load() == 0);
    writeTask(s.proc, 10, "worker", 1300, "other: 1\n", "voluntary_ctxt_switches: 6\n");
    tuning.checkRtWatchdog(); // unchanged again: demote
    CHECK(demotes.load() == 1);
}

TEST_CASE("cov5a tuning: backward ticks and a refused sched_set never demote", "[cov5a][tuning]")
{
    Scratch s("watchdog-edge");
    {
        std::atomic<int> demotes{0};
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.clkTck = &clkTck100;
        ops.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL});
        ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
        ops.schedSetScheduler = [&demotes](pid_t, int, const struct sched_param*) noexcept
        {
            demotes.fetch_add(1);
            return 0;
        };
        Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
        writeTask(s.proc, 10, "worker", 1000, "nr_voluntary_switches: 5\n");
        tuning.checkRtWatchdog();
        writeTask(s.proc, 10, "worker", 500, "nr_voluntary_switches: 5\n"); // ticks went backward
        tuning.checkRtWatchdog();
        CHECK(demotes.load() == 0);
    }
    {
        std::atomic<int> attempts{0};
        std::atomic<int> demotes{0};
        TuningOps ops;
        ops.widenAffinity = &widenTrue;
        ops.clkTck = &clkTck100;
        ops.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL, 3'000'000'000LL});
        ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
        ops.schedSetScheduler = [&attempts, &demotes](pid_t, int, const struct sched_param*) noexcept
        {
            attempts.fetch_add(1);
            ++demotes; // only a successful demotion would count
            demotes.fetch_sub(1);
            return -1;
        };
        Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
        writeTask(s.proc, 10, "worker", 1000, "nr_voluntary_switches: 5\n");
        tuning.checkRtWatchdog();
        writeTask(s.proc, 10, "worker", 1100, "nr_voluntary_switches: 5\n");
        tuning.checkRtWatchdog();
        writeTask(s.proc, 10, "worker", 1200, "nr_voluntary_switches: 5\n");
        tuning.checkRtWatchdog();
        CHECK(attempts.load() == 1);
        CHECK(demotes.load() == 0);
    }
}

TEST_CASE("cov5a tuning: parseSwitchCounter matches the exact key line", "[cov5a][tuning]")
{
    Scratch s("watchdog-exact");
    std::atomic<int> demotes{0};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.clkTck = &clkTck100;
    ops.monotonicNs = sequence({1'000'000'000LL, 2'000'000'000LL, 3'000'000'000LL});
    ops.schedGetScheduler = [](pid_t) noexcept { return SCHED_FIFO; };
    ops.schedSetScheduler = [&demotes](pid_t, int, const struct sched_param*) noexcept
    {
        demotes.fetch_add(1);
        return 0;
    };
    Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
    for (int pass = 0; pass < 3; ++pass)
    {
        const char* const status = pass == 2 ? "voluntary_ctxt_switches_extra: 100\nvoluntary_ctxt_switches: 5\n"
                                             : "voluntary_ctxt_switches_extra: 99\nvoluntary_ctxt_switches: 5\n";
        writeTask(s.proc, 10, "worker", 1000 + static_cast<std::uint64_t>(pass) * 100, {}, status);
        tuning.checkRtWatchdog();
    }
    // The decoy advances; the exact key line does not. A prefix-only matcher would read 100 and spare the thread.
    CHECK(demotes.load() == 1);
}

TEST_CASE("cov5a tuning: parseSwitchCounter validates the counter line", "[cov5a][tuning]")
{
    Scratch s("watchdog-garbage");
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "") == 0);                                 // empty
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "nr_voluntary_switches 5\n") == 0);        // no colon
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "nr_voluntary_switch: 5\n") == 0);         // prefix mismatch
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "other nr_voluntary_switches: 5\n") == 0); // prefix mismatch
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "nr_voluntary_switches: 999999999999999999999\n") == 0); // overflow
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "nr_voluntary_switches: nope\n") == 0);                  // non-numeric
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "\t nr_voluntary_switches \t:\t 5 \t\n") == 1);          // spaces/tabs
    // [BUG-DESCUBIERTO] src/platform/imx6/system/Imx6Tuning.cpp lines 133 to 135: parseSwitchCounter accepts
    // "nr_voluntary_switches: 12garbage" as 12 because from_chars' end pointer is not checked. Not asserted as
    // desired behavior: the parser checks (ec != std::errc{} || ptr == rest.data()) but not ptr == end.
}

TEST_CASE("cov5a tuning: four threads run checkRtWatchdog without corrupting the samples", "[cov5a][tuning]")
{
    Scratch s("watchdog-stress");
    std::atomic<std::int64_t> clockNs{1'000'000'000LL};
    std::atomic<std::uint64_t> ticks{1000};
    std::atomic<int> demotes{0};
    std::atomic<int> wrongPolicy{0};
    std::atomic<int> wrongPriority{0};
    TuningOps ops;
    ops.widenAffinity = &widenTrue;
    ops.clkTck = &clkTck100;
    ops.monotonicNs = [&clockNs]() noexcept { return clockNs.fetch_add(1'000'000'000LL); };
    ops.schedGetScheduler = [&ticks, proc = s.proc](pid_t) noexcept
    {
        const std::uint64_t next = ticks.fetch_add(100u) + 100u;
        std::ofstream out(taskDir(proc, 10) / "stat", std::ios::trunc);
        out << taskStat("worker", next);
        return SCHED_FIFO;
    };
    ops.schedSetScheduler = [&](pid_t, int policy, const struct sched_param* param) noexcept
    {
        if (policy != SCHED_OTHER)
            wrongPolicy.fetch_add(1);
        if (param == nullptr || param->sched_priority != 0)
            wrongPriority.fetch_add(1);
        demotes.fetch_add(1);
        return 0;
    };
    writeTask(s.proc, 10, "worker", 1000, "nr_voluntary_switches: 5\n");
    Imx6Tuning tuning(hal::PlatformSettings{}, s.proc.string(), s.sys.string(), ops);
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i)
        workers.emplace_back([&tuning] { tuning.checkRtWatchdog(); });
    for (auto& worker : workers)
        worker.join();
    // Four serialized scans, each 1 s apart with 100 more ticks: baseline, first counter record, then
    // two unchanged-counter demotions.
    CHECK(clockNs.load() == 5'000'000'000LL);
    CHECK(demotes.load() == 2);
    CHECK(wrongPolicy.load() == 0);
    CHECK(wrongPriority.load() == 0);
}

// ---------------------------------------------------------------------------------------------------------------
// Imx6Power
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("cov5a power: null outputs do not touch the panel", "[cov5a][power]")
{
    int fds[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
    FdGuard peer(fds[1]);
    const auto map = threads::desktopThreadMap();
    pio::PanelLink link(map, panelOptions(&panelIoctl, fds[0]));
    Sink sink;
    REQUIRE(link.start(&sink));
    clearFrames();
    Imx6Power power(nullptr, nullptr);
    power.muteOutputs(true);
    power.muteOutputs(false);
    power.setScreenDimmed(true);
    power.setScreenDimmed(false);
    // The null-panel power object can only be observed through the link it does not own: first make
    // sure the link is actually sending, then assert no flag was ever set on any frame.
    REQUIRE(waitFor([] { return anyFrame([](const auto& f) { return f[pio::kTxMarkerOffset] == pio::kTxMarker; }); }));
    CHECK_FALSE(anyFrame([](const auto& f) { return (f[pio::kTxHardMuteOffset] & 1u) != 0u; }));
    CHECK_FALSE(anyFrame([](const auto& f) { return (f[pio::kTxStandbyOffset] & 1u) != 0u; }));
    link.stop();
}

TEST_CASE("cov5a power: a null or stopped panel drains audio and then fails", "[cov5a][power]")
{
    Scratch s("power-null");
    ScopedEnv boot("BOOTMENU_STICK");
    const std::string scratch = s.root().string() + "///";
    REQUIRE(::setenv("BOOTMENU_STICK", scratch.c_str(), 1) == 0);
    {
        int drains = 0;
        Imx6Power power(nullptr, nullptr);
        power.setAudioDrain([&drains] { ++drains; });
        const auto result = power.enterStandbyStandalone(scratch);
        CHECK_FALSE(result.ok());
        CHECK(drains == 1);
    }
    {
        int drains = 0;
        const auto map = threads::desktopThreadMap();
        pio::PanelLink link(map, pio::PanelLinkOptions{}); // constructed, never started
        Imx6Power power(&link, nullptr);
        power.setAudioDrain([&drains] { ++drains; });
        const auto result = power.enterStandbyStandalone("", 0);
        CHECK_FALSE(result.ok());
        CHECK(drains == 1);
    }
}

TEST_CASE("cov5a power: a live link carries HardMute, Standby and the 0xAA marker", "[cov5a][power]")
{
    int fds[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
    FdGuard peer(fds[1]);
    const auto map = threads::desktopThreadMap();
    pio::PanelLink link(map, panelOptions(&panelIoctl, fds[0]));
    Sink sink;
    REQUIRE(link.start(&sink));
    clearFrames();
    int drains = 0;
    Imx6Power power(&link, nullptr);
    power.setAudioDrain([&drains] { ++drains; });
    power.muteOutputs(true);
    REQUIRE(waitFor([] { return anyFrame([](const auto& f) { return (f[pio::kTxHardMuteOffset] & 1u) != 0u; }); }));
    Scratch s("power-live");
    const auto result = power.enterStandbyStandalone(s.root().string() + "///", 0);
    CHECK(result.ok());
    CHECK(drains == 1);
    CHECK(waitFor([] { return anyFrame([](const auto& f) { return (f[pio::kTxStandbyOffset] & 1u) != 0u; }); }));
    CHECK(anyFrame([](const auto& f)
                   { return (f[pio::kTxHardMuteOffset] & 1u) != 0u && f[pio::kTxMarkerOffset] == pio::kTxMarker; }));
    CHECK(anyFrame([](const auto& f)
                   { return (f[pio::kTxStandbyOffset] & 1u) != 0u && f[pio::kTxMarkerOffset] == pio::kTxMarker; }));
    link.stop();
}

TEST_CASE("cov5a power: negative resend cycles clamp and one cycle resends", "[cov5a][power]")
{
    Scratch s("power-cycles");
    const std::string scratch = s.root().string() + "///";
    ScopedEnv boot("BOOTMENU_STICK");
    REQUIRE(::setenv("BOOTMENU_STICK", scratch.c_str(), 1) == 0);
    int fds[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
    FdGuard peer(fds[1]);
    const auto map = threads::desktopThreadMap();
    pio::PanelLink link(map, panelOptions(&panelIoctl, fds[0]));
    Sink sink;
    REQUIRE(link.start(&sink));
    Imx6Power power(&link, nullptr);
    const auto startNegative = std::chrono::steady_clock::now();
    CHECK(power.enterStandbyStandalone(scratch, -1).ok());
    const auto negativeMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startNegative).count();
    CHECK(negativeMs < 200); // clamped to 0: only the Trap C hold, no resend
    const auto startOne = std::chrono::steady_clock::now();
    CHECK(power.enterStandbyStandalone("", 1).ok()); // the environment fallback normalizes the trailing slashes
    const auto oneMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startOne).count();
    CHECK(oneMs >= 240); // 20 ms hold + one 250 ms resend
    link.stop();
}

TEST_CASE("cov5a regression: parseSwitchCounter trailing garbage and removableVolumes slash dedupe",
          "[cov5a][tuning][storage][regression]")
{
    // (a) parseSwitchCounter rejects a numeric token followed by garbage, but accepts
    //     trailing ASCII whitespace (space/tab/CR) and a plain newline-terminated value.
    Scratch s("watchdog-trailing-garbage");
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "nr_voluntary_switches: 12garbage\n") == 0);
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "nr_voluntary_switches: 12 \t\r\n") == 1);
    CHECK(watchdogDemotionsFor(s.proc, s.sys, "nr_voluntary_switches: 12\n") == 1);

    // (b) removableVolumes collapses mount points that differ only by trailing slashes
    //     (keeping the latest mount's metadata) while preserving distinct siblings.
    namespace lnx = platform::shared::linux_sys;
    std::vector<lnx::MountEntry> mounts;
    {
        lnx::MountEntry e;
        e.mountPoint = "/media/usb";
        e.options = "ro,nodev";
        e.fileSystem = "vfat";
        e.source = "block:sda1";
        mounts.push_back(e);
    }
    {
        lnx::MountEntry e;
        e.mountPoint = "/media/usb/";
        e.options = "rw,nodev";
        e.fileSystem = "vfat";
        e.source = "block:sda2";
        mounts.push_back(e);
    }
    {
        lnx::MountEntry e;
        e.mountPoint = "/media/usb///";
        e.options = "rw,nosuid";
        e.fileSystem = "vfat";
        e.source = "block:sda3";
        mounts.push_back(e);
    }
    {
        lnx::MountEntry e;
        e.mountPoint = "/media/usb2";
        e.options = "rw";
        e.fileSystem = "ext4";
        e.source = "block:sdb1";
        mounts.push_back(e);
    }

    const auto volumes = lnx::removableVolumes(mounts);
    REQUIRE(volumes.size() == 2);
    // Latest metadata for the /media/usb* (slash-variant) group wins.
    CHECK(volumes[0].mountPoint == "/media/usb///");
    CHECK(volumes[0].id == "media:/media/usb///");
    CHECK(volumes[0].label == "usb");
    CHECK(volumes[0].fileSystem == "vfat");
    CHECK(volumes[0].removable);
    CHECK_FALSE(volumes[0].readOnly); // "rw,nosuid" from the latest entry
    // Distinct sibling preserved.
    CHECK(volumes[1].mountPoint == "/media/usb2");
    CHECK(volumes[1].id == "media:/media/usb2");
    CHECK(volumes[1].fileSystem == "ext4");
    CHECK(volumes[1].removable);
    CHECK_FALSE(volumes[1].readOnly);
}
