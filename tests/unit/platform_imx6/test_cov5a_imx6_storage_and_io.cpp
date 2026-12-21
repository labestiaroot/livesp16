// COV-5A: the unit's storage policy and its device-independent I/O pieces.
// Every file lives under APP_ARTIFACT_DIR/cov5a; devices are adopted socket pairs, never opened from /dev.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1 // pipe2()/usleep() are GNU extensions under -std=c++20 (libstdc++ also sets this)
#endif

#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "hal/Platform.h"
#include "platform/imx6/io/CdcStrip.h"
#include "platform/imx6/io/CodecMap.h"
#include "platform/imx6/io/FbFlip.h"
#include "platform/imx6/io/SpiDevice.h"
#include "platform/imx6/io/StripCodec.h"
#include "platform/imx6/io/TouchCalibrationFile.h"
#include "platform/imx6/io/TouchDecoder.h"
#include "platform/imx6/io/UsbGadget.h"
#include "platform/imx6/system/Imx6Storage.h"

#include <catch_amalgamated.hpp>

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace pio = platform::imx6::io;
namespace psys = platform::shared::linux_sys;
using platform::imx6::Imx6Storage;
using platform::imx6::StorageOps;
using platform::imx6::unitVolumes;

namespace
{
namespace fs = std::filesystem;

constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;

// One tree per test under APP_ARTIFACT_DIR, removed at the end (also after a failed REQUIRE).
struct TempTree
{
    fs::path root;
    explicit TempTree(std::string_view name) : root(fs::path(APP_ARTIFACT_DIR) / "cov5a" / std::string(name))
    {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root, ec);
    }
    ~TempTree()
    {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    TempTree(const TempTree&) = delete;
    TempTree& operator=(const TempTree&) = delete;
    fs::path operator/(std::string_view part) const { return root / std::string(part); }
};

// The relative-path test runs with its tree as CWD, so nothing lands in the build tree.
struct CurrentPathGuard
{
    fs::path old = fs::current_path();
    explicit CurrentPathGuard(const fs::path& next) { fs::current_path(next); }
    ~CurrentPathGuard()
    {
        std::error_code ec;
        fs::current_path(old, ec);
    }
    CurrentPathGuard(const CurrentPathGuard&) = delete;
    CurrentPathGuard& operator=(const CurrentPathGuard&) = delete;
};

void writeText(const fs::path& path, std::string_view text)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    REQUIRE(out);
    out << text;
    out.flush();
    REQUIRE(out);
}

std::string readText(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// /proc/self/mountinfo line: id parent major:minor root mount-point options ... - fstype source super-options
std::string mountLine(int id, const std::string& mountPoint, const std::string& fileSystem,
                      const std::string& options = "rw,relatime", const std::string& source = "/dev/test")
{
    return std::to_string(id) + " 1 8:" + std::to_string(id) + " / " + mountPoint + " " + options + " - " + fileSystem +
           " " + source + " rw\n";
}

struct VfsConfig
{
    unsigned long frsize = 4096, bsize = 4096, blocks = 100000, bavail = 50000, flag = 0;
    int result = 0, error = 0;
};

VfsConfig healthyVfs() noexcept
{
    VfsConfig cfg;
    cfg.bavail = 100000; // 390 MiB: above the 256 MiB internal floor
    return cfg;
}

int serveVfs(const VfsConfig& cfg, struct statvfs* out) noexcept
{
    std::memset(out, 0, sizeof *out);
    out->f_frsize = cfg.frsize;
    out->f_bsize = cfg.bsize;
    out->f_blocks = cfg.blocks;
    out->f_bavail = cfg.bavail;
    out->f_flag = cfg.flag;
    if (cfg.result != 0)
        errno = cfg.error;
    return cfg.result;
}

hal::PlatformSettings storageSettings(const fs::path& root, const fs::path& internalDisk)
{
    return {{"data_dir", (root / "data").string()},
            {"temp_dir", (root / "tmp").string()},
            {"shared_dir", (root / "shared").string()},
            {"internal_disk", internalDisk.string()}};
}

void expectStage(const hal::PlatformSettings& settings, std::uint64_t bytes, bool expected, VfsConfig cfg = {})
{
    StorageOps ops;
    ops.readMountInfo = [] { return std::string(); };
    ops.statvfsFn = [cfg](const char*, struct statvfs* out) noexcept { return serveVfs(cfg, out); };
    Imx6Storage storage(settings, std::move(ops));
    CHECK(storage.canStageTempBytes(bytes) == expected);
}

void expectInternal(const hal::PlatformSettings& settings, StorageOps ops, bool expected)
{
    Imx6Storage storage(settings, std::move(ops));
    CHECK(storage.internalWritable() == expected);
}
} // namespace

TEST_CASE("cov5a storage: BOOTMENU_APP_ID is normalized to a plain folder name", "[cov5a][storage]")
{
    TempTree tree("appid");
    const std::array<std::pair<std::optional<std::string>, std::string>, 6> cases{
        {{std::string("myapp"), "myapp"},
         {std::string(""), "livesp16"},
         {std::string("."), "livesp16"},
         {std::string(".."), "livesp16"},
         {std::string("nested/app"), "livesp16"},
         {std::nullopt, "livesp16"}}};
    for (const auto& [appId, expected] : cases)
    {
        StorageOps ops;
        ops.getenvFn = [wantedId = appId](const char* name) -> std::optional<std::string>
        { return std::string_view(name) == "BOOTMENU_APP_ID" ? wantedId : std::nullopt; };
        // data_dir stays under APP_ARTIFACT_DIR; temp_dir is omitted on purpose to exercise appId normalization.
        const fs::path dataDir = tree / ("data-" + expected);
        const hal::PlatformSettings settings{{"data_dir", dataDir.string()},
                                             {"shared_dir", (tree / "shared").string()}};
        const fs::path guessedTemp = fs::path("/tmp") / expected;
        std::error_code probeEc;
        const bool tempExisted = fs::exists(guessedTemp, probeEc);
        std::string actualTemp;
        {
            Imx6Storage storage(settings, std::move(ops));
            CHECK(storage.paths().data == dataDir.string());
            CHECK(storage.paths().config == (dataDir / "config").string());
            CHECK(storage.paths().cache == (dataDir / "cache").string());
            CHECK(storage.paths().logs == (dataDir / "logs").string());
            actualTemp = storage.paths().temp;
            CHECK(fs::path(actualTemp).filename().string() == expected);
        }
        if (! tempExisted) // remove the /tmp folder the constructor made, only when this test created it
        {
            std::error_code cleanupEc;
            fs::remove_all(guessedTemp, cleanupEc);
            if (! actualTemp.empty() && fs::path(actualTemp) != guessedTemp &&
                fs::path(actualTemp).string().starts_with("/tmp/"))
                fs::remove_all(actualTemp, cleanupEc);
        }
    }
}

TEST_CASE("cov5a storage: null StorageOps fields fall back to the defaults", "[cov5a][storage]")
{
    TempTree tree("defaults");
    StorageOps ops;
    ops.readMountInfo = nullptr;
    ops.statvfsFn = nullptr;
    ops.umountFn = nullptr;
    ops.syncFn = nullptr;
    ops.getenvFn = nullptr;
    ops.internalDisk.clear();
    const hal::PlatformSettings settings{{"data_dir", (tree / "data").string()},
                                         {"temp_dir", (tree / "tmp").string()},
                                         {"shared_dir", (tree / "shared").string()}};
    Imx6Storage storage(settings, std::move(ops));
    storage.syncAll(); // the default ::sync()
    CHECK(storage.changeHandle() >= 0);
    CHECK(storage.canStageTempBytes(0));    // the default statvfs()
    const auto volumes = storage.volumes(); // the default mountinfo reader
    REQUIRE(! volumes.empty());
    CHECK(volumes.front().id == "data");
    CHECK_FALSE(storage.eject("cov5a-no-such-volume").ok());
}

TEST_CASE("cov5a storage: paths, syncAll and changeHandle come from the seams", "[cov5a][storage]")
{
    TempTree tree("paths");
    int syncs = 0;
    StorageOps ops;
    ops.syncFn = [&syncs] { ++syncs; };
    ops.getenvFn = [](const char* name) -> std::optional<std::string>
    { return std::string_view(name) == "BOOTMENU_STICK" ? std::optional<std::string>("/media/usb1") : std::nullopt; };
    ops.readMountInfo = [] { return std::string(); };
    const hal::PlatformSettings settings{{"data_dir", (tree / "data").string()}, {"temp_dir", (tree / "tmp").string()}};
    Imx6Storage storage(settings, std::move(ops));
    CHECK(storage.paths().data == (tree / "data").string());
    CHECK(storage.paths().temp == (tree / "tmp").string());
    CHECK(storage.paths().shared == "/media/usb1"); // unitSharedFolder(BOOTMENU_STICK)
    storage.syncAll();
    storage.syncAll();
    CHECK(syncs == 2);
    CHECK(storage.changeHandle() >= 0);
    CHECK(storage.changeHandle() == storage.changeHandle());
}

TEST_CASE("cov5a storage: canStageTempBytes sizes, flags, quota, overflow and the ENOENT walk", "[cov5a][storage]")
{
    TempTree tree("stage");
    const hal::PlatformSettings settings{{"data_dir", (tree / "data").string()}, {"temp_dir", (tree / "tmp").string()}};
    expectStage(settings, 0, true);           // zero always fits
    expectStage(settings, 1 * kMiB, true);    // fits
    expectStage(settings, 250 * kMiB, false); // over the 195 MiB available
    VfsConfig cfg;
    cfg.flag = ST_RDONLY;
    expectStage(settings, 1, false, cfg);
    cfg = {};
    cfg.result = -1;
    cfg.error = EIO;
    expectStage(settings, 1, false, cfg);
    cfg = {};
    cfg.frsize = 0;
    cfg.bsize = 0; // no usable block size: only zero bytes fit
    expectStage(settings, 0, true, cfg);
    expectStage(settings, 1, false, cfg);
    cfg = {};
    cfg.frsize = 0; // falls back to f_bsize
    cfg.blocks = 0; // totalBytes == 0: the quota trap cannot apply
    cfg.bavail = 2000;
    expectStage(settings, 4 * kMiB, true, cfg);
    cfg = {};
    cfg.blocks = 2048; // 8 MiB total: the stock-tmpfs quota trap
    cfg.bavail = 10000;
    expectStage(settings, 2 * kMiB, true); // exactly the cap is allowed
    expectStage(settings, 3 * kMiB, false, cfg);
    cfg.blocks = 8192; // 32 MiB total: a dedicated-sized filesystem
    expectStage(settings, 3 * kMiB, true, cfg);
    cfg = {};
    cfg.frsize = cfg.bsize = cfg.blocks = cfg.bavail = std::numeric_limits<unsigned long>::max();
    expectStage(settings, 1ULL << 60, true, cfg); // saturated multiplication stays above the trap

    // The ENOENT/ENOTDIR walk: up one component at a time, then stop at "/".
    const auto base = tree / "walk";
    const auto missing = base / "a" / "b" / "c";
    std::vector<std::string> calls;
    StorageOps ops;
    ops.readMountInfo = [] { return std::string(); };
    ops.statvfsFn = [&calls, base](const char* path, struct statvfs* out) noexcept -> int
    {
        calls.emplace_back(path);
        if (fs::path(path) == base / "a")
        {
            VfsConfig ok;
            return serveVfs(ok, out);
        }
        errno = ENOENT;
        return -1;
    };
    const hal::PlatformSettings walkSettings{{"data_dir", (tree / "data").string()}, {"temp_dir", missing.string()}};
    expectStage(walkSettings, 1, true, {});
    // (the helper above uses its own stub, so run the walking one through the real object)
    {
        Imx6Storage storage(walkSettings, ops);
        CHECK(storage.canStageTempBytes(1));
    }
    CHECK(calls.size() >= 3u);
    CHECK(calls[0] == missing.string());
}

TEST_CASE("cov5a storage: canStageTempBytes ENOTDIR, root stop, relative paths, EIO and a thrown probe",
          "[cov5a][storage]")
{
    TempTree tree("stage-more");
    StorageOps ops;
    ops.readMountInfo = [] { return std::string(); };
    const auto base = tree / "walk";
    std::error_code ec;
    fs::create_directories(base, ec);
    writeText(base / "file", "x");
    std::vector<std::string> calls;
    ops.statvfsFn = [&calls, base](const char* path, struct statvfs* out) noexcept -> int
    {
        calls.emplace_back(path);
        if (fs::path(path) == base / "file")
        {
            VfsConfig ok;
            return serveVfs(ok, out);
        }
        errno = ENOTDIR;
        return -1;
    };
    const hal::PlatformSettings settings2{{"data_dir", (tree / "data2").string()},
                                          {"temp_dir", (base / "file" / "child").string()}};
    {
        Imx6Storage storage(settings2, ops);
        CHECK(storage.canStageTempBytes(1));
    }
    REQUIRE(calls.size() == 2u);
    CHECK(calls[1] == (base / "file").string());

    calls.clear();
    ops.statvfsFn = [&calls](const char* path, struct statvfs* out) noexcept -> int
    {
        (void)out;
        calls.emplace_back(path);
        errno = ENOENT;
        return -1;
    };
    const hal::PlatformSettings settings3{{"data_dir", (tree / "data3").string()},
                                          {"temp_dir", (tree / "rootstop").string()}};
    {
        Imx6Storage storage(settings3, ops);
        CHECK_FALSE(storage.canStageTempBytes(1));
    }
    REQUIRE(! calls.empty());
    CHECK(calls.back() == "/");

    {
        // Relative path: CWD is the test tree, so the constructor's directory creation never touches the build tree.
        CurrentPathGuard cwdGuard(tree.root);
        const fs::path relative = fs::path("relative-tmp");
        StorageOps relOps;
        relOps.readMountInfo = [] { return std::string(); };
        relOps.statvfsFn = [](const char*, struct statvfs* out) noexcept
        {
            VfsConfig ok;
            return serveVfs(ok, out);
        };
        const hal::PlatformSettings settings{{"data_dir", (tree / "data").string()}, {"temp_dir", relative.string()}};
        Imx6Storage storage(settings, relOps);
        CHECK_FALSE(relative.is_absolute());
        CHECK(storage.canStageTempBytes(1));
    }
    {
        StorageOps errOps;
        errOps.readMountInfo = [] { return std::string(); };
        errOps.statvfsFn = [](const char*, struct statvfs*) noexcept -> int
        {
            errno = EIO;
            return -1;
        };
        const hal::PlatformSettings settings{{"data_dir", (tree / "data").string()},
                                             {"temp_dir", (tree / "tmp").string()}};
        Imx6Storage storage(settings, errOps);
        CHECK_FALSE(storage.canStageTempBytes(1));
    }
    {
        StorageOps throwOps;
        throwOps.readMountInfo = [] { return std::string(); };
        throwOps.statvfsFn = [](const char*, struct statvfs*) -> int { throw std::runtime_error("probe"); };
        const hal::PlatformSettings settings{{"data_dir", (tree / "data").string()},
                                             {"temp_dir", (tree / "tmp").string()}};
        Imx6Storage storage(settings, throwOps);
        CHECK_FALSE(storage.canStageTempBytes(1));
    }
}

TEST_CASE("cov5a storage: internalWritable floor, read-only, errors, block size and stick interactions",
          "[cov5a][storage]")
{
    TempTree tree("internal");
    const auto internal = tree / "internal";
    const auto data = tree / "data";
    std::error_code ec;
    fs::create_directories(internal, ec);
    fs::create_directories(data, ec);
    const hal::PlatformSettings settings = storageSettings(tree.root, internal);
    StorageOps ops;
    ops.readMountInfo = [] { return std::string(); };
    const auto healthy = [](const char*, struct statvfs* out) noexcept { return serveVfs(healthyVfs(), out); };
    ops.statvfsFn = healthy;
    expectInternal(settings, ops, true);
    ops.statvfsFn = [internal](const char* path, struct statvfs* out) noexcept
    {
        VfsConfig cfg = healthyVfs();
        if (internal.string() == path)
            cfg.bavail = 10; // below the 256 MiB floor
        return serveVfs(cfg, out);
    };
    expectInternal(settings, ops, false);
    ops.statvfsFn = [](const char*, struct statvfs* out) noexcept
    {
        VfsConfig cfg = healthyVfs();
        cfg.flag = ST_RDONLY;
        return serveVfs(cfg, out);
    };
    expectInternal(settings, ops, false);
    ops.statvfsFn = [](const char*, struct statvfs*) noexcept -> int
    {
        errno = EROFS;
        return -1;
    };
    expectInternal(settings, ops, false);
    ops.statvfsFn = [](const char*, struct statvfs*) noexcept -> int
    {
        errno = ENOENT;
        return -1;
    };
    expectInternal(settings, ops, false);
    ops.statvfsFn = [](const char*, struct statvfs*) noexcept -> int
    {
        errno = EIO;
        return -1;
    };
    expectInternal(settings, ops, false);
    ops.statvfsFn = [](const char*, struct statvfs* out) noexcept
    {
        VfsConfig cfg;
        cfg.frsize = 0;
        cfg.bsize = 0;
        return serveVfs(cfg, out);
    };
    expectInternal(settings, ops, true); // an unusable block size is not "low space"

    // data and internal on one device: the low data path is internal and refuses.
    const auto lowData = [data](const char* path, struct statvfs* out) noexcept
    {
        VfsConfig cfg = healthyVfs();
        if (data.string() == path)
            cfg.bavail = 10;
        return serveVfs(cfg, out);
    };
    ops.statvfsFn = lowData;
    ops.getenvFn = [](const char*) -> std::optional<std::string> { return std::nullopt; };
    expectInternal(settings, ops, false);
    // A nonexistent internal disk plus a boot stick: the data path is not internal, so it passes.
    const hal::PlatformSettings elsewhere = storageSettings(tree.root, tree / "not-there");
    ops.getenvFn = [](const char* name) -> std::optional<std::string>
    { return std::string_view(name) == "BOOTMENU_STICK" ? std::optional<std::string>("/media/usb1") : std::nullopt; };
    expectInternal(elsewhere, ops, true);
    // No stick: the data path is under neither /media nor another device, so it is internal again.
    ops.getenvFn = [](const char*) -> std::optional<std::string> { return std::nullopt; };
    expectInternal(elsewhere, ops, false);
    // A throwing getenv is swallowed and treated like no stick.
    bool armThrow = false;
    ops.getenvFn = [&armThrow](const char*) -> std::optional<std::string>
    {
        if (armThrow)
            throw std::runtime_error("env");
        return std::nullopt;
    };
    {
        Imx6Storage storage(elsewhere, ops);
        armThrow = true;
        CHECK_FALSE(storage.internalWritable());
    }
}

TEST_CASE("cov5a storage: isPathReadOnlyOrLowSpace is the static default-statvfs check", "[cov5a][storage]")
{
    TempTree tree("static-space");
    CHECK_FALSE(Imx6Storage::isPathReadOnlyOrLowSpace(tree.root.string(), 0));
    CHECK(Imx6Storage::isPathReadOnlyOrLowSpace(tree.root.string(), std::numeric_limits<std::uint64_t>::max()));
    CHECK_FALSE(Imx6Storage::isPathReadOnlyOrLowSpace(""));
    CHECK(Imx6Storage::isPathReadOnlyOrLowSpace((tree / "missing").string()));
}

TEST_CASE("cov5a storage: volumes normalize mounts, keep the latest and toggle the low-space marking",
          "[cov5a][storage]")
{
    std::vector<psys::MountEntry> mounts;
    mounts.push_back(psys::MountEntry{0, 0, "/mnt/emmc/", "rw", "ext2", "/dev/old"});
    mounts.push_back(psys::MountEntry{0, 0, "/mnt/emmc", "rw", "ext4", "/dev/emmc"});
    mounts.push_back(psys::MountEntry{0, 0, "/media/usb1", "rw", "vfat", "/dev/sdb1"});
    mounts.push_back(psys::MountEntry{0, 0, "/media/usb1", "rw", "exfat", "/dev/sdb2"});
    mounts.push_back(psys::MountEntry{0, 0, "/media/usb2", "ro", "vfat", "/dev/sdb3"});
    mounts.push_back(psys::MountEntry{0, 0, "/media/usb3", "rw", "squashfs", "/dev/sdb4"}); // not a storage fs
    const auto volumes = unitVolumes(mounts, "/mnt/emmc/", "/media/usb1/");
    REQUIRE(volumes.size() == 3u);
    CHECK(volumes[0].id == "internal");
    CHECK(volumes[0].mountPoint == "/mnt/emmc");
    CHECK(volumes[0].fileSystem == "ext4"); // the latest mount wins
    CHECK_FALSE(volumes[0].removable);
    CHECK_FALSE(volumes[0].readOnly);
    CHECK(volumes[1].mountPoint == "/media/usb1");
    CHECK(volumes[1].fileSystem == "exfat");
    CHECK(volumes[1].system);
    CHECK(volumes[2].mountPoint == "/media/usb2");
    CHECK(volumes[2].readOnly);
    CHECK_FALSE(volumes[2].system);
    const auto noBoot = unitVolumes(mounts, "/mnt/emmc", ""); // no boot stick: nothing is system
    REQUIRE(noBoot.size() == 3u);
    CHECK_FALSE(noBoot[1].system);
    CHECK_FALSE(noBoot[2].system);

    // The live volumes(): the seam mount table, the data volume first, and the low-space marking resetting.
    TempTree tree("volumes");
    const auto internal = tree / "internal";
    int lows = 0;
    StorageOps ops;
    ops.getenvFn = [](const char*) -> std::optional<std::string> { return std::nullopt; };
    ops.readMountInfo = [internal]
    {
        return mountLine(10, internal.string(), "ext4") + mountLine(20, "/media/cov5a-usb1", "vfat") +
               std::string("garbage line without fields\n") + mountLine(21, "/media/cov5a-usb2", "vfat", "ro");
    };
    ops.statvfsFn = [internal, &lows](const char* path, struct statvfs* out) noexcept
    {
        VfsConfig cfg = healthyVfs();
        if (internal.string() == path && lows == 0)
            cfg.bavail = 10; // first pass: internal below the floor
        return serveVfs(cfg, out);
    };
    Imx6Storage storage(storageSettings(tree.root, internal), std::move(ops));
    const auto first = storage.volumes();
    const auto find = [](const std::vector<hal::Volume>& list, const std::string& mount)
    { return std::find_if(list.begin(), list.end(), [&](const hal::Volume& v) { return v.mountPoint == mount; }); };
    REQUIRE(! first.empty());
    CHECK(first.front().id == "data");
    CHECK_FALSE(first.front().readOnly); // the data volume has room
    const auto internalIt = find(first, internal.string());
    REQUIRE(internalIt != first.end());
    CHECK(internalIt->readOnly); // marked by the low-space pass
    const auto usb1 = find(first, "/media/cov5a-usb1");
    REQUIRE(usb1 != first.end());
    CHECK(usb1->removable);
    CHECK_FALSE(usb1->readOnly);
    const auto usb2 = find(first, "/media/cov5a-usb2");
    REQUIRE(usb2 != first.end());
    CHECK(usb2->readOnly); // the mount's own ro option
    ++lows;
    const auto second = storage.volumes();
    const auto internalAgain = find(second, internal.string());
    REQUIRE(internalAgain != second.end());
    CHECK_FALSE(internalAgain->readOnly); // healthy again: the warning state resets
}

TEST_CASE("cov5a storage: eject guards, sibling prefix, active data volume and unmount errors", "[cov5a][storage]")
{
    TempTree tree("eject");
    {
        int syncs = 0;
        int unmounts = 0;
        StorageOps ops;
        ops.syncFn = [&syncs] { ++syncs; };
        ops.umountFn = [&unmounts](const char*, int) noexcept
        {
            ++unmounts;
            return 0;
        };
        ops.getenvFn = [](const char* name) -> std::optional<std::string>
        {
            return std::string_view(name) == "BOOTMENU_STICK" ? std::optional<std::string>("/media/usb1/")
                                                              : std::nullopt; // trailing slash: normalized
        };
        ops.readMountInfo = []
        {
            return mountLine(10, "/mnt/emmc", "ext4") + mountLine(20, "/media/usb1", "vfat") +
                   mountLine(21, "/media/usb20", "vfat");
        };
        Imx6Storage storage(storageSettings(tree.root, "/mnt/emmc"), ops);
        CHECK_FALSE(storage.eject("").ok());
        CHECK_FALSE(storage.eject("does-not-exist").ok());
        CHECK_FALSE(storage.eject("internal").ok());
        const auto boot = storage.eject("media:/media/usb1");
        CHECK_FALSE(boot.ok());
        CHECK(boot.error().message.find("Boot stick") != std::string::npos);
        CHECK(unmounts == 0);
        CHECK(syncs == 1);
    }
    {
        int unmounts = 0;
        std::string unmountedAt;
        int unmountFlags = -1;
        StorageOps ops;
        ops.syncFn = [] {};
        ops.umountFn = [&unmounts, &unmountedAt, &unmountFlags](const char* target, int flags) noexcept
        {
            ++unmounts;
            unmountedAt = target;
            unmountFlags = flags;
            return 0;
        };
        ops.getenvFn = [](const char*) -> std::optional<std::string> { return std::nullopt; };
        ops.readMountInfo = [] { return mountLine(21, "/media/usb20", "vfat"); };
        // data_dir is /media/usb2/app: /media/usb20 is not that volume (no naive prefix match).
        const hal::PlatformSettings settings{{"data_dir", "/media/usb2/app"},
                                             {"temp_dir", (tree / "tmp").string()},
                                             {"shared_dir", (tree / "shared").string()},
                                             {"internal_disk", "/mnt/emmc"}};
        Imx6Storage storage(settings, ops);
        CHECK(storage.eject("media:/media/usb20").ok());
        CHECK(unmounts == 1);
        CHECK(unmountedAt == "/media/usb20");
        CHECK(unmountFlags == 0);
    }
    if (::geteuid() != 0) // as root the /media/usb2 data dir could really be created on the host
    {
        int unmounts = 0;
        StorageOps ops;
        ops.syncFn = [] {};
        ops.umountFn = [&unmounts](const char*, int) noexcept
        {
            ++unmounts;
            return 0;
        };
        ops.getenvFn = [](const char*) -> std::optional<std::string> { return std::nullopt; };
        // removableVolumes requires a mount point starting with /media/; the data dir is on /media/usb2.
        ops.readMountInfo = [] { return mountLine(30, "/media/usb2", "vfat"); };
        const hal::PlatformSettings settings{{"data_dir", "/media/usb2/app"},
                                             {"temp_dir", (tree / "tmp").string()},
                                             {"shared_dir", (tree / "shared").string()},
                                             {"internal_disk", "/mnt/emmc"}};
        Imx6Storage storage(settings, ops);
        const auto result = storage.eject("media:/media/usb2");
        CHECK_FALSE(result.ok());
        CHECK(result.error().message.find("Active data") != std::string::npos);
        CHECK(unmounts == 0);
    }
    {
        int syncs = 0;
        int unmounts = 0;
        int err = 0;
        StorageOps ops;
        ops.syncFn = [&syncs] { ++syncs; };
        ops.umountFn = [&unmounts, &err](const char*, int) noexcept
        {
            ++unmounts;
            if (err == 0)
                return 0;
            errno = err;
            return -1;
        };
        ops.getenvFn = [](const char*) -> std::optional<std::string> { return std::nullopt; };
        ops.readMountInfo = [] { return mountLine(40, "/media/cov5a-run", "vfat"); };
        Imx6Storage storage(storageSettings(tree.root, tree / "internal"), ops);
        err = EBUSY;
        const auto busy = storage.eject("media:/media/cov5a-run");
        CHECK_FALSE(busy.ok());
        CHECK(busy.error().message.find("busy") != std::string::npos);
        err = EPERM;
        const auto refused = storage.eject("media:/media/cov5a-run");
        CHECK_FALSE(refused.ok());
        CHECK(refused.error().message.find("cannot be unmounted") != std::string::npos);
        err = 0;
        CHECK(storage.eject("media:/media/cov5a-run").ok());
        CHECK(unmounts == 3);
        CHECK(syncs == 3);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// UsbGadget / runCommand
// ---------------------------------------------------------------------------------------------------------------

namespace
{
int okIoctl(int, unsigned long, void*) noexcept
{
    return 0;
}

std::atomic<int> gUsr1Hits{0};
void countUsr1(int)
{
    gUsr1Hits.fetch_add(1, std::memory_order_relaxed);
}

// Installs SIGUSR1 without SA_RESTART for the block and restores the old action afterwards.
class SignalActionGuard
{
public:
    SignalActionGuard(int signo, void (*handler)(int)) : signo_(signo)
    {
        struct sigaction action
        {
        };
        action.sa_handler = handler;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0; // no SA_RESTART: waitpid and sleeps must see EINTR
        installed_ = (::sigaction(signo, &action, &old_) == 0);
    }
    ~SignalActionGuard()
    {
        if (! installed_)
            return;
        // Ignore first so a still-pending instance cannot run the default action after the restore.
        struct sigaction ignore
        {
        };
        ignore.sa_handler = SIG_IGN;
        sigemptyset(&ignore.sa_mask);
        ::sigaction(signo_, &ignore, nullptr);
        ::sigaction(signo_, &old_, nullptr);
    }
    SignalActionGuard(const SignalActionGuard&) = delete;
    SignalActionGuard& operator=(const SignalActionGuard&) = delete;
    bool installed() const noexcept { return installed_; }

private:
    int signo_;
    struct sigaction old_
    {
    };
    bool installed_ = false;
};

std::thread startUsr1Storm(pthread_t target, std::atomic<bool>& stop)
{
    return std::thread(
        [target, &stop]
        {
            while (! stop.load(std::memory_order_relaxed))
            {
                ::pthread_kill(target, SIGUSR1);
                ::usleep(1000);
            }
        });
}
} // namespace

TEST_CASE("cov5a usb: probeUsbGadget, usbHostConfigured and the usbGadgetCommand matrix", "[cov5a][usb]")
{
    using M = hal::UsbDeviceMode;
    TempTree tree("usb");
    const std::string sysModules = (tree / "sysmod").string();
    std::error_code ec;
    fs::create_directories(sysModules, ec);
    CHECK(pio::probeUsbGadget(sysModules) == M::Unavailable);
    fs::create_directories(fs::path(sysModules) / "g_mass_storage2", ec);
    CHECK(pio::probeUsbGadget(sysModules) == M::MassStorage);
    fs::create_directories(fs::path(sysModules) / "g_midi2", ec);
    CHECK(pio::probeUsbGadget(sysModules) == M::Midi); // midi priority
    fs::remove_all(fs::path(sysModules) / "g_mass_storage2", ec);
    CHECK(pio::probeUsbGadget(sysModules) == M::Midi);

    const std::string udc = (tree / "udc").string();
    CHECK_FALSE(pio::usbHostConfigured(udc)); // missing
    writeText(fs::path(udc) / "ctrl" / "state", "suspended\n");
    CHECK_FALSE(pio::usbHostConfigured(udc));                       // suspended
    writeText(fs::path(udc) / ".hidden" / "state", "configured\n"); // dot entries are ignored
    CHECK_FALSE(pio::usbHostConfigured(udc));
    writeText(fs::path(udc) / "ctrl" / "state", "configured\n");
    CHECK(pio::usbHostConfigured(udc)); // configured

    // The full matrix: no-op for equal modes and for an unavailable target; otherwise the script, or modprobe
    // for plain MIDI from nothing.
    const std::array<M, 3> modes{M::Midi, M::MassStorage, M::Unavailable};
    for (const M want : modes)
        for (const M now : modes)
            for (const bool scriptPresent : {false, true})
            {
                std::vector<std::string> expected;
                if (want != now && want != M::Unavailable)
                {
                    if (scriptPresent)
                        expected = {pio::kUsbGadgetScript, want == M::Midi ? "midi" : "mass_storage", "probe"};
                    else if (want == M::Midi && now == M::Unavailable)
                        expected = {"modprobe", "g_midi2"};
                }
                CHECK(pio::usbGadgetCommand(want, now, scriptPresent) == expected);
            }
}

TEST_CASE("cov5a usb: runCommand empty argv, cwd nullptr, signals, close-on-exec and EINTR resilience", "[cov5a][usb]")
{
    CHECK(pio::runCommand({}, nullptr, 100) == -1);
    CHECK(pio::runCommand({"/bin/sh", "-c", "exit 0"}, nullptr, 1000) == 0);
    CHECK(pio::runCommand({"/bin/sh", "-c", "kill -TERM $$"}, nullptr, 1000) == -1);

    // Close-on-exec above fd 2: a pipe2() without O_CLOEXEC duplicated high must not survive the spawn.
    {
        int pipeFds[2] = {-1, -1};
        REQUIRE(::pipe2(pipeFds, 0) == 0); // deliberately no O_CLOEXEC
        constexpr int kHighFd = 97;
        REQUIRE(::dup2(pipeFds[1], kHighFd) == kHighFd);
        ::close(pipeFds[0]);
        ::close(pipeFds[1]);
        REQUIRE(::fcntl(kHighFd, F_GETFD) != -1);
        const int rc = pio::runCommand({"/bin/sh", "-c", "echo x >&" + std::to_string(kHighFd)}, nullptr, 1000);
        CHECK(rc != 0);                         // the child cannot write to the fd
        CHECK(::fcntl(kHighFd, F_GETFD) != -1); // the parent's copy stays open
        ::close(kHighFd);
    }

    // SIGUSR1 storm without SA_RESTART: a normal exit is still observed through the EINTR retries.
    {
        gUsr1Hits.store(0, std::memory_order_relaxed);
        SignalActionGuard guard(SIGUSR1, &countUsr1);
        REQUIRE(guard.installed());
        const pthread_t target = ::pthread_self();
        std::atomic<bool> stop{false};
        std::thread sender = startUsr1Storm(target, stop);
        const int rc = pio::runCommand({"/bin/sh", "-c", "sleep 0.05; exit 9"}, nullptr, 2000);
        stop.store(true, std::memory_order_relaxed);
        sender.join();
        CHECK(rc == 9);
        CHECK(gUsr1Hits.load(std::memory_order_relaxed) > 0);
    }

    // The same storm on the timeout path: -1, and the handler really ran.
    {
        gUsr1Hits.store(0, std::memory_order_relaxed);
        SignalActionGuard guard(SIGUSR1, &countUsr1);
        REQUIRE(guard.installed());
        const pthread_t target = ::pthread_self();
        std::atomic<bool> stop{false};
        std::thread sender = startUsr1Storm(target, stop);
        const int rc = pio::runCommand({"/bin/sh", "-c", "sleep 5"}, nullptr, 100);
        stop.store(true, std::memory_order_relaxed);
        sender.join();
        CHECK(rc == -1);
        CHECK(gUsr1Hits.load(std::memory_order_relaxed) > 0);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// CdcStrip / SpiDevice
// ---------------------------------------------------------------------------------------------------------------

namespace
{
std::array<std::uint8_t, 4> stripFrame(int position, bool contact)
{
    // Decode: value = (0x7f - b0) | (b1 << 8); position = value & 0x7f; contact = bit 15.
    const unsigned word = static_cast<unsigned>(position & 0x7f) | (contact ? 0x8000u : 0u);
    std::array<std::uint8_t, 4> frame{};
    frame[0] = static_cast<std::uint8_t>((0x7f - static_cast<int>(word & 0xffu)) & 0xff);
    frame[1] = static_cast<std::uint8_t>((word >> 8) & 0xffu);
    return frame;
}

std::int64_t processCpuTimeNs()
{
    struct timespec ts
    {
    };
    if (::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0)
        return 0;
    return static_cast<std::int64_t>(ts.tv_sec) * 1'000'000'000LL + static_cast<std::int64_t>(ts.tv_nsec);
}

struct CapturedTransfer
{
    bool seen = false;
    pio::SpiTransfer transfer{};
};
CapturedTransfer gCapturedTransfer;

int captureIoctl(int, unsigned long request, void* arg) noexcept
{
    if (request == pio::kReqTransfer && arg != nullptr)
    {
        gCapturedTransfer.seen = true;
        std::memcpy(&gCapturedTransfer.transfer, arg, sizeof(gCapturedTransfer.transfer));
    }
    return 0;
}
} // namespace

TEST_CASE("cov5a cdc: open failure propagates and start is idempotent", "[cov5a][cdc]")
{
    TempTree tree("cdc");
    const auto map = base::threads::desktopThreadMap();
    pio::CdcStrip missing(map, (tree / "missing-spi").string());
    CHECK_FALSE(missing.start().ok());

    int fds[2] = {-1, -1};
    REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
    pio::CdcStrip strip(map, "cov5a-strip", &okIoctl, fds[0]);
    REQUIRE(strip.start().ok());
    CHECK(strip.start().ok()); // already running: a no-op
    strip.stop();
    ::close(fds[1]);
}

TEST_CASE("cov5a cdc: POLLHUP without POLLIN backs off instead of spinning", "[cov5a][cdc]")
{
    int fds[2] = {-1, -1};
    REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
    const auto map = base::threads::desktopThreadMap();
    pio::CdcStrip strip(map, "cov5a-strip", &okIoctl, fds[0]);
    REQUIRE(strip.start().ok());
    ::close(fds[1]); // peer gone: poll reports the hangup
    const std::int64_t cpuStart = processCpuTimeNs();
    ::usleep(80000);
    const std::int64_t cpuEnd = processCpuTimeNs();
    strip.stop();
    CHECK((cpuEnd - cpuStart) / 1'000'000 < 50); // the 10 ms backoff sleeps, it does not spin
}

TEST_CASE("cov5a cdc: runt handling and the frame counter", "[cov5a][cdc]")
{
    // A 2-byte runt followed by the hangup: no frame is counted.
    {
        int fds[2] = {-1, -1};
        REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
        const auto map = base::threads::desktopThreadMap();
        pio::CdcStrip strip(map, "cov5a-strip", &okIoctl, fds[0]);
        REQUIRE(strip.start().ok());
        const std::array<std::uint8_t, 2> runt{{0x01, 0x02}};
        REQUIRE(::send(fds[1], runt.data(), runt.size(), 0) == 2);
        ::close(fds[1]); // POLLIN|POLLHUP with a short read
        ::usleep(30000);
        strip.stop();
        CHECK(strip.frames() == 0L);
        hal::StripEvent event{};
        CHECK_FALSE(strip.pop(event));
    }
    // A runt while open is ignored, then touch 50, an edge glitch 0, move 60 and lift 60 are four frames.
    {
        int fds[2] = {-1, -1};
        REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
        const auto map = base::threads::desktopThreadMap();
        pio::CdcStrip strip(map, "cov5a-strip", &okIoctl, fds[0]);
        REQUIRE(strip.start().ok());
        const std::array<std::uint8_t, 2> runt{{0x01, 0x02}};
        REQUIRE(::send(fds[1], runt.data(), runt.size(), 0) == 2);
        ::usleep(10000);
        const auto touch50 = stripFrame(50, true);
        const auto glitch0 = stripFrame(0, true);
        const auto move60 = stripFrame(60, true);
        const auto lift = stripFrame(60, false);
        REQUIRE(::send(fds[1], touch50.data(), touch50.size(), 0) == 4);
        REQUIRE(::send(fds[1], glitch0.data(), glitch0.size(), 0) == 4);
        REQUIRE(::send(fds[1], move60.data(), move60.size(), 0) == 4);
        REQUIRE(::send(fds[1], lift.data(), lift.size(), 0) == 4);
        bool sawContact = false;
        bool sawLift = false;
        int lastPosition = -1;
        for (int i = 0; i < 100 && ! (sawContact && sawLift); ++i)
        {
            hal::StripEvent event{};
            while (strip.pop(event))
            {
                (event.contact ? sawContact : sawLift) = true;
                lastPosition = static_cast<int>(event.position);
            }
            base::os::sleepForNs(5'000'000);
        }
        strip.stop();
        ::close(fds[1]);
        CHECK(strip.frames() == 4L);
        CHECK(strip.dropped() == 0L);
        CHECK(sawContact);
        CHECK(sawLift);
        CHECK(lastPosition == 60);
    }
}

TEST_CASE("cov5a spi: read guards, EAGAIN, and transmit captures the descriptor fields", "[cov5a][spi]")
{
    {
        pio::SpiDevice device("test", "cov5a-spi", &okIoctl, -1);
        std::array<std::uint8_t, 8> buffer{};
        CHECK(device.read(buffer.data(), static_cast<int>(buffer.size())) == -1); // no descriptor
        CHECK(device.read(nullptr, 4) == -1);
    }
    {
        int fds[2] = {-1, -1};
        REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
        pio::SpiDevice device("test", "cov5a-spi", &okIoctl, fds[0]);
        REQUIRE(device.open(std::span<const pio::SpiStep>{}).ok());
        std::array<std::uint8_t, 4> buffer{};
        CHECK(device.read(buffer.data(), 0) == -1);
        CHECK(device.read(buffer.data(), -1) == -1);
        device.close();
        ::close(fds[1]);
    }
    {
        int fds[2] = {-1, -1};
        REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
        pio::SpiDevice device("test", "cov5a-spi", &okIoctl, fds[0]);
        REQUIRE(device.open(std::span<const pio::SpiStep>{}).ok());
        const std::array<std::uint8_t, 3> payload{{0xAA, 0xBB, 0xCC}};
        REQUIRE(::send(fds[1], payload.data(), payload.size(), 0) == 3);
        CHECK(device.read(nullptr, 0) == -1); // guarded before read(): the payload is still queued
        std::array<std::uint8_t, 3> received{};
        CHECK(device.read(received.data(), static_cast<int>(received.size())) == 3);
        CHECK(received == payload);
        device.close();
        ::close(fds[1]);
    }
    {
        int fds[2] = {-1, -1};
        REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
        const int flags = ::fcntl(fds[0], F_GETFL, 0);
        REQUIRE(flags >= 0);
        REQUIRE(::fcntl(fds[0], F_SETFL, flags | O_NONBLOCK) == 0);
        pio::SpiDevice device("test", "cov5a-spi", &okIoctl, fds[0]);
        REQUIRE(device.open(std::span<const pio::SpiStep>{}).ok());
        std::array<std::uint8_t, 4> buffer{};
        CHECK(device.read(buffer.data(), static_cast<int>(buffer.size())) == 0); // EAGAIN -> 0
        device.close();
        ::close(fds[1]);
    }
    {
        gCapturedTransfer = {};
        int fds[2] = {-1, -1};
        REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
        pio::SpiDevice device("test", "cov5a-spi", &captureIoctl, fds[0]);
        REQUIRE(device.open(std::span<const pio::SpiStep>{}).ok());
        const std::array<std::uint8_t, 5> frame{{1, 2, 3, 4, 5}};
        CHECK(device.transmit(frame.data(), static_cast<int>(frame.size())));
        REQUIRE(gCapturedTransfer.seen);
        CHECK(gCapturedTransfer.transfer.multiId == 0);
        CHECK(gCapturedTransfer.transfer.reserved == 0);
        CHECK(gCapturedTransfer.transfer.partId == 0);
        CHECK(gCapturedTransfer.transfer.partCount == 1);
        CHECK(gCapturedTransfer.transfer.bytes == 5u);
        CHECK(gCapturedTransfer.transfer.txBuf ==
              static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(frame.data())));
        device.close();
        ::close(fds[1]);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// TouchCalibrationFile
// ---------------------------------------------------------------------------------------------------------------

namespace
{
// Sets LC_NUMERIC for the block and restores it afterwards (de_DE may not be installed: the parse is dot-based anyway).
class NumericLocaleGuard
{
public:
    explicit NumericLocaleGuard(const char* name)
    {
        if (const char* current = std::setlocale(LC_NUMERIC, nullptr))
            old_ = current;
        (void)std::setlocale(LC_NUMERIC, name);
    }
    ~NumericLocaleGuard()
    {
        if (! old_.empty())
            (void)std::setlocale(LC_NUMERIC, old_.c_str());
    }
    NumericLocaleGuard(const NumericLocaleGuard&) = delete;
    NumericLocaleGuard& operator=(const NumericLocaleGuard&) = delete;

private:
    std::string old_;
};
} // namespace

TEST_CASE("cov5a touchcal: format/parse round-trip, whitespace, locale, slices and the refusal matrix",
          "[cov5a][touchcal]")
{
    // The exact header, with no leading spaces.
    const hal::TouchCalibration calibration{0.5f, 0.125f, 10.0f, -0.0625f, 0.5f, 20.0f};
    const std::string text = pio::formatTouchCalibration(calibration);
    REQUIRE(text.starts_with("livesp16-touch-calibration 1\n"));
    CHECK(text[0] == 'l');
    const auto parsed = pio::parseTouchCalibration(text);
    REQUIRE(parsed.has_value());
    CHECK(parsed->a == 0.5f);
    CHECK(parsed->b == 0.125f);
    CHECK(parsed->c == 10.0f);
    CHECK(parsed->d == -0.0625f);
    CHECK(parsed->e == 0.5f);
    CHECK(parsed->f == 20.0f);
    CHECK_FALSE(pio::parseTouchCalibration(" " + text).has_value()); // leading spaces before the header

    // Whitespace inside the body is tolerated.
    const auto spaced = pio::parseTouchCalibration("livesp16-touch-calibration 1\n \t1\t0 0\r\n0 1 0  \n");
    REQUIRE(spaced.has_value());
    CHECK(spaced->a == 1.0f);
    CHECK(spaced->e == 1.0f);

    // Locale independence (RAII de_DE.UTF-8): the parser still takes dots and rejects a comma.
    {
        NumericLocaleGuard localeGuard("de_DE.UTF-8");
        const auto dot = pio::parseTouchCalibration("livesp16-touch-calibration 1\n0.5 0 0 0 0.5 0\n");
        REQUIRE(dot.has_value());
        CHECK(std::fabs(dot->a - 0.5f) < 0.0001f);
        CHECK_FALSE(pio::parseTouchCalibration("livesp16-touch-calibration 1\n1,5 0 0 0 1 0\n").has_value());
    }

    // A non-null-terminated string_view slice.
    const std::string blob = "XXXlivesp16-touch-calibration 1\n1 0 0 0 1 0\nYYY";
    const std::string_view slice(blob.data() + 3, blob.size() - 6);
    REQUIRE(slice.back() == '\n');
    const auto sliced = pio::parseTouchCalibration(slice);
    REQUIRE(sliced.has_value());
    CHECK(sliced->a == 1.0f);

    // Damaged headers, fields and numbers; folded, near-folded and off-screen maps.
    CHECK_FALSE(pio::parseTouchCalibration("wrong-header 1\n1 0 0 0 1 0\n").has_value());
    CHECK_FALSE(pio::parseTouchCalibration("junk").has_value());
    const std::array<const char*, 11> refusedBodies{
        "1 0 0 0 1\n",     "0.5abc 0 0 0 1 0\n",     "0,5 0 0 0 1 0\n",  "1 0 0 0 1 0 99\n",
        "nan 0 0 0 1 0\n", "inf 0 0 0 1 0\n",        "-inf 0 0 0 1 0\n", "1e40 0 0 0 1 0\n",
        "1 2 0 2 4 0\n",   "0.001 0 0 0 0.0009 0\n", "1 0 10000 0 1 0\n"};
    for (const char* body : refusedBodies)
        CHECK_FALSE(pio::parseTouchCalibration(std::string("livesp16-touch-calibration 1\n") + body).has_value());
    {
        const auto tiny = pio::parseTouchCalibration("livesp16-touch-calibration 1\n0.002 0 0 0 0.001 0\n"); // det 2e-6
        REQUIRE(tiny.has_value());
        CHECK(std::fabs(tiny->a - 0.002f) < 0.000001f);
    }

    // Save, load, missing and corrupt files.
    TempTree tree("touchcal");
    const fs::path path = tree / "touch-calibration.txt";
    const hal::TouchCalibration saved{0.5f, 0.0f, 10.0f, 0.0f, 0.5f, 20.0f};
    writeText(path, pio::formatTouchCalibration(saved));
    const auto loaded = pio::parseTouchCalibration(readText(path));
    REQUIRE(loaded.has_value());
    CHECK(loaded->c == 10.0f);
    CHECK(loaded->f == 20.0f);
    std::ifstream missing(tree / "missing.txt", std::ios::binary);
    CHECK_FALSE(missing.is_open());
    writeText(path, "corrupt\n");
    CHECK_FALSE(pio::parseTouchCalibration(readText(path)).has_value());
}

// ---------------------------------------------------------------------------------------------------------------
// CodecMap
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("cov5a codec: packTdm gain/dither, the odd-slot map and the S24 round-trip", "[cov5a][codec]")
{
    // gain == 0 keeps the dither state unchanged and zeroes the whole frame; a nonzero gain advances it.
    {
        constexpr int kFrames = 4;
        std::array<float, kFrames> mainLeft{{0.1f, -0.2f, 0.3f, -0.4f}};
        std::array<float, kFrames> mainRight{{0.1f, -0.2f, 0.3f, -0.4f}};
        std::array<const float*, 8> logical{};
        logical[0] = mainLeft.data();
        logical[1] = mainRight.data();
        for (std::size_t i = 2; i < logical.size(); ++i)
            logical[i] = nullptr;
        const platform::imx6::boards::TdmMap map = platform::imx6::boards::kTdmMap;
        std::array<std::int16_t, 16 * kFrames> interleaved{};
        interleaved.fill(static_cast<std::int16_t>(0x7fff));
        pio::TpdfDitherState dither{};
        dither.state = 0x12345678u;
        const auto before = dither.state;
        pio::packTdm(std::span<const float* const>(logical.data(), logical.size()), kFrames, map, 0.0f,
                     interleaved.data(), &dither, false);
        CHECK(dither.state == before);
        for (const auto sample : interleaved)
            CHECK(sample == 0);

        interleaved.fill(0);
        pio::TpdfDitherState dither2{};
        dither2.state = 0x12345678u;
        const auto before2 = dither2.state;
        pio::packTdm(std::span<const float* const>(logical.data(), logical.size()), kFrames, map, 0.5f,
                     interleaved.data(), &dither2, false);
        CHECK(dither2.state != before2);
    }
    // A custom odd-slot map (left 12, right 13) writes one 16-bit word per channel: -16384 and 16384.
    {
        std::array<float, 1> left{{-1.0f}};
        std::array<float, 1> right{{1.0f}};
        std::array<const float*, 8> logical{};
        logical[0] = left.data();
        logical[1] = right.data();
        for (std::size_t i = 2; i < logical.size(); ++i)
            logical[i] = nullptr;
        platform::imx6::boards::TdmMap oddMap =
            platform::imx6::boards::kTdmMap; // a mutable copy, no separate slot type
        oddMap[0].port = hal::OutputPort::Main;
        oddMap[0].left = 12;
        oddMap[0].right = 13;
        std::array<std::int16_t, 16> interleaved{};
        pio::packTdm(std::span<const float* const>(logical.data(), logical.size()), 1, oddMap, 0.5f, interleaved.data(),
                     nullptr, false);
        CHECK(interleaved[12] == static_cast<std::int16_t>(-16384));
        CHECK(interleaved[13] == static_cast<std::int16_t>(16384));
    }
    // S24 17-frame round-trip (an odd count exercises the scalar tail).
    {
        constexpr int kFrames = 17;
        std::array<float, kFrames> leftIn{};
        std::array<float, kFrames> rightIn{};
        for (int i = 0; i < kFrames; ++i)
        {
            const auto at = static_cast<std::size_t>(i);
            leftIn[at] = (static_cast<float>(i) / static_cast<float>(kFrames)) * 2.0f - 1.0f;
            rightIn[at] = -leftIn[at];
        }
        std::array<std::int32_t, kFrames * 2> packed{};
        pio::packS24(leftIn.data(), rightIn.data(), kFrames, 1.0f, packed.data());
        std::array<float, kFrames> leftOut{};
        std::array<float, kFrames> rightOut{};
        pio::unpackS24(packed.data(), kFrames, leftOut.data(), rightOut.data(), 1.0f);
        for (int i = 0; i < kFrames; ++i)
        {
            const auto at = static_cast<std::size_t>(i);
            CHECK(std::fabs(leftOut[at] - leftIn[at]) < 0.0002f);
            CHECK(std::fabs(rightOut[at] - rightIn[at]) < 0.0002f);
        }
    }
}

TEST_CASE("cov5a codec: PhonesOutput::pack guards and delayed silence", "[cov5a][codec]")
{
    pio::PhonesOutput phones;
    phones.reset();
    std::array<std::int32_t, 8> untouched{};
    untouched.fill(0x12345678);
    const auto allUntouched = [&untouched]
    { return std::all_of(untouched.begin(), untouched.end(), [](std::int32_t value) { return value == 0x12345678; }); };
    phones.pack(nullptr, nullptr, 0, 1.0f, untouched.data());
    CHECK(allUntouched());
    phones.pack(nullptr, nullptr, -1, 1.0f, untouched.data());
    CHECK(allUntouched());
    std::array<std::int32_t, 4> silence{};
    silence.fill(0x7fffffff);
    phones.pack(nullptr, nullptr, 2, 1.0f, silence.data());
    CHECK(silence[0] == 0);
    CHECK(silence[1] == 0);
    CHECK(silence[2] == 0);
    CHECK(silence[3] == 0);
    phones.pack(nullptr, nullptr, 2, 1.0f, nullptr); // the out guard: no crash
}

// ---------------------------------------------------------------------------------------------------------------
// FbFlip
// ---------------------------------------------------------------------------------------------------------------

namespace
{
pio::FbScreenConfig fbConfig(std::uint32_t yres, std::uint32_t lineLength, std::uint32_t smemLen,
                             std::uint32_t yresVirtual = 0)
{
    pio::FbScreenConfig cfg;
    cfg.yres = yres;
    cfg.lineLength = lineLength;
    cfg.smemLen = smemLen;
    cfg.yresVirtual = yresVirtual;
    return cfg;
}
} // namespace

TEST_CASE("cov5a fbflip: maxSupportedPages boundaries, overflow and negotiateMultiBuffer", "[cov5a][fbflip]")
{
    using pio::FbScreenConfig;
    using pio::maxSupportedPages;
    using pio::negotiateMultiBuffer;
    using pio::NegotiateResult;
    using pio::red02RestoreParams;

    CHECK(maxSupportedPages(fbConfig(0, 100, 1000)) == 1u);      // zero yres
    CHECK(maxSupportedPages(fbConfig(480, 0, 1000, 960)) == 1u); // zero stride
    CHECK(maxSupportedPages(fbConfig(std::numeric_limits<std::uint32_t>::max(), 2,
                                     std::numeric_limits<std::uint32_t>::max(),
                                     std::numeric_limits<std::uint32_t>::max())) == 1u); // 2 * yres overflows
    {
        FbScreenConfig cfg = fbConfig(480, 1600, 1600u * 480u, 480); // exactly one page
        CHECK(maxSupportedPages(cfg) == 1u);
        cfg.smemLen = 1600u * 960u;
        cfg.yresVirtual = 960; // exactly two pages
        CHECK(maxSupportedPages(cfg) == 2u);
        cfg.smemLen = 1600u * 960u - 1u; // one byte short
        CHECK(maxSupportedPages(cfg) == 1u);
        cfg.smemLen = 1600u * 960u;
        cfg.yresVirtual = 959; // virtual height one line short
        CHECK(maxSupportedPages(cfg) == 1u);
    }
    // negotiateMultiBuffer: the reread getVar fails, then the reread getFix fails.
    {
        const FbScreenConfig initial = fbConfig(480, 1600, 1600u * 960u, 480);
        int getVarCalls = 0;
        std::uint32_t putYres = 0;
        const auto getVar = [&getVarCalls, initial](FbScreenConfig& out) -> bool
        {
            ++getVarCalls;
            if (getVarCalls != 1)
                return false;
            out = initial;
            return true;
        };
        const auto putVar = [&putYres](const FbScreenConfig& wanted) -> bool
        {
            putYres = wanted.yresVirtual;
            return true;
        };
        const auto getFix = [](FbScreenConfig&) -> bool { return false; };
        const auto result = negotiateMultiBuffer(getVar, putVar, getFix);
        CHECK(putYres == 960u);
        CHECK(result.initialYresVirtual == 480u);
        CHECK(result.pageCount == 1);
        CHECK_FALSE(result.resizedVirtual);
    }
    {
        const FbScreenConfig current = fbConfig(480, 1600, 1600u * 960u, 480);
        int getVarCalls = 0;
        std::uint32_t putYres = 0;
        const auto getVar = [&getVarCalls, current](FbScreenConfig& out) -> bool
        {
            out = current;
            if (++getVarCalls > 1)
                out.yresVirtual = 960;
            return true;
        };
        const auto putVar = [&putYres](const FbScreenConfig& wanted) -> bool
        {
            putYres = wanted.yresVirtual;
            return true;
        };
        const auto getFix = [](FbScreenConfig&) -> bool { return false; }; // ignored on the reread
        const auto result = negotiateMultiBuffer(getVar, putVar, getFix);
        CHECK(putYres == 960u);
        CHECK(result.pageCount == 2);
        CHECK(result.resizedVirtual);
        CHECK(result.activeYresVirtual == 960u);
    }
    // red02RestoreParams: only a resized virtual height is restored.
    {
        NegotiateResult neg{};
        neg.initialYresVirtual = 480;
        neg.activeYresVirtual = 960;
        neg.resizedVirtual = true;
        neg.pageCount = 2;
        const auto params = red02RestoreParams(neg);
        CHECK(params.xoffset == 0u);
        CHECK(params.yoffset == 0u);
        CHECK(params.restoreYresVirtual == 480u);
    }
    {
        NegotiateResult neg{};
        neg.initialYresVirtual = 480;
        neg.activeYresVirtual = 480;
        const auto params = red02RestoreParams(neg);
        CHECK(params.restoreYresVirtual == 0u);
    }
}

TEST_CASE("cov5a fbflip: FbPageFlipper default, invalid args, advanceFront and fallback", "[cov5a][fbflip]")
{
    {
        pio::FbPageFlipper def;
        CHECK(def.pageCount() == 1);
        CHECK(def.frontPage() == 0);
        CHECK(def.backPage() == 0);
        CHECK(def.pagePixelOffset(0) == 0u);
        CHECK(def.pagePixelOffset(-1) == 0u);
        CHECK(def.panYOffset(0) == 0u);
        CHECK(def.panYOffset(-3) == 0u);
        CHECK(def.advanceFront() == 0);
        def.fallbackToSinglePage();
        CHECK(def.pageCount() == 1);
        CHECK(def.frontPage() == 0);
    }
    {
        pio::FbPageFlipper flipper(2, 480, 800, 0);
        CHECK(flipper.pageCount() == 2);
        CHECK(flipper.frontPage() == 0);
        CHECK(flipper.backPage() == 1);
        CHECK(flipper.pagePixelOffset(1) == static_cast<std::size_t>(480) * 800u);
        CHECK(flipper.panYOffset(1) == 480u);
        CHECK(flipper.advanceFront() == 1);
        CHECK(flipper.frontPage() == 1);
        CHECK(flipper.backPage() == 0);
        flipper.fallbackToSinglePage();
        CHECK(flipper.pageCount() == 1);
        CHECK(flipper.frontPage() == 0);
        CHECK(flipper.backPage() == 0);
    }
    {
        pio::FbPageFlipper secondFront(2, 480, 800, 1);
        CHECK(secondFront.frontPage() == 1);
        CHECK(secondFront.backPage() == 0);
    }
    {
        pio::FbPageFlipper invalid(5, 480, 800, 1); // anything but 2 is a single page
        CHECK(invalid.pageCount() == 1);
        CHECK(invalid.frontPage() == 0);
        CHECK(invalid.backPage() == 0);
    }
}
