// The unit's system tuning (see Imx6Tuning.h).
#include "platform/imx6/system/Imx6Tuning.h"

#include "base/Log.h"
#include "base/os/Memory.h"
#include "base/os/Thread.h"
#include "platform/imx6/io/IrqPlan.h"
#include "platform/shared/Settings.h"

#include <sched.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace platform::imx6
{
namespace
{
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
} // namespace

hal::TuningReport Imx6Tuning::apply(base::threads::ThreadMap& map)
{
    hal::TuningReport r;
    r.text += base::os::widenCurrentAffinity() ? "cores: every online core\n" : "cores: the mask could not be widened\n";
    const bool wantRealtime = shared::settingBool(settings_, "realtime", true);
    const int limit = wantRealtime ? std::min(base::os::realtimePriorityLimit(), 98) : 0;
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
    if (const auto governor = readText("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"); ! governor.empty())
        r.text += "cpufreq governor: " + governor.substr(0, governor.find('\n')) + "\n";

    if (shared::settingBool(settings_, "irq_pinning", true))
    {
        int moved = 0, refused = 0;
        for (const auto& line : io::parseInterrupts(readText(proc_ + "/interrupts")))
        {
            const int core = io::irqCore(line);
            if (core == 0)
                continue;
            char mask[16];
            std::snprintf(mask, sizeof mask, "%x\n", 1u << core);
            if (writeText(proc_ + "/irq/" + std::to_string(line.irq) + "/smp_affinity", mask))
            {
                ++moved;
                movedIrqs_.push_back(line.irq);
            }
            else
                ++refused;
        }
        r.text += "interrupts: " + std::to_string(moved) + " placed beside their threads" +
                  (refused > 0 ? ", " + std::to_string(refused) + " refused" : "") + "\n";
    }
    if (shared::settingBool(settings_, "lock_memory", true))
    {
        // ERR-12: Linux 3.0.101 Vivante galcore dma_mmap/remap_pfn_range hits BUG_ON under MCL_FUTURE; unit has 0 swap.
        r.text += base::os::lockCurrentMemory() ? "memory locked\n" : "memory lock refused\n";
    }
    return r;
}

int Imx6Tuning::pinInputDriverThreads(std::uint64_t cores) noexcept
{
    if (cores == 0)
        return 0;
    int moved = 0;
    try
    {
        std::error_code ec;
        for (const auto& proc : std::filesystem::directory_iterator(proc_, ec))
        {
            const auto name = proc.path().filename().string();
            if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos)
                continue;
            const auto stat = io::parseStat(readText(proc.path().string() + "/stat"));
            if (! stat.ok || ! io::isInputDriverThread(stat))
                continue;
            cpu_set_t set;
            CPU_ZERO(&set);
            for (int c = 0; c < 64; ++c)
                if ((cores >> c) & 1u)
                    CPU_SET(c, &set);
            if (::sched_setaffinity(std::stoi(name), sizeof set, &set) == 0)
            {
                ++moved;
                APP_LOG_INFO("tuning", "driver thread %s (%s, FIFO %d) pinned", name.c_str(), stat.comm.c_str(),
                             stat.rtPriority);
            }
        }
    }
    catch (...) // a vanishing /proc entry; the pinning is best effort
    {
    }
    return moved;
}

void Imx6Tuning::restore() noexcept
{
    for (const int irq : movedIrqs_)
        (void) writeText(proc_ + "/irq/" + std::to_string(irq) + "/smp_affinity", "1\n");
    movedIrqs_.clear();
}
} // namespace platform::imx6
