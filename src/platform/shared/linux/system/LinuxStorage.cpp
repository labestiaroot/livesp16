#include "platform/shared/linux/system/LinuxStorage.h"

#include "base/os/File.h"
#include "base/os/Process.h"

#include <fcntl.h>
#include <sys/epoll.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <system_error>

namespace platform::shared::linux_sys
{
namespace
{
// Mount points are written with \ooo escapes for blanks, tabs, newlines and backslashes.
std::string unescape(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '\\' && i + 3 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '3' && s[i + 2] >= '0' && s[i + 2] <= '7' && s[i + 3] >= '0' &&
            s[i + 3] <= '7')
        {
            out += static_cast<char>((s[i + 1] - '0') * 64 + (s[i + 2] - '0') * 8 + (s[i + 3] - '0'));
            i += 3;
        }
        else
            out += s[i];
    }
    return out;
}

std::vector<std::string_view> fields(std::string_view line)
{
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < line.size())
    {
        while (i < line.size() && line[i] == ' ')
            ++i;
        const std::size_t start = i;
        while (i < line.size() && line[i] != ' ')
            ++i;
        if (i > start)
            out.push_back(line.substr(start, i - start));
    }
    return out;
}

bool hasOption(std::string_view options, std::string_view option)
{
    for (std::size_t start = 0; start <= options.size();)
    {
        const auto comma = options.find(',', start);
        const auto item = options.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
        if (item == option)
            return true;
        if (comma == std::string_view::npos)
            break;
        start = comma + 1;
    }
    return false;
}

std::string_view normalizeMountPoint(std::string_view p) noexcept
{
    while (p.size() > 1 && p.back() == '/')
        p.remove_suffix(1);
    return p;
}

bool storageFileSystem(std::string_view fs)
{
    for (const char* f : {"vfat", "exfat", "ntfs", "ntfs3", "fuseblk", "ext2", "ext3", "ext4", "btrfs", "xfs",
                          "f2fs", "hfsplus", "iso9660", "udf", "msdos"})
        if (fs == f)
            return true;
    return false;
}

std::string readText(const char* path)
{
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string findInPath(const char* program)
{
    const auto path = base::os::environment("PATH").value_or("/usr/local/bin:/usr/bin:/bin");
    for (std::size_t start = 0; start <= path.size();)
    {
        const auto colon = path.find(':', start);
        const auto dir = path.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
        if (! dir.empty())
        {
            const auto candidate = dir + "/" + program;
            if (::access(candidate.c_str(), X_OK) == 0)
                return candidate;
        }
        if (colon == std::string::npos)
            break;
        start = colon + 1;
    }
    return {};
}
} // namespace

std::vector<MountEntry> parseMountInfo(std::string_view text)
{
    std::vector<MountEntry> out;
    for (std::size_t start = 0; start < text.size();)
    {
        auto nl = text.find('\n', start);
        if (nl == std::string_view::npos)
            nl = text.size();
        const auto f = fields(text.substr(start, nl - start));
        start = nl + 1;
        // id parent major:minor root mount-point options [optional…] - fstype source super-options
        const auto dash = std::find(f.begin(), f.end(), std::string_view("-"));
        if (f.size() < 6 || dash == f.end() || f.end() - dash < 3)
            continue;
        MountEntry e;
        const auto devno = f[2];
        const auto colon = devno.find(':');
        if (colon != std::string_view::npos)
        {
            e.major = std::atoi(std::string(devno.substr(0, colon)).c_str());
            e.minor = std::atoi(std::string(devno.substr(colon + 1)).c_str());
        }
        e.mountPoint = unescape(f[4]);
        e.options = std::string(f[5]);
        e.fileSystem = std::string(dash[1]);
        e.source = unescape(dash[2]);
        out.push_back(std::move(e));
    }
    return out;
}

std::vector<hal::Volume> removableVolumes(const std::vector<MountEntry>& mounts, const std::vector<std::string>& roots)
{
    std::vector<hal::Volume> out;
    for (const auto& m : mounts)
    {
        const bool underRoot = std::any_of(roots.begin(), roots.end(), [&](const std::string& r)
                                           { return m.mountPoint.size() > r.size() && m.mountPoint.starts_with(r); });
        if (! underRoot || ! storageFileSystem(m.fileSystem))
            continue;
        // A newer mount on the same point hides the older one.
        const std::string_view normalized = normalizeMountPoint(m.mountPoint);
        out.erase(std::remove_if(out.begin(), out.end(),
                                 [&](const hal::Volume& v) { return normalizeMountPoint(v.mountPoint) == normalized; }),
                  out.end());
        hal::Volume v;
        v.id = "media:" + m.mountPoint;
        v.label = std::filesystem::path(m.mountPoint).filename().string();
        v.mountPoint = m.mountPoint;
        v.fileSystem = m.fileSystem;
        v.removable = true;
        v.readOnly = hasOption(m.options, "ro");
        out.push_back(std::move(v));
    }
    return out;
}

LinuxStorage::LinuxStorage(hal::StoragePaths paths) : paths_(std::move(paths)), udisksctl_(findInPath("udisksctl"))
{
    std::error_code ec;
    for (const auto* d : {&paths_.data, &paths_.config, &paths_.cache, &paths_.logs, &paths_.temp})
        if (! d->empty())
            std::filesystem::create_directories(*d, ec);
    mountInfo_ = ::open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
    handle_ = ::epoll_create1(EPOLL_CLOEXEC);
    if (mountInfo_ >= 0 && handle_ >= 0)
    {
        epoll_event ev {};
        ev.events = EPOLLPRI; // the kernel flags a changed mount table with POLLPRI | POLLERR, once per change
        ev.data.fd = mountInfo_;
        if (::epoll_ctl(handle_, EPOLL_CTL_ADD, mountInfo_, &ev) != 0)
        {
            ::close(handle_);
            handle_ = -1;
        }
        else
            while (::epoll_wait(handle_, &ev, 1, 0) > 0) // the mounts made before we looked are not a change
            {
            }
    }
}

LinuxStorage::~LinuxStorage()
{
    if (handle_ >= 0)
        ::close(handle_);
    if (mountInfo_ >= 0)
        ::close(mountInfo_);
}

std::vector<hal::Volume> LinuxStorage::volumes()
{
    if (handle_ >= 0)
    {
        epoll_event ev {};
        while (::epoll_wait(handle_, &ev, 1, 0) > 0) // acknowledge the change (the poll itself clears it)
        {
        }
    }
    hal::Volume data;
    data.id = "data";
    data.label = "DATA";
    data.mountPoint = paths_.data;
    data.fileSystem = base::os::fileSystemType(paths_.data);
    std::vector<hal::Volume> out {data};
    for (auto& v : removableVolumes(parseMountInfo(readText("/proc/self/mountinfo"))))
        out.push_back(std::move(v));
    return out;
}

void LinuxStorage::syncAll() noexcept { ::sync(); }

base::Result<void> LinuxStorage::eject(const std::string& volumeId)
{
    using R = base::Result<void>;
    if (udisksctl_.empty())
        return R::failure("Not available on this system", "udisksctl not found");
    const auto mounts = parseMountInfo(readText("/proc/self/mountinfo"));
    const auto it = std::find_if(mounts.rbegin(), mounts.rend(),
                                 [&](const MountEntry& m) { return "media:" + m.mountPoint == volumeId; });
    if (it == mounts.rend() || ! it->source.starts_with("/dev/"))
        return R::failure("Volume not found", volumeId);
    syncAll();
    const auto run = [&](const char* verb) -> std::optional<int>
    {
        auto child = base::os::Child::spawn(udisksctl_, {verb, "--block-device", it->source, "--no-user-interaction"},
                                            "/dev/null");
        if (! child)
            return std::nullopt;
        return child.value().wait(20'000'000'000LL);
    };
    const auto unmounted = run("unmount");
    if (! unmounted || *unmounted != 0)
        return R::failure("The volume is busy or cannot be unmounted", it->mountPoint);
    (void) run("power-off"); // best effort: a card reader keeps its power, the volume is safe to pull anyway
    return {};
}
} // namespace platform::shared::linux_sys
