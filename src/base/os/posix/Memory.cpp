#include "base/os/Memory.h"

#include <alloca.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace base::os
{
namespace
{
// Surgical mlock over /proc/self/maps: locks anonymous rw-p regions while skipping thread stacks
// (which sit immediately above a ---p guard page <= 64 KiB). Avoids MCL_FUTURE galcore BUG_ON (ERR-12).
void lockAnonymousRwSkippingThreadStacks() noexcept
{
#if defined(__linux__)
    const int fd = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    std::FILE* f = ::fdopen(fd, "r");
    if (f == nullptr)
    {
        ::close(fd);
        return;
    }
    char line[512];
    bool prevWasGuard = false;
    std::uint64_t prevEnd = 0;
    while (std::fgets(line, sizeof line, f) != nullptr)
    {
        char* p = line;
        const std::uint64_t start = std::strtoull(p, &p, 16);
        if (*p != '-')
        {
            prevWasGuard = false;
            continue;
        }
        const std::uint64_t end = std::strtoull(p + 1, &p, 16);
        while (*p == ' ' || *p == '\t')
            ++p;
        if (std::strlen(p) < 4 || end <= start)
        {
            prevWasGuard = false;
            continue;
        }
        const char* perms = p;
        p += 4;
        while (*p == ' ' || *p == '\t')
            ++p;
        (void) std::strtoull(p, &p, 16); // offset
        while (*p == ' ' || *p == '\t')
            ++p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n')
            ++p; // dev
        while (*p == ' ' || *p == '\t')
            ++p;
        const std::uint64_t inode = std::strtoull(p, &p, 10);
        while (*p == ' ' || *p == '\t')
            ++p;
        const bool pathEmpty = (*p == '\0' || *p == '\n' || *p == '\r');
        const std::uint64_t size = end - start;
        const bool isGuard = (std::strncmp(perms, "---p", 4) == 0) && size <= 65536u;
        const bool isAnonRw = (std::strncmp(perms, "rw-p", 4) == 0) && inode == 0 && pathEmpty;
        if (isAnonRw && ! (prevWasGuard && prevEnd == start))
            (void) ::mlock(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(start)),
                           static_cast<std::size_t>(size));
        prevWasGuard = isGuard;
        prevEnd = end;
    }
    std::fclose(f);
#endif
}
} // namespace

std::size_t pageSize() noexcept
{
    static const std::size_t size = [] {
        const long p = ::sysconf(_SC_PAGESIZE);
        return p > 0 ? static_cast<std::size_t>(p) : std::size_t {4096};
    }();
    return size;
}

bool lockAllMemory() noexcept { return ::mlockall(MCL_CURRENT | MCL_FUTURE) == 0; }

bool lockCurrentMemory() noexcept
{
    const bool ok = (::mlockall(MCL_CURRENT) == 0);
    lockAnonymousRwSkippingThreadStacks();
    return ok;
}

bool lockMemory(const void* address, std::size_t bytes) noexcept { return ::mlock(address, bytes) == 0; }

void prefault(void* address, std::size_t bytes) noexcept
{
    auto* p = static_cast<volatile unsigned char*>(address);
    const std::size_t step = pageSize();
    for (std::size_t i = 0; i < bytes; i += step)
        p[i] = p[i];
    if (bytes > 0)
        p[bytes - 1] = p[bytes - 1];
}

void prefaultStack(std::size_t bytes) noexcept
{
    auto* p = static_cast<unsigned char*>(alloca(bytes));
    std::memset(p, 0, bytes);
    __asm__ volatile("" : : "r"(p) : "memory"); // keep the stores
}
} // namespace base::os
