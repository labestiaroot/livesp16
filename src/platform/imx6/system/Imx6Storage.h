// The unit's storage (plan §13.1): the data volume /root/data (our directory there), the internal disk /mnt/emmc
// ("INTERNAL", the stock application's library; not removable) and the USB sticks the system mounts under /media
// (/media/usb1 …). The mount table and its change handle are the shared LinuxStorage's; USB STOP is a sync and an
// unmount here (no udisks on the unit).
//
// Settings: data_dir=<dir> (default /root/data/<id>), internal_disk=<dir> (default /mnt/emmc). <id> is the boot menu's
// id for the program file (BOOTMENU_APP_ID, its name on the stick without .bin/.elf/.app/.enc), else livesp16: the
// folder the menu creates in <stick>/<id>-data/, which it binds over /root/data (bootmenu docs/apps.md).
#pragma once

#include "hal/Platform.h"
#include "platform/imx6/io/TempPathPolicy.h"
#include "platform/shared/linux/system/LinuxStorage.h"

#include <sys/statvfs.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace platform::imx6
{
struct StorageOps
{
    static std::string defaultReadMountInfo();
    static int defaultStatvfs(const char* path, struct statvfs* out) noexcept;
    static int defaultUmount(const char* target, int flags) noexcept;
    static void defaultSync() noexcept;
    static std::optional<std::string> defaultGetenv(const char* name);

    std::function<std::string()> readMountInfo = &defaultReadMountInfo;
    std::function<int(const char*, struct statvfs*)> statvfsFn = &defaultStatvfs;
    std::function<int(const char*, int)> umountFn = &defaultUmount;
    std::function<void()> syncFn = &defaultSync;
    std::function<std::optional<std::string>(const char*)> getenvFn = &defaultGetenv;
    std::string internalDisk = "/mnt/emmc";
};

// Pure (tested): the volumes of the unit from its mount table (`bootStick`: BOOTMENU_STICK mount path, marked system).
std::vector<hal::Volume> unitVolumes(const std::vector<shared::linux_sys::MountEntry>& mounts,
                                     const std::string& internalDisk,
                                     const std::string& bootStick = {});

class Imx6Storage final : public hal::Storage
{
public:
    static constexpr std::uint64_t kMinInternalFreeBytes = 256ULL * 1024ULL * 1024ULL; // H-9: 256 MiB floor

    explicit Imx6Storage(const hal::PlatformSettings& settings);
    Imx6Storage(const hal::PlatformSettings& settings, StorageOps ops);
    hal::StoragePaths paths() const override { return inner_.paths(); }
    std::vector<hal::Volume> volumes() override;
    int changeHandle() const noexcept override { return inner_.changeHandle(); }
    base::Result<void> eject(const std::string& volumeId) override;
    void syncAll() noexcept override { ops_.syncFn(); }

    bool internalWritable() const noexcept;
    bool canStageTempBytes(std::uint64_t bytes) const noexcept;
    bool hasDedicatedTempFs() const noexcept { return tempRes_.dedicatedTmpfs; }
    static bool isPathReadOnlyOrLowSpace(const std::string& path,
                                         std::uint64_t minFreeBytes = kMinInternalFreeBytes) noexcept;

private:
    StorageOps ops_;
    io::TempPathResolution tempRes_;
    shared::linux_sys::LinuxStorage inner_;
    std::string internal_;
    bool lowSpaceWarned_ = false;
};
} // namespace platform::imx6
