#include "base/os/Memory.h"

#include <alloca.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace base::os
{
namespace
{
bool isSpaceOrTab(char c) noexcept { return c == ' ' || c == '\t'; }

void skipSpaces(std::string_view sv, std::size_t& pos) noexcept
{
    while (pos < sv.size() && isSpaceOrTab(sv[pos]))
        ++pos;
}

bool parseHexU64(std::string_view sv, std::size_t& pos, std::uint64_t& out) noexcept
{
    const std::size_t begin = pos;
    std::uint64_t val = 0;
    while (pos < sv.size())
    {
        const char c = sv[pos];
        unsigned digit = 0;
        if (c >= '0' && c <= '9')
            digit = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = static_cast<unsigned>(c - 'A' + 10);
        else
            break;
        if (val > (std::numeric_limits<std::uint64_t>::max() >> 4))
            return false;
        val = (val << 4) + digit;
        ++pos;
    }
    if (pos == begin)
        return false;
    out = val;
    return true;
}

bool parseDecU64(std::string_view sv, std::size_t& pos, std::uint64_t& out) noexcept
{
    const std::size_t begin = pos;
    std::uint64_t val = 0;
    constexpr std::uint64_t kMaxDiv10 = std::numeric_limits<std::uint64_t>::max() / 10u;
    constexpr std::uint64_t kMaxMod10 = std::numeric_limits<std::uint64_t>::max() % 10u;
    while (pos < sv.size())
    {
        const char c = sv[pos];
        if (c < '0' || c > '9')
            break;
        const unsigned digit = static_cast<unsigned>(c - '0');
        if (val > kMaxDiv10 || (val == kMaxDiv10 && digit > kMaxMod10))
            return false;
        val = val * 10u + digit;
        ++pos;
    }
    if (pos == begin)
        return false;
    out = val;
    return true;
}

bool isExcludedSurgicalPath(std::string_view path) noexcept
{
    if (path.empty())
        return true;
    static constexpr std::string_view kExcluded[] = {
        "galcore",
        "libGAL",
        "libEGL",
        "libGLES",
        "/dev/",
        "[vdso]",
        "[vsyscall]",
        "[stack]",
        "[heap]",
    };
    for (const std::string_view tok : kExcluded)
        if (path.find(tok) != std::string_view::npos)
            return true;
    return false;
}
} // namespace

bool shouldSurgicalLockMapLine(std::string_view line, bool& prevWasGuard, std::uint64_t& prevEnd,
                               std::uint64_t& startOut, std::uint64_t& sizeOut) noexcept
{
    while (! line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.remove_suffix(1);

    std::size_t pos = 0;
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    if (! parseHexU64(line, pos, start) || pos >= line.size() || line[pos] != '-')
    {
        prevWasGuard = false;
        return false;
    }
    ++pos;
    if (! parseHexU64(line, pos, end) || end <= start || pos >= line.size() || ! isSpaceOrTab(line[pos]))
    {
        prevWasGuard = false;
        return false;
    }

    skipSpaces(line, pos);
    const std::size_t permsBegin = pos;
    while (pos < line.size() && ! isSpaceOrTab(line[pos]))
        ++pos;
    const std::string_view perms = line.substr(permsBegin, pos - permsBegin);
    if (perms.size() != 4)
    {
        prevWasGuard = false;
        return false;
    }

    skipSpaces(line, pos);
    std::uint64_t offset = 0;
    if (! parseHexU64(line, pos, offset) || pos >= line.size() || ! isSpaceOrTab(line[pos]))
    {
        prevWasGuard = false;
        return false;
    }

    skipSpaces(line, pos);
    const std::size_t devBegin = pos;
    while (pos < line.size() && ! isSpaceOrTab(line[pos]))
        ++pos;
    if (pos == devBegin || pos >= line.size() || ! isSpaceOrTab(line[pos]))
    {
        prevWasGuard = false;
        return false;
    }

    skipSpaces(line, pos);
    std::uint64_t inode = 0;
    if (! parseDecU64(line, pos, inode))
    {
        prevWasGuard = false;
        return false;
    }
    if (pos < line.size() && ! isSpaceOrTab(line[pos]))
    {
        prevWasGuard = false;
        return false;
    }

    skipSpaces(line, pos);
    const std::string_view path = line.substr(pos);

    const std::uint64_t size = end - start;
    const bool isGuard = (perms == "---p") && (size <= 65536u);
    prevWasGuard = isGuard;
    prevEnd = end;

    constexpr std::uint64_t kMaxSurgicalLockBytes = 32ULL * 1024ULL * 1024ULL;
    if (perms != "r-xp" || size == 0 || size > kMaxSurgicalLockBytes || isExcludedSurgicalPath(path))
        return false;

    startOut = start;
    sizeOut = size;
    return true;
}

std::size_t pageSize() noexcept
{
    static const std::size_t size = [] {
        const long p = ::sysconf(_SC_PAGESIZE);
        return p > 0 ? static_cast<std::size_t>(p) : std::size_t {4096};
    }();
    return size;
}

bool lockAllMemory() noexcept { return ::mlockall(MCL_CURRENT) == 0; }

bool lockCurrentMemory() noexcept
{
#if defined(__linux__)
    const int fd = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    std::FILE* f = ::fdopen(fd, "r");
    if (f == nullptr)
    {
        ::close(fd);
        return false;
    }
    char line[1024];
    bool prevWasGuard = false;
    std::uint64_t prevEnd = 0;
    bool lockedAny = false;
    while (std::fgets(line, sizeof line, f) != nullptr)
    {
        const std::size_t len = std::strlen(line);
        if (len == sizeof(line) - 1 && line[len - 1] != '\n')
        {
            int ch = 0;
            while ((ch = std::fgetc(f)) != EOF && ch != '\n')
            {
            }
            prevWasGuard = false;
            continue;
        }
        std::uint64_t start = 0;
        std::uint64_t size = 0;
        if (shouldSurgicalLockMapLine(std::string_view(line, len), prevWasGuard, prevEnd, start, size))
        {
            if (start <= std::numeric_limits<std::uintptr_t>::max() &&
                size <= std::numeric_limits<std::size_t>::max() &&
                ::mlock(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(start)),
                        static_cast<std::size_t>(size)) == 0)
                lockedAny = true;
        }
    }
    std::fclose(f);
    return lockedAny;
#else
    return false;
#endif
}

bool lockMemory(const void* address, std::size_t bytes) noexcept
{
    return address != nullptr && bytes > 0 && ::mlock(address, bytes) == 0;
}

void prefault(void* address, std::size_t bytes) noexcept
{
    if (address == nullptr || bytes == 0)
        return;
    auto* p = static_cast<volatile unsigned char*>(address);
    const std::size_t step = pageSize();
    for (std::size_t i = 0; i < bytes; i += step)
        p[i] = p[i];
    p[bytes - 1] = p[bytes - 1];
}

void prefaultStack(std::size_t bytes) noexcept
{
    if (bytes == 0)
        return;
    auto* p = static_cast<unsigned char*>(alloca(bytes));
    std::memset(p, 0, bytes);
    __asm__ volatile("" : : "r"(p) : "memory"); // keep the stores
}
} // namespace base::os
