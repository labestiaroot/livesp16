#include "base/os/Cpu.h"

#include "base/os/Time.h"

#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace base::os
{
namespace
{
int clamp64(long n) noexcept { return n < 1 ? 1 : (n > 64 ? 64 : static_cast<int>(n)); }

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

std::int64_t stampNs() noexcept { return monotonicNs(); }
} // namespace base::os
