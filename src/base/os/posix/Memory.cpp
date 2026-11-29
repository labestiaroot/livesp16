#include "base/os/Memory.h"

#include <alloca.h>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace base::os
{
std::size_t pageSize() noexcept
{
    static const std::size_t size = [] {
        const long p = ::sysconf(_SC_PAGESIZE);
        return p > 0 ? static_cast<std::size_t>(p) : std::size_t {4096};
    }();
    return size;
}

bool lockAllMemory() noexcept { return ::mlockall(MCL_CURRENT | MCL_FUTURE) == 0; }

bool lockCurrentMemory() noexcept { return ::mlockall(MCL_CURRENT) == 0; }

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
