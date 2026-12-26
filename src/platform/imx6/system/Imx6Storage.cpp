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
StorageOps withDefaults(StorageOps ops)
{
    if (! ops.readMountInfo)
        ops.readMountInfo = &StorageOps::defaultReadMountInfo;
    if (! ops.statvfsFn)
        ops.statvfsFn = &StorageOps::defaultStatvfs;
    if (! ops.umountFn)
        ops.umountFn = &StorageOps::defaultUmount;
    if (! ops.syncFn)
        ops.syncFn = &StorageOps::defaultSync;
    if (! ops.getenvFn)
        ops.getenvFn = &StorageOps::defaultGetenv;
    if (ops.internalDisk.empty())
        ops.internalDisk = "/mnt/emmc";
    return ops;
}

// The boot menu's id for this program, when it is a plain folder name, else livesp16.
std::string appId(const StorageOps& ops)
{
    const auto id = ops.getenvFn("BOOTMENU_APP_ID");
    if (! id || id->empty() || *id == "." || *id == ".." || id->find('/') != std::string::npos)
        return "livesp16";
    return *id;
}

hal::StoragePaths unitPaths(const hal::PlatformSettings& settings, const io::TempPathResolution& tempRes,
                            const StorageOps& ops)
{
    hal::StoragePaths p;
    p.data = shared::setting(settings, "data_dir", "/root/data/" + appId(ops));
    p.config = p.data + "/config";
    p.cache = p.data + "/cache";
    p.logs = p.data + "/logs";
    p.temp = tempRes.path;
    p.shared = shared::setting(settings, "shared_dir", shared::unitSharedFolder(ops.getenvFn("BOOTMENU_STICK")));
    return p;
}

bool sameDevice(const std::string& a, const std::string& b) noexcept
{
    if (a.empty() || b.empty())
        return false;
    struct stat sa
    {
    };
    struct stat sb
    {
    };
    return ::stat(a.c_str(), &sa) == 0 && ::stat(b.c_str(), &sb) == 0 && sa.st_dev == sb.st_dev;
}

bool isInternalDataPath(const std::string& dataPath, const std::string& internalDisk, const StorageOps& ops) noexcept
{
    if (dataPath.empty())
        return false;
    if (sameDevice(dataPath, internalDisk))
        return true;
    try
    {
        const auto bootStick = ops.getenvFn("BOOTMENU_STICK");
        if (bootStick && ! bootStick->empty())
            return false;
    }
    catch (...)
    {
        return ! dataPath.starts_with("/media/");
    }
    return ! dataPath.starts_with("/media/");
}

std::string normalizeMount(const std::string& path)
{
    std::size_t end = path.size();
    while (end > 1 && path[end - 1] == '/')
        --end;
    return path.substr(0, end);
}

std::uint64_t mulSat(std::uint64_t a, std::uint64_t b) noexcept
{
    if (a == 0 || b == 0)
        return 0;
    if (a > std::numeric_limits<std::uint64_t>::max() / b)
        return std::numeric_limits<std::uint64_t>::max();
    return a * b;
}

bool isPathReadOnlyOrLowSpaceWith(const std::string& path, std::uint64_t minFreeBytes,
                                  const std::function<int(const char*, struct statvfs*)>& statvfsFn) noexcept
{
    if (path.empty())
        return false;
    struct statvfs s
    {
    };
    if (statvfsFn(path.c_str(), &s) != 0)
        return true;
    if ((s.f_flag & ST_RDONLY) != 0)
        return true;
    const std::uint64_t blockSize =
        s.f_frsize > 0 ? static_cast<std::uint64_t>(s.f_frsize) : static_cast<std::uint64_t>(s.f_bsize);
    if (blockSize == 0)
        return false;
    const std::uint64_t avail = mulSat(static_cast<std::uint64_t>(s.f_bavail), blockSize);
    return avail < minFreeBytes;
}
} // namespace

std::string StorageOps::defaultReadMountInfo()
{
    std::ifstream in("/proc/self/mountinfo");
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

int StorageOps::defaultStatvfs(const char* path, struct statvfs* out) noexcept
{
    return ::statvfs(path, out);
}

int StorageOps::defaultUmount(const char* target, int flags) noexcept
{
    return ::umount2(target, flags);
}

void StorageOps::defaultSync() noexcept
{
    ::sync();
}

std::optional<std::string> StorageOps::defaultGetenv(const char* name)
{
    return base::os::environment(name);
}

std::vector<hal::Volume> unitVolumes(const std::vector<sys::MountEntry>& mounts, const std::string& internalDisk,
                                     const std::string& bootStick)
{
    std::vector<hal::Volume> out;
    const std::string normalizedInternal = normalizeMount(internalDisk);
    const auto it =
        std::find_if(mounts.rbegin(), mounts.rend(), [&](const sys::MountEntry& m)
                     { return ! normalizedInternal.empty() && normalizeMount(m.mountPoint) == normalizedInternal; });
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

Imx6Storage::Imx6Storage(const hal::PlatformSettings& settings) : Imx6Storage(settings, StorageOps{}) {}

Imx6Storage::Imx6Storage(const hal::PlatformSettings& settings, StorageOps ops)
    : ops_(withDefaults(std::move(ops))),
      tempRes_(io::resolveUnitTempPath(shared::setting(settings, "temp_dir"), appId(ops_))),
      inner_(unitPaths(settings, tempRes_, ops_)),
      internal_(shared::setting(settings, "internal_disk", ops_.internalDisk))
{
    if (! tempRes_.dedicatedTmpfs && tempRes_.maxStagingBytes <= io::kMaxStockTmpStagingBytes)
    {
        APP_LOG_WARN("storage", "TMPFS-QUOTA-TRAP: %s sits on small tmpfs; staging > 2 MiB blocked",
                     tempRes_.path.c_str());
    }
}

bool Imx6Storage::canStageTempBytes(std::uint64_t bytes) const noexcept
{
    try
    {
        const std::string tempDir = inner_.paths().temp;
        if (tempDir.empty())
            return false;
        std::string cur = tempDir;
        struct statvfs vfs
        {
        };
        while (true)
        {
            errno = 0;
            if (ops_.statvfsFn(cur.c_str(), &vfs) == 0)
                break;
            if (errno != ENOENT && errno != ENOTDIR)
                return false;
            while (cur.size() > 1 && cur.back() == '/')
                cur.pop_back();
            const std::size_t slash = cur.rfind('/');
            if (slash == std::string::npos)
                return false;
            if (slash == 0)
            {
                if (cur == "/")
                    return false;
                cur = "/";
            }
            else
                cur.resize(slash);
        }
        if ((vfs.f_flag & ST_RDONLY) != 0)
            return false;
        const std::uint64_t blockSize =
            vfs.f_frsize > 0 ? static_cast<std::uint64_t>(vfs.f_frsize) : static_cast<std::uint64_t>(vfs.f_bsize);
        const std::uint64_t totalBytes = mulSat(static_cast<std::uint64_t>(vfs.f_blocks), blockSize);
        const std::uint64_t availBytes = mulSat(static_cast<std::uint64_t>(vfs.f_bavail), blockSize);
        if (availBytes < bytes)
            return false;
        if (bytes > io::kMaxStockTmpStagingBytes && totalBytes > 0 && totalBytes <= io::kStockTmpfsQuotaLimitBytes)
            return false;
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool Imx6Storage::isPathReadOnlyOrLowSpace(const std::string& path, std::uint64_t minFreeBytes) noexcept
{
    return isPathReadOnlyOrLowSpaceWith(path, minFreeBytes, &StorageOps::defaultStatvfs);
}

bool Imx6Storage::internalWritable() const noexcept
{
    if (isPathReadOnlyOrLowSpaceWith(internal_, kMinInternalFreeBytes, ops_.statvfsFn))
        return false;
    const auto data = inner_.paths().data;
    if (isInternalDataPath(data, internal_, ops_) &&
        isPathReadOnlyOrLowSpaceWith(data, kMinInternalFreeBytes, ops_.statvfsFn))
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
            isInternalDataPath(dataVol.mountPoint, internal_, ops_) ? kMinInternalFreeBytes : 0ULL;
        if (! dataVol.readOnly && isPathReadOnlyOrLowSpaceWith(dataVol.mountPoint, minBytes, ops_.statvfsFn))
        {
            dataVol.readOnly = true;
            if (minBytes > 0)
                lowSpaceNow = true;
        }
        out.push_back(std::move(dataVol));
    }
    const auto bootStick = ops_.getenvFn("BOOTMENU_STICK");
    const std::string bootPath = bootStick ? *bootStick : std::string();
    const auto parsedMounts = sys::parseMountInfo(ops_.readMountInfo());
    for (auto& v : unitVolumes(parsedMounts, internal_, bootPath))
    {
        if (! v.system && ! bootPath.empty() && sameDevice(v.mountPoint, bootPath))
            v.system = true;
        if (v.id == "internal" && ! v.readOnly &&
            isPathReadOnlyOrLowSpaceWith(v.mountPoint, kMinInternalFreeBytes, ops_.statvfsFn))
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
    const auto bootStick = ops_.getenvFn("BOOTMENU_STICK");
    const std::string bootPath = bootStick ? *bootStick : std::string();
    const auto vols = unitVolumes(sys::parseMountInfo(ops_.readMountInfo()), internal_, bootPath);
    const auto it = std::find_if(vols.begin(), vols.end(), [&](const hal::Volume& v) { return v.id == volumeId; });
    if (it == vols.end() || ! it->removable)
        return R::failure("Volume not found", volumeId);
    if (it->system || (! bootPath.empty() && sameDevice(it->mountPoint, bootPath)))
    {
        syncAll();
        return R::failure("Boot stick is in use (exit to bootmenu to remove)", it->mountPoint);
    }
    const std::string normMount = normalizeMount(it->mountPoint);
    const std::string normData = normalizeMount(inner_.paths().data);
    if (! normData.empty() && (normData == normMount || (normMount != "/" && normData.starts_with(normMount + "/")) ||
                               sameDevice(it->mountPoint, normData)))
    {
        syncAll();
        return R::failure("Active data volume is in use", it->mountPoint);
    }
    syncAll();
    if (ops_.umountFn(it->mountPoint.c_str(), 0) != 0)
    {
        const int e = errno;
        return R::failure(e == EBUSY ? "The volume is busy" : "The volume cannot be unmounted",
                          it->mountPoint + ": " + std::strerror(e));
    }
    APP_LOG_INFO("storage", "USB STOP: %s unmounted", it->mountPoint.c_str());
    return {};
}
} // namespace platform::imx6
