#include "base/os/Cpu.h"

#include "base/os/Time.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace base::os
{
namespace
{
int clamp64(long n) noexcept { return n < 1 ? 1 : (n > 64 ? 64 : static_cast<int>(n)); }

bool parseUint64(std::string_view s, std::size_t& pos, std::uint64_t& out) noexcept
{
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t'))
        ++pos;
    if (pos >= s.size() || s[pos] < '0' || s[pos] > '9')
        return false;
    std::uint64_t val = 0;
    const auto [ptr, ec] = std::from_chars(s.data() + pos, s.data() + s.size(), val);
    if (ec != std::errc{})
        return false;
    pos = static_cast<std::size_t>(ptr - s.data());
    out = val;
    return true;
}

bool parseCpuTimes(std::string_view line, std::size_t pos, std::uint64_t& busyOut, std::uint64_t& totalOut) noexcept
{
    // Linux /proc/stat columns: user nice system idle iowait irq softirq steal (guest/guest_nice included in user/nice)
    std::array<std::uint64_t, 8> cols {};
    int parsed = 0;
    for (int i = 0; i < 8; ++i)
    {
        std::uint64_t v = 0;
        if (! parseUint64(line, pos, v))
            break;
        cols[static_cast<std::size_t>(i)] = v;
        ++parsed;
    }
    if (parsed < 4)
        return false;
    const std::uint64_t idleAll = cols[3] + cols[4];
    const std::uint64_t busy = cols[0] + cols[1] + cols[2] + cols[5] + cols[6] + cols[7];
    busyOut = busy;
    totalOut = busy + idleAll;
    return true;
}

#if defined(__arm__)
// glibc 2.13 (the unit) has no getauxval: read AT_HWCAP from /proc/self/auxv.
unsigned long hwcap() noexcept
{
    const int fd = ::open("/proc/self/auxv", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    unsigned long entry[2];
    unsigned long result = 0;
    while (::read(fd, entry, sizeof entry) == static_cast<ssize_t>(sizeof entry))
        if (entry[0] == 16) // AT_HWCAP
        {
            result = entry[1];
            break;
        }
    ::close(fd);
    return result;
}
#endif
} // namespace

int coreCount() noexcept { return clamp64(::sysconf(_SC_NPROCESSORS_CONF)); }
int onlineCoreCount() noexcept { return clamp64(::sysconf(_SC_NPROCESSORS_ONLN)); }

CpuFeatures cpuFeatures() noexcept
{
    CpuFeatures f;
#if defined(__aarch64__)
    f.neon = true; // Advanced SIMD is mandatory on AArch64
#elif defined(__arm__)
    f.neon = (hwcap() & (1ul << 12)) != 0; // HWCAP_NEON
#elif defined(__x86_64__)
    f.sse2 = true; // part of x86-64
    f.avx2 = __builtin_cpu_supports("avx2");
#endif
    return f;
}

std::string cpuModel()
{
    std::FILE* f = std::fopen("/proc/cpuinfo", "r");
    if (f == nullptr)
        return {};
    char line[256];
    std::string model;
    while (std::fgets(line, sizeof line, f) != nullptr)
    {
        if (std::strncmp(line, "model name", 10) == 0 || std::strncmp(line, "Processor", 9) == 0)
        {
            const char* colon = std::strchr(line, ':');
            if (colon != nullptr)
            {
                model = colon + 1;
                while (! model.empty() && (model.front() == ' ' || model.front() == '\t'))
                    model.erase(model.begin());
                while (! model.empty() && (model.back() == '\n' || model.back() == ' '))
                    model.pop_back();
                break;
            }
        }
    }
    std::fclose(f);
    return model;
}

ProcStatSample parseProcStat(std::string_view text) noexcept
{
    ProcStatSample out {};
    std::size_t lineStart = 0;
    while (lineStart < text.size())
    {
        const std::size_t nl = text.find('\n', lineStart);
        std::string_view line =
            nl == std::string_view::npos ? text.substr(lineStart) : text.substr(lineStart, nl - lineStart);
        if (! line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        lineStart = nl == std::string_view::npos ? text.size() : nl + 1;

        if (line.size() < 4 || line[0] != 'c' || line[1] != 'p' || line[2] != 'u')
            continue;
        if (line[3] == ' ' || line[3] == '\t')
        {
            std::uint64_t busy = 0, total = 0;
            if (parseCpuTimes(line, 4, busy, total))
            {
                out.aggBusy = busy;
                out.aggTotal = total;
            }
            continue;
        }
        if (line[3] >= '0' && line[3] <= '9')
        {
            std::size_t pos = 3;
            std::uint64_t idx = 0;
            if (! parseUint64(line, pos, idx))
                continue;
            if (pos >= line.size() || (line[pos] != ' ' && line[pos] != '\t'))
                continue;
            if (idx < static_cast<std::uint64_t>(kMaxStatCores))
            {
                std::uint64_t busy = 0, total = 0;
                if (parseCpuTimes(line, pos, busy, total))
                {
                    const auto i = static_cast<std::size_t>(idx);
                    out.busy[i] = busy;
                    out.total[i] = total;
                    if (static_cast<int>(idx) + 1 > out.count)
                        out.count = static_cast<int>(idx) + 1;
                }
            }
        }
    }
    return out;
}

CoreLoads computeCoreLoads(const ProcStatSample& prev, const ProcStatSample& cur) noexcept
{
    CoreLoads out {};
    out.count = std::min({prev.count, cur.count, kMaxStatCores});
    auto pctOf = [](std::uint64_t prevBusy, std::uint64_t prevTotal, std::uint64_t curBusy,
                    std::uint64_t curTotal) noexcept -> int {
        if (curTotal <= prevTotal || curBusy < prevBusy)
            return 0;
        const std::uint64_t dt = curTotal - prevTotal;
        const std::uint64_t db = std::min(curBusy - prevBusy, dt);
        return std::clamp(static_cast<int>((db * 100u + dt / 2u) / dt), 0, 100);
    };
    int sum = 0;
    for (int i = 0; i < out.count; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        const int p = pctOf(prev.busy[idx], prev.total[idx], cur.busy[idx], cur.total[idx]);
        out.percent[idx] = p;
        sum += p;
    }
    if (cur.aggTotal > prev.aggTotal)
        out.overall = pctOf(prev.aggBusy, prev.aggTotal, cur.aggBusy, cur.aggTotal);
    else if (cur.aggTotal == 0 && prev.aggTotal == 0 && out.count > 0)
        out.overall = std::clamp((sum + out.count / 2) / out.count, 0, 100);
    return out;
}

bool readProcStat(ProcStatSample& out) noexcept
{
    out = {};
#if defined(__linux__)
    const int fd = ::open("/proc/stat", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char buf[4096];
    std::size_t used = 0;
    while (used < sizeof(buf))
    {
        const ssize_t n = ::read(fd, buf + used, sizeof(buf) - used);
        if (n > 0)
        {
            used += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    ::close(fd);
    if (used == 0)
        return false;
    out = parseProcStat(std::string_view(buf, used));
    return out.count > 0 || out.aggTotal > 0;
#else
    (void) out;
    return false;
#endif
}

std::int64_t stampNs() noexcept { return monotonicNs(); }
} // namespace base::os
