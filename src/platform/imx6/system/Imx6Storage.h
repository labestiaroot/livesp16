// The unit's storage (plan §13.1): the data volume /root/data (our directory there), the internal disk /mnt/emmc
// ("INTERNAL", the stock application's library; not removable) and the USB sticks the system mounts under /media
// (/media/usb1 …). The mount table and its change handle are the shared LinuxStorage's; USB STOP is a sync and an
// unmount here (no udisks on the unit).
//
// Settings: data_dir=<dir> (default /root/data/<id>), internal_disk=<dir> (default /mnt/emmc). <id> is the boot menu's
// id for the program file (BOOTMENU_APP_ID, its name on the stick without .bin/.elf/.app/.enc), else livesp16: the
// folder the menu creates in <stick>/<id>-data/, which it binds over /root/data (github.com/freesp16/bootmenu,
// docs/apps.md).
#pragma once

#include "hal/Platform.h"
#include "platform/shared/linux/system/LinuxStorage.h"

#include <string>
#include <vector>

namespace platform::imx6
{
// Pure (tested): the volumes of the unit from its mount table.
std::vector<hal::Volume> unitVolumes(const std::vector<shared::linux_sys::MountEntry>& mounts,
                                     const std::string& internalDisk);

class Imx6Storage final : public hal::Storage
{
public:
    explicit Imx6Storage(const hal::PlatformSettings& settings);
    hal::StoragePaths paths() const override { return inner_.paths(); }
    std::vector<hal::Volume> volumes() override;
    int changeHandle() const noexcept override { return inner_.changeHandle(); }
    base::Result<void> eject(const std::string& volumeId) override;
    void syncAll() noexcept override { inner_.syncAll(); }

private:
    shared::linux_sys::LinuxStorage inner_;
    std::string internal_;
};
} // namespace platform::imx6
