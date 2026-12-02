#include "base/os/File.h"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace base::os
{
namespace
{
Error ioError(const char* what, const std::string& path)
{
    return Error {what, path + ": " + std::strerror(errno)};
}

bool writeAll(int fd, const std::byte* p, std::size_t n) noexcept
{
    while (n > 0)
    {
        const ssize_t w = ::write(fd, p, n);
        if (w < 0)
        {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += w;
        n -= static_cast<std::size_t>(w);
    }
    return true;
}

// Unescapes the octal escapes of /proc/self/mountinfo ("\040" = space).
std::string unescape(const char* s)
{
    std::string out;
    for (; *s != '\0'; ++s)
    {
        if (s[0] == '\\' && s[1] >= '0' && s[1] <= '7' && s[2] >= '0' && s[2] <= '7' && s[3] >= '0' && s[3] <= '7')
        {
            out.push_back(static_cast<char>((s[1] - '0') * 64 + (s[2] - '0') * 8 + (s[3] - '0')));
            s += 3;
        }
        else
            out.push_back(*s);
    }
    return out;
}
} // namespace

Result<void> writeFileSynced(const std::string& path, std::span<const std::byte> bytes)
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return ioError("Could not write a file", path);
    const bool ok = writeAll(fd, bytes.data(), bytes.size()) && ::fdatasync(fd) == 0;
    const int e = errno;
    ::close(fd);
    errno = e;
    if (! ok)
        return ioError("Could not write a file", path);
    return {};
}

Result<std::vector<std::byte>> readFile(const std::string& path, std::size_t maxBytes)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not read a file", path);
    std::vector<std::byte> data;
    std::byte buf[65536];
    for (;;)
    {
        const ssize_t r = ::read(fd, buf, sizeof buf);
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            const auto err = ioError("Could not read a file", path);
            ::close(fd);
            return err;
        }
        if (r == 0)
            break;
        data.insert(data.end(), buf, buf + r);
        if (data.size() > maxBytes)
        {
            ::close(fd);
            return Result<std::vector<std::byte>>::failure("The file is too large", path);
        }
    }
    ::close(fd);
    return data;
}

Result<void> syncFile(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not save to the medium", path);
    const bool ok = ::fdatasync(fd) == 0;
    ::close(fd);
    if (! ok)
        return ioError("Could not save to the medium", path);
    return {};
}

Result<void> syncDirectory(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
    {
        if (errno == EACCES) // a folder we may write into but not open: nothing more can be done there
            return {};
        return ioError("Could not save to the medium", path);
    }
    // FAT (vfat), FUSE and read-only mounts may refuse fsync on a directory (EINVAL, ENOTSUP, EROFS, EBADF): the
    // entries are written with the files' own syncs there.
    const bool ok = ::fsync(fd) == 0 || errno == EINVAL || errno == ENOTSUP || errno == EROFS || errno == EBADF;
    ::close(fd);
    if (! ok)
        return ioError("Could not save to the medium", path);
    return {};
}

Result<void> replaceFile(const std::string& from, const std::string& to)
{
    if (::rename(from.c_str(), to.c_str()) != 0)
        return ioError("Could not replace a file", to);
    return {};
}

Result<std::uint64_t> freeBytes(const std::string& path)
{
    struct statvfs s {};
    if (::statvfs(path.c_str(), &s) != 0)
        return ioError("Could not read the free space", path);
    return static_cast<std::uint64_t>(s.f_bavail) * s.f_frsize;
}

bool syncStdioFile(std::FILE* f) noexcept
{
    return f != nullptr && std::fflush(f) == 0 && ::fdatasync(::fileno(f)) == 0;
}

std::string fileSystemType(const std::string& path)
{
    // The longest mount point that is a prefix of `path` wins.
    char real[4096];
    const std::string target = ::realpath(path.c_str(), real) != nullptr ? std::string(real) : path;
    std::FILE* f = std::fopen("/proc/self/mountinfo", "r");
    if (f == nullptr)
        return {};
    char line[4096];
    std::string best, type;
    while (std::fgets(line, sizeof line, f) != nullptr)
    {
        // id parent major:minor root mountpoint options [optional...] - fstype source superoptions
        char root[1024], mount[1024];
        if (std::sscanf(line, "%*s %*s %*s %1023s %1023s", root, mount) != 2)
            continue;
        const char* dash = std::strstr(line, " - ");
        if (dash == nullptr)
            continue;
        char fstype[64];
        if (std::sscanf(dash + 3, "%63s", fstype) != 1)
            continue;
        const std::string mp = unescape(mount);
        const bool prefix = target.compare(0, mp.size(), mp) == 0
                         && (target.size() == mp.size() || mp == "/" || target[mp.size()] == '/');
        if (prefix && mp.size() >= best.size())
        {
            best = mp;
            type = fstype;
        }
    }
    std::fclose(f);
    return type;
}

Result<MappedFile> MappedFile::open(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not read a file", path);
    struct stat64 st {};
    if (::fstat64(fd, &st) != 0)
    {
        const auto err = ioError("Could not read a file", path);
        ::close(fd);
        return err;
    }
    if (st.st_size < 0 ||
        static_cast<std::uint64_t>(st.st_size) > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
    {
        errno = EOVERFLOW;
        const auto err = ioError("Could not read a file", path);
        ::close(fd);
        return err;
    }
    MappedFile m;
    m.size_ = static_cast<std::size_t>(st.st_size);
    if (m.size_ > 0)
    {
        void* p = ::mmap(nullptr, m.size_, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p == MAP_FAILED)
        {
            const auto err = ioError("Could not read a file", path);
            ::close(fd);
            return err;
        }
        m.data_ = p;
    }
    ::close(fd);
    return m;
}

MappedFile::~MappedFile()
{
    if (data_ != nullptr)
        ::munmap(data_, size_);
}

MappedFile::MappedFile(MappedFile&& o) noexcept : data_(o.data_), size_(o.size_)
{
    o.data_ = nullptr;
    o.size_ = 0;
}

MappedFile& MappedFile::operator= (MappedFile&& o) noexcept
{
    if (this != &o)
    {
        if (data_ != nullptr)
            ::munmap(data_, size_);
        data_ = o.data_;
        size_ = o.size_;
        o.data_ = nullptr;
        o.size_ = 0;
    }
    return *this;
}

Result<FolderLock> FolderLock::acquire(const std::string& folder)
{
    const int fd = ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not open the folder", folder);
    int r = 0;
    while ((r = ::flock(fd, LOCK_EX | LOCK_NB)) != 0 && errno == EINTR)
    {
    }
    const bool unsupported =
        r != 0 && (errno == ENOLCK || errno == ENOTSUP || errno == EOPNOTSUPP || errno == ENOSYS || errno == EINVAL);
    if (r != 0 && ! unsupported)
    {
        const auto err =
            errno == EWOULDBLOCK ? Error {"The folder is in use", folder} : ioError("Could not lock the folder", folder);
        ::close(fd);
        return err;
    }
    FolderLock lock;
    lock.fd_ = fd;
    lock.locked_ = ! unsupported;
    return lock;
}

FolderLock::~FolderLock()
{
    if (fd_ >= 0)
        ::close(fd_); // closing the last descriptor releases the lock
}

FolderLock::FolderLock(FolderLock&& o) noexcept : fd_(o.fd_), locked_(o.locked_)
{
    o.fd_ = -1;
    o.locked_ = false;
}

FolderLock& FolderLock::operator= (FolderLock&& o) noexcept
{
    if (this != &o)
    {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = o.fd_;
        locked_ = o.locked_;
        o.fd_ = -1;
        o.locked_ = false;
    }
    return *this;
}
} // namespace base::os
