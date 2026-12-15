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

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace platform::imx6
{
class Imx6Tuning final : public hal::SystemTuning
{
public:
    explicit Imx6Tuning(const hal::PlatformSettings& settings, std::string procRoot = "/proc",
                        std::string sysRoot = "/sys")
        : settings_(settings), proc_(std::move(procRoot)), sys_(std::move(sysRoot))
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
