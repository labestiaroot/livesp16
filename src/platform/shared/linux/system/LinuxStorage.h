// Storage of a Linux machine (plan §13.2 "Storage"): the XDG directories (or the unit's paths), the data volume, and
// the removable volumes the desktop mounted (USB sticks, SD cards: udisks2 mounts them under /media/<user>/ or
// /run/media/<user>/; /mnt/<x> counts too), read from /proc/self/mountinfo. changeHandle() is readable once after
// every mount or unmount (the kernel's mountinfo poll, wrapped in an epoll handle so it works with readable-only
// pollers). USB STOP (eject) goes through udisks2 with its command-line client udisksctl when it is installed
// (unmount, then power the drive off) — the capability safeEject.
#pragma once

#include "hal/System.h"

#include <string>
#include <string_view>
#include <vector>

namespace platform::shared::linux_sys
{
struct MountEntry
{
    int major = 0, minor = 0;
    std::string mountPoint; // octal escapes (\040 …) decoded
    std::string options;    // per-mount options ("rw,nosuid,…")
    std::string fileSystem;
    std::string source;     // "/dev/sdb1"
};

// Pure (tested): the lines of /proc/self/mountinfo; the removable volumes among them.
std::vector<MountEntry> parseMountInfo(std::string_view text);
std::vector<hal::Volume> removableVolumes(const std::vector<MountEntry>& mounts,
                                          const std::vector<std::string>& mediaRoots = {"/media/", "/run/media/",
                                                                                        "/mnt/"});

class LinuxStorage final : public hal::Storage
{
public:
    explicit LinuxStorage(hal::StoragePaths paths);
    ~LinuxStorage() override;
    LinuxStorage(const LinuxStorage&) = delete;
    LinuxStorage& operator= (const LinuxStorage&) = delete;

    hal::StoragePaths paths() const override { return paths_; }
    // The data volume ("data") first, then the removable ones.
    std::vector<hal::Volume> volumes() override;
    int changeHandle() const noexcept override { return handle_; }
    base::Result<void> eject(const std::string& volumeId) override;
    void syncAll() noexcept override;

    // udisksctl was found (the platform's safeEject capability).
    bool canEject() const noexcept { return ! udisksctl_.empty(); }

private:
    hal::StoragePaths paths_;
    int mountInfo_ = -1, handle_ = -1;
    std::string udisksctl_;
};
} // namespace platform::shared::linux_sys
