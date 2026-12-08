// The unit's storage (see Imx6Storage.h).
#include "platform/imx6/system/Imx6Storage.h"

#include "base/Log.h"
#include "base/os/Process.h"
#include "platform/shared/Settings.h"
#include "platform/shared/system/SharedFolder.h"

#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>

namespace platform::imx6
{
namespace sys = shared::linux_sys;

namespace
{
// The boot menu's id for this program, when it is a plain folder name, else livesp16.
std::string appId()
{
    const auto id = base::os::environment("BOOTMENU_APP_ID");
    if (! id || id->empty() || *id == "." || *id == ".." || id->find('/') != std::string::npos)
        return "livesp16";
    return *id;
}

hal::StoragePaths unitPaths(const hal::PlatformSettings& settings, const io::TempPathResolution& tempRes)
{
    hal::StoragePaths p;
    p.data = shared::setting(settings, "data_dir", "/root/data/" + appId());
    p.config = p.data + "/config";
    p.cache = p.data + "/cache";
    p.logs = p.data + "/logs";
    p.temp = tempRes.path;
    p.shared =
        shared::setting(settings, "shared_dir", shared::unitSharedFolder(base::os::environment("BOOTMENU_STICK")));
    return p;
}

bool sameDevice(const std::string& a, const std::string& b) noexcept
{
    if (a.empty() || b.empty())
        return false;
    struct stat sa {};
    struct stat sb {};
    return ::stat(a.c_str(), &sa) == 0 && ::stat(b.c_str(), &sb) == 0 && sa.st_dev == sb.st_dev;
}

bool isInternalDataPath(const std::string& dataPath, const std::string& internalDisk) noexcept
{
    if (dataPath.empty())
        return false;
    if (sameDevice(dataPath, internalDisk))
        return true;
    const auto bootStick = base::os::environment("BOOTMENU_STICK");
    if (bootStick && ! bootStick->empty())
        return false;
    return ! dataPath.starts_with("/media/");
}

std::string normalizeMount(const std::string& path)
{
    std::size_t end = path.size();
    while (end > 1 && path[end - 1] == '/')
        --end;
    return path.substr(0, end);
}

std::vector<sys::MountEntry> mounts()
{
    std::ifstream in("/proc/self/mountinfo");
    std::stringstream s;
    s << in.rdbuf();
    return sys::parseMountInfo(s.str());
}
} // namespace

std::vector<hal::Volume> unitVolumes(const std::vector<sys::MountEntry>& mounts, const std::string& internalDisk,
                                     const std::string& bootStick)
{
    std::vector<hal::Volume> out;
    const auto it = std::find_if(mounts.rbegin(), mounts.rend(),
                                 [&](const sys::MountEntry& m) { return m.mountPoint == internalDisk; });
    if (it != mounts.rend())
    {
        hal::Volume v;
        v.id = "internal";
        v.label = "INTERNAL";
        v.mountPoint = it->mountPoint;
        v.fileSystem = it->fileSystem;
        v.readOnly = (',' + it->options + ',').find(",ro,") != std::string::npos;
        out.push_back(std::move(v));
    }
    const std::string normalizedBoot = normalizeMount(bootStick);
    for (auto& v : sys::removableVolumes(mounts, {"/media/"}))
    {
        if (! normalizedBoot.empty() && normalizeMount(v.mountPoint) == normalizedBoot)
            v.system = true;
        out.push_back(std::move(v));
    }
    return out;
}

Imx6Storage::Imx6Storage(const hal::PlatformSettings& settings)
    : tempRes_(io::resolveUnitTempPath(shared::setting(settings, "temp_dir"), appId())),
      inner_(unitPaths(settings, tempRes_)),
      internal_(shared::setting(settings, "internal_disk", "/mnt/emmc"))
{
    if (! tempRes_.dedicatedTmpfs && tempRes_.maxStagingBytes <= io::kMaxStockTmpStagingBytes)
    {
        APP_LOG_WARN("storage", "TMPFS-QUOTA-TRAP: %s sits on small tmpfs; staging > 2 MiB blocked",
                     tempRes_.path.c_str());
    }
}

bool Imx6Storage::canStageTempBytes(std::uint64_t bytes) const noexcept
{
    return io::allowTempStaging(inner_.paths().temp, bytes);
}

bool Imx6Storage::isPathReadOnlyOrLowSpace(const std::string& path, std::uint64_t minFreeBytes) noexcept
{
    if (path.empty())
        return false;
    struct statvfs s {};
    if (::statvfs(path.c_str(), &s) != 0)
        return errno == EROFS;
    if ((s.f_flag & ST_RDONLY) != 0)
        return true;
    const std::uint64_t blockSize =
        s.f_frsize > 0 ? static_cast<std::uint64_t>(s.f_frsize) : static_cast<std::uint64_t>(s.f_bsize);
    if (blockSize == 0)
        return false;
    const std::uint64_t bavail = static_cast<std::uint64_t>(s.f_bavail);
    const std::uint64_t avail = bavail > std::numeric_limits<std::uint64_t>::max() / blockSize
                                    ? std::numeric_limits<std::uint64_t>::max()
                                    : bavail * blockSize;
    return avail < minFreeBytes;
}

bool Imx6Storage::internalWritable() const noexcept
{
    if (isPathReadOnlyOrLowSpace(internal_, kMinInternalFreeBytes))
        return false;
    const auto data = inner_.paths().data;
    if (isInternalDataPath(data, internal_) && isPathReadOnlyOrLowSpace(data, kMinInternalFreeBytes))
        return false;
    return true;
}

std::vector<hal::Volume> Imx6Storage::volumes()
{
    auto all = inner_.volumes(); // acknowledges the change handle; its first entry is the data volume
    std::vector<hal::Volume> out;
    bool lowSpaceNow = false;
    if (! all.empty())
    {
        auto& dataVol = all.front();
        const std::uint64_t minBytes =
            isInternalDataPath(dataVol.mountPoint, internal_) ? kMinInternalFreeBytes : 0ULL;
        if (! dataVol.readOnly && isPathReadOnlyOrLowSpace(dataVol.mountPoint, minBytes))
        {
            dataVol.readOnly = true;
            if (minBytes > 0)
                lowSpaceNow = true;
        }
        out.push_back(std::move(dataVol));
    }
    const auto bootStick = base::os::environment("BOOTMENU_STICK");
    const std::string bootPath = bootStick ? *bootStick : std::string();
    for (auto& v : unitVolumes(mounts(), internal_, bootPath))
    {
        if (! v.system && ! bootPath.empty() && sameDevice(v.mountPoint, bootPath))
            v.system = true;
        if (v.id == "internal" && ! v.readOnly && isPathReadOnlyOrLowSpace(v.mountPoint, kMinInternalFreeBytes))
        {
            v.readOnly = true;
            lowSpaceNow = true;
        }
        out.push_back(std::move(v));
    }
    if (lowSpaceNow && ! lowSpaceWarned_)
    {
        lowSpaceWarned_ = true;
        APP_LOG_WARN("storage", "H-9: internal storage < 256 MiB free or read-only (%s); marking read-only",
                     internal_.c_str());
    }
    else if (! lowSpaceNow)
        lowSpaceWarned_ = false;
    return out;
}

base::Result<void> Imx6Storage::eject(const std::string& volumeId)
{
    using R = base::Result<void>;
    const auto bootStick = base::os::environment("BOOTMENU_STICK");
    const std::string bootPath = bootStick ? *bootStick : std::string();
    const auto vols = unitVolumes(mounts(), internal_, bootPath);
    const auto it = std::find_if(vols.begin(), vols.end(), [&](const hal::Volume& v) { return v.id == volumeId; });
    if (it == vols.end() || ! it->removable)
        return R::failure("Volume not found", volumeId);
    if (it->system || (! bootPath.empty() && sameDevice(it->mountPoint, bootPath)))
    {
        syncAll();
        return R::failure("Boot stick is in use (exit to bootmenu to remove)", it->mountPoint);
    }
    syncAll();
    if (::umount2(it->mountPoint.c_str(), 0) != 0)
    {
        const int e = errno;
        return R::failure(e == EBUSY ? "The volume is busy" : "The volume cannot be unmounted",
                          it->mountPoint + ": " + std::strerror(e));
    }
    APP_LOG_INFO("storage", "USB STOP: %s unmounted", it->mountPoint.c_str());
    return {};
}
} // namespace platform::imx6
