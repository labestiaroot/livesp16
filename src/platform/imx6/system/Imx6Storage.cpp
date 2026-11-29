// The unit's storage (see Imx6Storage.h).
#include "platform/imx6/system/Imx6Storage.h"

#include "base/Log.h"
#include "base/os/Process.h"
#include "platform/shared/Settings.h"

#include <sys/mount.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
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

hal::StoragePaths unitPaths(const hal::PlatformSettings& settings)
{
    hal::StoragePaths p;
    p.data = shared::setting(settings, "data_dir", "/root/data/" + appId());
    p.config = p.data + "/config";
    p.cache = p.data + "/cache";
    p.logs = p.data + "/logs";
    p.temp = "/tmp/livesp16"; // tmpfs
    return p;
}

std::vector<sys::MountEntry> mounts()
{
    std::ifstream in("/proc/self/mountinfo");
    std::stringstream s;
    s << in.rdbuf();
    return sys::parseMountInfo(s.str());
}
} // namespace

std::vector<hal::Volume> unitVolumes(const std::vector<sys::MountEntry>& mounts, const std::string& internalDisk)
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
    for (auto& v : sys::removableVolumes(mounts, {"/media/"}))
        out.push_back(std::move(v));
    return out;
}

Imx6Storage::Imx6Storage(const hal::PlatformSettings& settings)
    : inner_(unitPaths(settings)), internal_(shared::setting(settings, "internal_disk", "/mnt/emmc"))
{
}

std::vector<hal::Volume> Imx6Storage::volumes()
{
    auto all = inner_.volumes(); // acknowledges the change handle; its first entry is the data volume
    std::vector<hal::Volume> out;
    if (! all.empty())
        out.push_back(std::move(all.front()));
    for (auto& v : unitVolumes(mounts(), internal_))
        out.push_back(std::move(v));
    return out;
}

base::Result<void> Imx6Storage::eject(const std::string& volumeId)
{
    using R = base::Result<void>;
    const auto vols = unitVolumes(mounts(), internal_);
    const auto it = std::find_if(vols.begin(), vols.end(), [&](const hal::Volume& v) { return v.id == volumeId; });
    if (it == vols.end() || ! it->removable)
        return R::failure("Volume not found", volumeId);
    if (const auto bootStick = base::os::environment("BOOTMENU_STICK");
        bootStick && ! bootStick->empty() && it->mountPoint == *bootStick)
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
