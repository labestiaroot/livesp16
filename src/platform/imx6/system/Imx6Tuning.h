// The unit's system tuning (plan §7.1): the unit's core map (audio alone on core 1, DSP alone on core 3, control and
// stream/recorder threads on core 2, UI and render on core 0), the core mask widened (the boot scripts start us on
// core 0), cpufreq guarded at performance, movable GIC SPI interrupts placed beside their threads or pinned to core 0
// (io/IrqPlan.h), the panel's and the strip's transfer kthreads moved to the control core once they exist, memory
// locked, RT watchdog started and sched_rt_runtime_us audited (opt-in unlimited gated by realtime + rt_watchdog).
// restore() restores sched_rt_runtime_us, cpufreq governor and every moved interrupt's previous smp_affinity.
//
// Settings: realtime=off, thread_map=…, irq_pinning=0 (leave the interrupts alone), lock_memory=0, rt_watchdog=0,
// rt_unlimited=1 (opt-in sched_rt_runtime_us=-1, requires realtime + rt_watchdog).
#pragma once

#include "hal/Platform.h"

#include <sched.h>
#include <sys/types.h>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace platform::imx6
{
struct TuningOps
{
    static bool defaultWidenAffinity() noexcept;
    static int defaultRtLimit() noexcept;
    static bool defaultLockCurrentMemory() noexcept;
    static int defaultSchedGetScheduler(pid_t tid) noexcept;
    static int defaultSchedSetScheduler(pid_t tid, int policy, const struct sched_param* sp) noexcept;
    static int defaultSchedSetAffinity(pid_t pid, std::size_t size, const cpu_set_t* set) noexcept;
    static std::int64_t defaultMonotonicNs() noexcept;
    static long defaultClkTck() noexcept;

    std::function<bool()> widenAffinity = &defaultWidenAffinity;
    std::function<int()> rtLimit = &defaultRtLimit;
    std::function<bool()> lockCurrentMemory = &defaultLockCurrentMemory;
    std::function<int(pid_t)> schedGetScheduler = &defaultSchedGetScheduler;
    std::function<int(pid_t, int, const struct sched_param*)> schedSetScheduler = &defaultSchedSetScheduler;
    std::function<int(pid_t, std::size_t, const cpu_set_t*)> schedSetAffinity = &defaultSchedSetAffinity;
    std::function<std::int64_t()> monotonicNs = &defaultMonotonicNs;
    std::function<long()> clkTck = &defaultClkTck;
};

class Imx6Tuning final : public hal::SystemTuning
{
public:
    explicit Imx6Tuning(const hal::PlatformSettings& settings, std::string procRoot = "/proc",
                        std::string sysRoot = "/sys", TuningOps ops = {});
    Imx6Tuning(const hal::PlatformSettings& settings, TuningOps ops)
        : Imx6Tuning(settings, "/proc", "/sys", std::move(ops))
    {
    }
    ~Imx6Tuning() override;
    base::threads::ThreadMap threadMap() const override { return base::threads::unitThreadMap(); }
    hal::TuningReport apply(base::threads::ThreadMap& map) override;
    void restore() noexcept override;

    // Moves the panel's and the strip's FIFO transfer kthreads onto `cores` (bit n = core n); how many moved.
    int pinInputDriverThreads(std::uint64_t cores) noexcept;
    // 1 Hz RT anti-spin watchdog pass: demotes FIFO/RR threads >= 80% CPU with 0 voluntary switches to SCHED_OTHER.
    void checkRtWatchdog() noexcept;
    const std::vector<int>& refusedIrqs() const noexcept { return refusedIrqs_; }

private:
    struct SavedIrq
    {
        int irq = -1;
        std::string prevAffinity;
    };

    struct WatchdogSample
    {
        std::uint64_t ticks = 0;
        std::uint64_t voluntarySwitches = 0;
        std::int64_t stampNs = 0;
        bool haveVoluntary = false;
    };

    void startWatchdog();
    void stopWatchdog() noexcept;

    hal::PlatformSettings settings_;
    std::string proc_;
    std::string sys_;
    TuningOps ops_;
    std::vector<SavedIrq> movedIrqs_;
    std::vector<int> refusedIrqs_;
    std::string savedGovernor_;
    std::vector<std::string> savedGovernorPaths_;
    std::string savedRtRuntimeUs_;
    std::unordered_map<int, WatchdogSample> watchdogSamples_;
    std::mutex watchdogMu_;
    std::condition_variable watchdogCv_;
    bool watchdogStop_ = false;
    std::thread watchdogThread_;
};
} // namespace platform::imx6
