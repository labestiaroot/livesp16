#include "base/os/File.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <random>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace base::os
{
namespace
{
namespace fs = std::filesystem;

Error ioError(const char* what, const std::string& path)
{
    return Error {what, path + ": " + std::strerror(errno)};
}

Error ioErrorWithErrno(const char* what, const std::string& path, int errNo)
{
    return Error{what, path + ": " + std::strerror(errNo)};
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
        if (w == 0)
        {
            errno = EIO;
            return false;
        }
        p += w;
        n -= static_cast<std::size_t>(w);
    }
    return true;
}

bool fsyncFd(int fd) noexcept
{
    int r = 0;
    do
        r = ::fsync(fd);
    while (r != 0 && errno == EINTR);
    return r == 0;
}

std::string makeExclusiveTempPath(const std::string& path)
{
    std::random_device rd;
    const std::uint32_t randVal = rd();
    char suffix[64]{};
    std::snprintf(suffix, sizeof(suffix), ".tmp-%ld-%08x", static_cast<long>(::getpid()),
                  static_cast<unsigned int>(randVal));
    return path + suffix;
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
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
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

Result<void> writeFileAtomicallyExclusive(std::string_view path, std::span<const std::byte> bytes)
{
    const std::string pathStr(path);
    constexpr int kMaxAttempts = 8;
    std::string tmp;
    int fd = -1;
    int lastErr = 0;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt)
    {
        tmp = makeExclusiveTempPath(pathStr);
        fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd >= 0)
            break;
        lastErr = errno;
        if (lastErr != EEXIST)
            return ioErrorWithErrno("Could not write a file", tmp, lastErr);
    }
    if (fd < 0)
        return ioErrorWithErrno("Could not write a file", pathStr, lastErr);

    bool ok = writeAll(fd, bytes.data(), bytes.size()) && fsyncFd(fd);
    int errNo = ok ? 0 : errno;
    if (::close(fd) != 0 && ok)
    {
        ok = false;
        errNo = errno;
    }
    if (! ok)
    {
        ::unlink(tmp.c_str());
        return ioErrorWithErrno("Could not write a file", tmp, errNo);
    }
    if (auto r = replaceFile(tmp, pathStr); ! r)
    {
        ::unlink(tmp.c_str());
        return r;
    }
    const auto dir = fs::path(pathStr).parent_path().string();
    return syncDirectory(dir.empty() ? "." : dir);
}

Result<std::string> makePrivateTempDir(std::string_view parent, std::string_view prefix)
{
    std::string tmpl = (fs::path(parent) / (std::string(prefix) + "XXXXXX")).string();
    if (::mkdtemp(tmpl.data()) == nullptr)
    {
        return Result<std::string>::failure("Cannot create private temporary directory",
                                            "mkdtemp failed in " + std::string(parent) + ": " + std::strerror(errno));
    }
    if (::chmod(tmpl.c_str(), S_IRWXU) != 0)
    {
        const int e = errno;
        ::rmdir(tmpl.c_str());
        return Result<std::string>::failure("Cannot secure private temporary directory",
                                            "chmod(0700) failed on " + tmpl + ": " + std::strerror(e));
    }
    return tmpl;
}

Result<void> copyFileExclusiveCapped(std::string_view srcPath, std::string_view dstPath, std::size_t maxBytes)
{
    const std::string srcStr(srcPath);
    const std::string dstStr(dstPath);
    const int inFd = ::open(srcStr.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (inFd < 0)
        return ioError("Could not read a file", srcStr);
    struct stat64 st
    {
    };
    if (::fstat64(inFd, &st) != 0)
    {
        const int e = errno;
        ::close(inFd);
        return ioErrorWithErrno("Could not read a file", srcStr, e);
    }
    if (! S_ISREG(st.st_mode))
    {
        const int e = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
        ::close(inFd);
        return ioErrorWithErrno("Could not read a file", srcStr, e);
    }
    const int outFd = ::open(dstStr.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (outFd < 0)
    {
        const int e = errno;
        ::close(inFd);
        return ioErrorWithErrno("Could not write a file", dstStr, e);
    }

    std::byte buf[16384];
    std::size_t copied = 0;
    bool ok = true;
    std::string errPath;
    int errNo = 0;
    while (copied < maxBytes)
    {
        const std::size_t want = std::min(sizeof(buf), maxBytes - copied);
        const ssize_t r = ::read(inFd, buf, want);
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            ok = false;
            errPath = srcStr;
            errNo = errno;
            break;
        }
        if (r == 0)
            break;
        if (! writeAll(outFd, buf, static_cast<std::size_t>(r)))
        {
            ok = false;
            errPath = dstStr;
            errNo = errno;
            break;
        }
        copied += static_cast<std::size_t>(r);
    }
    if (ok && ! fsyncFd(outFd))
    {
        ok = false;
        errPath = dstStr;
        errNo = errno;
    }
    ::close(inFd);
    if (::close(outFd) != 0 && ok)
    {
        ok = false;
        errPath = dstStr;
        errNo = errno;
    }
    if (! ok)
    {
        ::unlink(dstStr.c_str());
        return ioErrorWithErrno("Could not write a file", errPath, errNo);
    }
    return {};
}

Result<void> copyRegularFileAtomically(std::string_view src, std::string_view dst, const CopyStepObserver& onStep)
{
    const std::string srcStr(src);
    const std::string dstStr(dst);
    const int srcFd = ::open(srcStr.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (srcFd < 0)
        return ioError("Could not read a file", srcStr);
    struct stat64 st
    {
    };
    if (::fstat64(srcFd, &st) != 0)
    {
        const int e = errno;
        ::close(srcFd);
        return ioErrorWithErrno("Could not read a file", srcStr, e);
    }
    if (! S_ISREG(st.st_mode))
    {
        ::close(srcFd);
        return ioErrorWithErrno("Could not read a file", srcStr, EINVAL);
    }

    const fs::path dstPath(dstStr);
    const fs::path parent = dstPath.parent_path().empty() ? fs::path(".") : dstPath.parent_path();
    std::random_device rd;
    std::string tmpStr;
    int dstFd = -1;
    constexpr int kMaxTmpAttempts = 64;
    for (int attempt = 0; attempt < kMaxTmpAttempts; ++attempt)
    {
        char hex[17]{};
        std::snprintf(hex, sizeof hex, "%08x%08x", static_cast<unsigned>(rd()), static_cast<unsigned>(rd()));
        tmpStr = (parent /
                  (dstPath.filename().string() + ".tmp-" + std::to_string(static_cast<long>(::getpid())) + "-" + hex))
                     .string();
        dstFd = ::open(tmpStr.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (dstFd >= 0)
            break;
        if (errno != EEXIST)
        {
            const int e = errno;
            ::close(srcFd);
            return ioErrorWithErrno("Could not write a file", dstStr, e);
        }
    }
    if (dstFd < 0)
    {
        ::close(srcFd);
        return ioErrorWithErrno("Could not write a file", dstStr, EEXIST);
    }

    if (onStep)
        onStep("write", tmpStr);
    bool ok = true;
    int errNo = 0;
    const std::string* errPath = &srcStr;
    std::vector<std::byte> buffer(1u << 20);
    while (ok)
    {
        const ssize_t got = ::read(srcFd, buffer.data(), buffer.size());
        if (got < 0)
        {
            if (errno == EINTR)
                continue;
            ok = false;
            errNo = errno;
            errPath = &srcStr;
            break;
        }
        if (got == 0)
            break;
        if (! writeAll(dstFd, buffer.data(), static_cast<std::size_t>(got)))
        {
            ok = false;
            errNo = errno;
            errPath = &tmpStr;
            break;
        }
    }
    ::close(srcFd);

    if (ok)
    {
        if (! fsyncFd(dstFd))
        {
            ok = false;
            errNo = errno;
            errPath = &tmpStr;
        }
        else if (onStep)
            onStep("fsync", tmpStr);
    }
    if (::close(dstFd) != 0 && ok)
    {
        ok = false;
        errNo = errno;
        errPath = &tmpStr;
    }
    if (ok && ::rename(tmpStr.c_str(), dstStr.c_str()) != 0)
    {
        ok = false;
        errNo = errno;
        errPath = &dstStr;
    }
    if (! ok)
    {
        ::unlink(tmpStr.c_str());
        return ioErrorWithErrno("Could not copy a file", *errPath, errNo);
    }
    if (onStep)
        onStep("rename", dstStr);
    if (auto synced = syncDirectory(parent.string()); ! synced)
        return synced;
    if (onStep)
        onStep("fsync-dir", dstPath.parent_path().string());
    return {};
}

Result<std::vector<std::byte>> readFile(const std::string& path, std::size_t maxBytes)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not read a file", path);
    struct stat64 st
    {
    };
    if (::fstat64(fd, &st) != 0)
    {
        const auto err = ioError("Could not read a file", path);
        ::close(fd);
        return err;
    }
    if (! S_ISREG(st.st_mode))
    {
        errno = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
        const auto err = ioError("Could not read a file", path);
        ::close(fd);
        return err;
    }
    std::vector<std::byte> data;
    std::byte buf[65536];
    for (;;)
    {
        if (data.size() > maxBytes)
        {
            ::close(fd);
            return Result<std::vector<std::byte>>::failure("The file is too large", path);
        }
        const std::size_t rem = maxBytes - data.size();
        const std::size_t want = rem >= sizeof buf ? sizeof buf : rem + 1;
        const ssize_t r = ::read(fd, buf, want);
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
    const int e = errno;
    ::close(fd);
    if (! ok)
    {
        errno = e;
        return ioError("Could not save to the medium", path);
    }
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
    // FAT (vfat) and FUSE mounts may refuse fsync on a directory (EINVAL, ENOTSUP, EBADF): the entries are written
    // with the files' own syncs there. EROFS / EIO must fail so a stick remounted read-only cannot silently succeed.
    const int r = ::fsync(fd);
    const int e = errno;
    ::close(fd);
    const bool ok = r == 0 || e == EINVAL || e == ENOTSUP || e == EBADF;
    if (! ok)
    {
        errno = e;
        return ioError("Could not save to the medium", path);
    }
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

Result<std::uint64_t> volumeId(const std::string& path)
{
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0)
        return ioError("Could not inspect a path", path);
    return static_cast<std::uint64_t>(st.st_dev);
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

Result<InputFile> InputFile::open(const std::string& path, bool sequential)
{
    const int baseFlags = O_RDONLY | O_CLOEXEC;
#ifdef O_NOATIME
    int fd = ::open(path.c_str(), baseFlags | O_NOATIME);
    if (fd < 0 && errno == EPERM)
        fd = ::open(path.c_str(), baseFlags);
#else
    int fd = ::open(path.c_str(), baseFlags);
#endif
    if (fd < 0)
        return ioError("Could not read a file", path);
    struct stat64 st {};
    if (::fstat64(fd, &st) != 0)
    {
        const auto err = ioError("Could not read a file", path);
        ::close(fd);
        return err;
    }
    if (! S_ISREG(st.st_mode) || st.st_size < 0)
    {
        errno = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
        const auto err = ioError("Could not read a file", path);
        ::close(fd);
        return err;
    }
#if defined(POSIX_FADV_SEQUENTIAL)
    if (sequential)
        (void) ::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#else
    (void) sequential;
#endif
    InputFile f;
    f.fd_ = fd;
    f.size_ = static_cast<std::int64_t>(st.st_size);
    return f;
}

InputFile::~InputFile() { close(); }

InputFile::InputFile(InputFile&& o) noexcept : fd_(o.fd_), size_(o.size_)
{
    o.fd_ = -1;
    o.size_ = 0;
}

InputFile& InputFile::operator= (InputFile&& o) noexcept
{
    if (this != &o)
    {
        close();
        fd_ = o.fd_;
        size_ = o.size_;
        o.fd_ = -1;
        o.size_ = 0;
    }
    return *this;
}

std::size_t InputFile::read(std::int64_t offset, void* dst, std::size_t n) const noexcept
{
    if (fd_ < 0 || dst == nullptr || offset < 0 || offset >= size_ || n == 0)
        return 0;
    const std::uint64_t rem = static_cast<std::uint64_t>(size_ - offset);
    const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(n, rem));
    auto* out = static_cast<unsigned char*>(dst);
    std::size_t total = 0;
    while (total < want)
    {
        const std::int64_t at = offset + static_cast<std::int64_t>(total);
        if (at < 0 || at > static_cast<std::int64_t>(std::numeric_limits<off_t>::max()))
            break;
        const ssize_t r = ::pread(fd_, out + total, want - total, static_cast<off_t>(at));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        total += static_cast<std::size_t>(r);
    }
    return total;
}

void InputFile::releaseCache() const noexcept
{
#if defined(POSIX_FADV_DONTNEED)
    if (fd_ >= 0)
        (void) ::posix_fadvise(fd_, 0, 0, POSIX_FADV_DONTNEED);
#endif
}

void InputFile::close() noexcept
{
    if (fd_ >= 0)
    {
        releaseCache();
        ::close(fd_);
        fd_ = -1;
        size_ = 0;
    }
}
} // namespace base::os
