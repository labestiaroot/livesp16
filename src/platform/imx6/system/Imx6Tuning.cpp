// The unit's system tuning (see Imx6Tuning.h).
#include "platform/imx6/system/Imx6Tuning.h"

#include "base/Log.h"
#include "base/os/Memory.h"
#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "platform/imx6/io/IrqPlan.h"
#include "platform/shared/Settings.h"

#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>

namespace platform::imx6
{
namespace
{
TuningOps withDefaults(TuningOps ops)
{
    if (! ops.widenAffinity)
        ops.widenAffinity = &TuningOps::defaultWidenAffinity;
    if (! ops.rtLimit)
        ops.rtLimit = &TuningOps::defaultRtLimit;
    if (! ops.lockCurrentMemory)
        ops.lockCurrentMemory = &TuningOps::defaultLockCurrentMemory;
    if (! ops.schedGetScheduler)
        ops.schedGetScheduler = &TuningOps::defaultSchedGetScheduler;
    if (! ops.schedSetScheduler)
        ops.schedSetScheduler = &TuningOps::defaultSchedSetScheduler;
    if (! ops.schedSetAffinity)
        ops.schedSetAffinity = &TuningOps::defaultSchedSetAffinity;
    if (! ops.monotonicNs)
        ops.monotonicNs = &TuningOps::defaultMonotonicNs;
    if (! ops.clkTck)
        ops.clkTck = &TuningOps::defaultClkTck;
    return ops;
}
std::string readText(const std::string& path)
{
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

bool writeText(const std::string& path, const std::string& text)
{
    std::ofstream out(path);
    out << text;
    out.flush();
    return static_cast<bool>(out);
}

std::string trimAscii(std::string s)
{
    const auto isWs = [](unsigned char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (! s.empty() && isWs(static_cast<unsigned char>(s.front())))
        s.erase(s.begin());
    while (! s.empty() && isWs(static_cast<unsigned char>(s.back())))
        s.pop_back();
    return s;
}

bool parseTaskStatTicks(std::string_view text, std::string& commOut, std::uint64_t& ticksOut) noexcept
{
    const std::size_t lp = text.find('(');
    const std::size_t rp = text.rfind(')');
    if (lp == std::string_view::npos || rp == std::string_view::npos || rp <= lp)
        return false;
    commOut.assign(text.substr(lp + 1, rp - lp - 1));
    std::size_t pos = rp + 1;
    // After ')': 0=state, 1=ppid .. 10=cmajflt, 11=utime, 12=stime
    std::uint64_t utime = 0, stime = 0;
    for (int field = 0; field <= 12; ++field)
    {
        while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t'))
            ++pos;
        if (pos >= text.size())
            return false;
        const std::size_t start = pos;
        while (pos < text.size() && text[pos] != ' ' && text[pos] != '\t' && text[pos] != '\n')
            ++pos;
        if (field == 11 || field == 12)
        {
            const std::string_view tok = text.substr(start, pos - start);
            std::uint64_t v = 0;
            const auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), v);
            if (ec != std::errc{} || ptr != tok.data() + tok.size())
                return false;
            if (field == 11)
                utime = v;
            else
                stime = v;
        }
    }
    ticksOut = utime + stime;
    return true;
}

bool parseSwitchCounter(std::string_view text, std::string_view key, std::uint64_t& out) noexcept
{
    std::size_t pos = 0;
    while (pos < text.size())
    {
        const std::size_t nl = text.find('\n', pos);
        std::string_view line = nl == std::string_view::npos ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = nl == std::string_view::npos ? text.size() : nl + 1;

        while (! line.empty() && (line.front() == ' ' || line.front() == '\t'))
            line.remove_prefix(1);
        if (! line.starts_with(key))
            continue;
        std::string_view rest = line.substr(key.size());
        while (! rest.empty() && (rest.front() == ' ' || rest.front() == '\t'))
            rest.remove_prefix(1);
        if (rest.empty() || rest.front() != ':')
            continue;
        rest.remove_prefix(1);
        while (! rest.empty() && (rest.front() == ' ' || rest.front() == '\t'))
            rest.remove_prefix(1);
        if (rest.empty())
            continue;
        std::uint64_t v = 0;
        const char* const end = rest.data() + rest.size();
        const auto [ptr, ec] = std::from_chars(rest.data(), end, v);
        if (ec != std::errc{} || ptr == rest.data() ||
            (ptr != end && *ptr != ' ' && *ptr != '\t' && *ptr != '\r' && *ptr != '\n'))
            continue;
        out = v;
        return true;
    }
    return false;
}
} // namespace

bool TuningOps::defaultWidenAffinity() noexcept
{
    return base::os::widenCurrentAffinity();
}

int TuningOps::defaultRtLimit() noexcept
{
    return base::os::realtimePriorityLimit();
}

bool TuningOps::defaultLockCurrentMemory() noexcept
{
    return base::os::lockCurrentMemory();
}

int TuningOps::defaultSchedGetScheduler(pid_t tid) noexcept
{
    return ::sched_getscheduler(tid);
}

int TuningOps::defaultSchedSetScheduler(pid_t tid, int policy, const struct sched_param* sp) noexcept
{
    return ::sched_setscheduler(tid, policy, sp);
}

int TuningOps::defaultSchedSetAffinity(pid_t pid, std::size_t size, const cpu_set_t* set) noexcept
{
    return ::sched_setaffinity(pid, size, set);
}

std::int64_t TuningOps::defaultMonotonicNs() noexcept
{
    return base::os::monotonicNs();
}

long TuningOps::defaultClkTck() noexcept
{
    return ::sysconf(_SC_CLK_TCK);
}

Imx6Tuning::Imx6Tuning(const hal::PlatformSettings& settings, std::string procRoot, std::string sysRoot, TuningOps ops)
    : settings_(settings), proc_(std::move(procRoot)), sys_(std::move(sysRoot)), ops_(withDefaults(std::move(ops)))
{
}

Imx6Tuning::~Imx6Tuning() { stopWatchdog(); }

hal::TuningReport Imx6Tuning::apply(base::threads::ThreadMap& map)
{
    hal::TuningReport r;
    r.text += ops_.widenAffinity() ? "cores: every online core\n" : "cores: the mask could not be widened\n";
    const bool wantRealtime = shared::settingBool(settings_, "realtime", true);
    const int limit = wantRealtime ? std::min(ops_.rtLimit(), 98) : 0;
    map.fitToLimit(limit);
    r.realtimeGranted = limit > 0;
    r.realtimeLimit = limit;
    r.text += wantRealtime ? (limit > 0 ? "real-time priorities up to " + std::to_string(limit) + "\n"
                                        : "no real-time rights: every thread runs normal\n")
                           : "real-time off (setting)\n";
    if (const auto custom = shared::setting(settings_, "thread_map"); ! custom.empty())
    {
        std::string note;
        map.apply(custom, note);
        r.text += "thread_map: " + (note.empty() ? std::string("applied") : note) + "\n";
    }
    if (const auto gov = trimAscii(readText(sys_ + "/devices/system/cpu/cpu0/cpufreq/scaling_governor")); ! gov.empty())
    {
        if (gov == "performance")
        {
            r.text += "cpufreq governor: performance\n";
        }
        else
        {
            savedGovernorPaths_.clear();
            std::error_code ec;
            for (int cpu = 0; cpu < 4; ++cpu)
            {
                const std::string path =
                    sys_ + "/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/scaling_governor";
                if (std::filesystem::exists(path, ec) && writeText(path, "performance\n"))
                    savedGovernorPaths_.push_back(path);
            }
            if (! savedGovernorPaths_.empty())
            {
                savedGovernor_ = gov;
                r.text += "cpufreq governor: performance (was " + gov + ")\n";
            }
            else
            {
                r.text += "cpufreq governor: " + gov + " (switch to performance refused)\n";
            }
        }
    }

    if (shared::settingBool(settings_, "irq_pinning", true))
    {
        refusedIrqs_.clear();
        int moved = 0, pinnedCore0 = 0, refused = 0;
        for (const auto& line : io::parseInterrupts(readText(proc_ + "/interrupts")))
        {
            if (! io::isMovableSpiIrq(line))
                continue;
            const int core = io::irqCore(line);
            char mask[16];
            std::snprintf(mask, sizeof mask, "%x\n", 1u << static_cast<unsigned>(core));
            const std::string irqPath = proc_ + "/irq/" + std::to_string(line.irq) + "/smp_affinity";
            std::string prev = trimAscii(readText(irqPath));
            if (prev.empty())
                prev = "1";
            if (writeText(irqPath, mask))
            {
                const bool alreadySaved = std::any_of(movedIrqs_.begin(), movedIrqs_.end(),
                                                      [&](const SavedIrq& s) { return s.irq == line.irq; });
                if (! alreadySaved)
                    movedIrqs_.push_back({line.irq, std::move(prev)});
                if (core == 0)
                    ++pinnedCore0;
                else
                    ++moved;
            }
            else if (core > 0)
            {
                refusedIrqs_.push_back(line.irq);
                ++refused;
            }
        }
        std::string refusedList;
        if (! refusedIrqs_.empty())
        {
            refusedList = " (irqs: ";
            for (std::size_t i = 0; i < refusedIrqs_.size(); ++i)
            {
                if (i > 0)
                    refusedList += ',';
                refusedList += std::to_string(refusedIrqs_[i]);
            }
            refusedList += ')';
        }
        r.text += "interrupts: " + std::to_string(moved) + " placed beside their threads" +
                  (pinnedCore0 > 0 ? ", " + std::to_string(pinnedCore0) + " pinned to core 0" : "") +
                  (refused > 0 ? ", " + std::to_string(refused) + " refused" + refusedList : "") + "\n";
    }
    if (shared::settingBool(settings_, "lock_memory", true))
    {
        // ERR-12: SwapTotal=0 and Vivante galcore dma_mmap/remap_pfn_range conflicts with monolithic/future page
        // locking on Linux 3.0.101; lockCurrentMemory() performs surgical r-xp .text mlock via /proc/self/maps.
        r.text += ops_.lockCurrentMemory() ? "memory locked\n" : "memory lock refused\n";
    }
    const bool watchdogEnabled = r.realtimeGranted && shared::settingBool(settings_, "rt_watchdog", true);
    if (watchdogEnabled)
        startWatchdog();
    const std::string rtRuntimePath = proc_ + "/sys/kernel/sched_rt_runtime_us";
    if (const auto cur = trimAscii(readText(rtRuntimePath)); ! cur.empty())
    {
        const bool wantRtUnlimited = shared::settingBool(settings_, "rt_unlimited", false);
        if (wantRtUnlimited && watchdogEnabled && cur != "-1")
        {
            if (writeText(rtRuntimePath, "-1\n"))
            {
                savedRtRuntimeUs_ = cur;
                r.text += "sched_rt_runtime_us: -1 (was " + cur + ")\n";
            }
            else
                r.text += "sched_rt_runtime_us: " + cur + " (unlimited refused)\n";
        }
        else if (wantRtUnlimited && ! watchdogEnabled && cur != "-1")
            r.text += "sched_rt_runtime_us: " + cur + " (rt_unlimited requires realtime + rt_watchdog)\n";
        else
            r.text += "sched_rt_runtime_us: " + cur + "\n";
    }
    return r;
}

int Imx6Tuning::pinInputDriverThreads(std::uint64_t cores) noexcept
{
    if (cores == 0)
        return 0;
    int moved = 0;
    std::error_code ec;
    std::filesystem::directory_iterator it(proc_, ec);
    if (ec)
        return 0;
    for (const std::filesystem::directory_iterator end; ! ec && it != end; it.increment(ec))
    {
        const auto name = it->path().filename().string();
        if (name.empty())
            continue;
        int pid = 0;
        const auto [ptr, ferr] = std::from_chars(name.data(), name.data() + name.size(), pid);
        if (ferr != std::errc {} || ptr != name.data() + name.size() || pid <= 0)
            continue;
        const auto stat = io::parseStat(readText(it->path().string() + "/stat"));
        if (! stat.ok || ! io::isInputDriverThread(stat))
            continue;
        cpu_set_t set;
        CPU_ZERO(&set);
        for (int c = 0; c < 64; ++c)
            if ((cores >> c) & 1u)
                CPU_SET(c, &set);
        if (ops_.schedSetAffinity(pid, sizeof set, &set) == 0)
        {
            ++moved;
            APP_LOG_INFO("tuning", "driver thread %s (%s, FIFO %d) pinned", name.c_str(), stat.comm.c_str(),
                         stat.rtPriority);
        }
    }
    return moved;
}

void Imx6Tuning::startWatchdog()
{
    if (watchdogThread_.joinable())
        return;
    {
        std::lock_guard<std::mutex> lk(watchdogMu_);
        watchdogStop_ = false;
    }
    watchdogThread_ = std::thread([this] {
        base::os::setCurrentThreadName("rt-watchdog");
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(0, &set);
        (void)ops_.schedSetAffinity(0, sizeof set, &set);
        for (;;)
        {
            std::unique_lock<std::mutex> lk(watchdogMu_);
            if (watchdogCv_.wait_for(lk, std::chrono::seconds(1), [this] { return watchdogStop_; }))
                break;
            lk.unlock();
            checkRtWatchdog();
        }
    });
}

void Imx6Tuning::stopWatchdog() noexcept
{
    {
        std::lock_guard<std::mutex> lk(watchdogMu_);
        watchdogStop_ = true;
    }
    watchdogCv_.notify_all();
    if (watchdogThread_.joinable())
        watchdogThread_.join();
}

void Imx6Tuning::checkRtWatchdog() noexcept
{
    try
    {
        std::lock_guard<std::mutex> lk(watchdogMu_);
        const long clkRaw = ops_.clkTck();
        const double clkTck = clkRaw > 0 ? static_cast<double>(clkRaw) : 100.0;
        const std::int64_t nowNs = ops_.monotonicNs();
        std::unordered_map<int, WatchdogSample> nextSamples;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(proc_ + "/self/task", ec))
        {
            const auto name = entry.path().filename().string();
            if (name.empty())
                continue;
            int tid = 0;
            const auto [ptr, ferr] = std::from_chars(name.data(), name.data() + name.size(), tid);
            if (ferr != std::errc{} || ptr != name.data() + name.size() || tid <= 0)
                continue;
            const int policy = ops_.schedGetScheduler(tid);
            if (policy != SCHED_FIFO && policy != SCHED_RR)
                continue;
            std::string comm;
            std::uint64_t curTicks = 0;
            if (! parseTaskStatTicks(readText(entry.path().string() + "/stat"), comm, curTicks))
                continue;
            double cpuPct = 0.0;
            bool havePrev = false;
            bool prevHaveVol = false;
            std::uint64_t prevVol = 0;
            if (const auto it = watchdogSamples_.find(tid); it != watchdogSamples_.end())
            {
                prevHaveVol = it->second.haveVoluntary;
                prevVol = it->second.voluntarySwitches;
                const std::int64_t dtNs = nowNs - it->second.stampNs;
                if (dtNs >= 500'000'000)
                {
                    havePrev = true;
                    const std::uint64_t dTicks = curTicks >= it->second.ticks ? (curTicks - it->second.ticks) : 0;
                    cpuPct = (static_cast<double>(dTicks) / clkTck) / (static_cast<double>(dtNs) / 1e9) * 100.0;
                }
            }
            const bool highCpu = havePrev && cpuPct >= 80.0;
            std::uint64_t curVol = 0;
            bool haveVol = false;
            if (highCpu || prevHaveVol)
            {
                haveVol =
                    parseSwitchCounter(readText(entry.path().string() + "/sched"), "nr_voluntary_switches", curVol) ||
                    parseSwitchCounter(readText(entry.path().string() + "/status"), "voluntary_ctxt_switches", curVol);
            }
            if (highCpu && prevHaveVol && haveVol && curVol == prevVol)
            {
                struct sched_param sp {};
                sp.sched_priority = 0;
                if (ops_.schedSetScheduler(tid, SCHED_OTHER, &sp) == 0)
                    APP_LOG_WARN("tuning",
                                 "RT watchdog: demoted spinning thread %d (%s) to SCHED_OTHER (cpu=%.1f%%, 0 vol)",
                                 tid, comm.c_str(), cpuPct);
            }
            nextSamples.emplace(tid, WatchdogSample {curTicks, highCpu && haveVol ? curVol : 0, nowNs, highCpu && haveVol});
        }
        watchdogSamples_.swap(nextSamples);
    }
    catch (...)
    {
        APP_LOG_DEBUG("tuning", "RT watchdog scan interrupted by transient /proc error");
    }
}

void Imx6Tuning::restore() noexcept
{
    try
    {
        if (! savedRtRuntimeUs_.empty())
        {
            (void) writeText(proc_ + "/sys/kernel/sched_rt_runtime_us", savedRtRuntimeUs_ + "\n");
            savedRtRuntimeUs_.clear();
        }
    }
    catch (...)
    {
        APP_LOG_DEBUG("tuning", "restore sched_rt_runtime_us skipped due to transient /proc error");
    }
    stopWatchdog();
    {
        std::lock_guard<std::mutex> lk(watchdogMu_);
        watchdogSamples_.clear();
    }
    try
    {
        if (! savedGovernor_.empty())
        {
            const std::string prev = savedGovernor_ + "\n";
            for (const auto& path : savedGovernorPaths_)
                (void) writeText(path, prev);
            savedGovernor_.clear();
            savedGovernorPaths_.clear();
        }
        for (const auto& s : movedIrqs_)
        {
            const std::string affinity = (s.prevAffinity.empty() ? std::string("1") : s.prevAffinity) + "\n";
            (void) writeText(proc_ + "/irq/" + std::to_string(s.irq) + "/smp_affinity", affinity);
        }
        movedIrqs_.clear();
    }
    catch (...)
    {
        APP_LOG_DEBUG("tuning", "restore governor/IRQ affinity skipped due to transient /sys or /proc error");
    }
}
} // namespace platform::imx6
