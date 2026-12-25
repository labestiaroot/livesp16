// Finds and probes the CLAP plug-ins on the search path (plan §10.2). Each binary is checked as a file first
// (ElfCheck), then loaded in a probe process (Probe) with a timeout, so one that crashes or hangs is blocklisted with
// the reason instead of taking the app down. Results are cached by (path, size, modification time), blocklist
// included: a binary is probed again only once it changed (or after unblock()). Main / worker thread; not real-time.
#pragma once

#include "plugin/scan/ElfCheck.h"
#include "plugin/scan/Probe.h"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace plugin::scan
{
struct ScannedFile
{
    std::string path;
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
    std::vector<ScannedPlugin> plugins;
    std::string blocked;        // why the binary is not used (empty = usable); user-facing
    std::string detail;         // log detail of `blocked`
    bool crashed = false;       // the probe crashed or hung (the blocklist proper)
    bool fromCache = false;
};

struct ScanOptions
{
    static constexpr std::uint64_t kDefaultMaxBinaryBytes = 64ull * 1024ull * 1024ull; // 64 MiB (1 GiB / 0-swap i.MX6)
    static constexpr std::size_t kDefaultMaxScannedBinaries = 256u;
    static constexpr std::size_t kDefaultMaxFailureLogs = 16u;
    static constexpr std::uint64_t kDefaultMaxCacheBytes = 4ull * 1024ull * 1024ull; // 4 MiB

    std::string probeExe;                                  // the executable that understands kProbeFlag
    std::vector<std::string> probeArgs {kProbeFlag};       // before <binary> <result file>
    std::int64_t timeoutNs = 30'000'000'000;               // per binary
    std::string cacheFile;                                 // empty = no cache
    std::string workDir;                                   // probe result / log files (default: the temp dir)
    AbiPolicy abi {};
    std::uint64_t maxBinaryBytes = kDefaultMaxBinaryBytes;
    std::size_t maxScannedBinaries = kDefaultMaxScannedBinaries;
    std::size_t maxFailureLogs = kDefaultMaxFailureLogs;
    std::uint64_t maxCacheBytes = kDefaultMaxCacheBytes;
};

class Scanner
{
public:
    explicit Scanner(ScanOptions options);
    ~Scanner();
    Scanner(const Scanner&) = delete;
    Scanner& operator= (const Scanner&) = delete;
    Scanner(Scanner&&) = delete;
    Scanner& operator= (Scanner&&) = delete;

    // $CLAP_PATH (':'-separated) first, then ~/.clap, /usr/lib/clap, /usr/local/lib/clap (the CLAP convention).
    static std::vector<std::string> defaultSearchPaths();
    // The *.clap files below `dirs` (recursing into folders, including *.clap folders that bundle several binaries),
    // in search order (sp16plugins 2.3): the folders in the order given, the paths within each in byte order.
    static std::vector<std::string> findBinaries(const std::vector<std::string>& dirs);

    const ScannedFile& scan(const std::string& path);
    // Scans findBinaries(dirs) and puts files() in that order, so the first file offering an id is the one used; the
    // ones that offer it again are logged as ignored.
    void scanAll(const std::vector<std::string>& dirs);
    void unblock(const std::string& path); // probe it again next time
    const std::vector<ScannedFile>& files() const noexcept { return files_; }
    const ScannedFile* find(const std::string& path) const;
    // The usable plug-in `pluginId` of the first file (in files() order) that offers it, or null.
    const ScannedPlugin* plugin(const std::string& pluginId, std::string* binary = nullptr) const;
    std::size_t probesRun() const noexcept { return probes_; }
    std::size_t retainedFailureLogCount() const noexcept { return failureLogs_.size(); }
    bool scanTruncated() const noexcept { return scanTruncated_; }

    base::Result<void> loadCache();
    base::Result<void> saveCache() const;

private:
    ScannedFile probe(const std::string& path, std::uint64_t size, std::int64_t mtime);
    ScannedFile& slot(const std::string& path);
    bool ensureSessionDir(std::string& errorDetail);
    std::string retainFailureLog(const std::string& tempLogPath, const std::string& fileName);
    void prunePersistedFailureLogs();

    ScanOptions opt_;
    std::string sessionDir_;
    std::vector<ScannedFile> files_;
    std::deque<std::string> failureLogs_;
    std::size_t probes_ = 0;
    std::uint64_t serial_ = 0;
    bool scanTruncated_ = false;
    bool failureLogsHydrated_ = false;
};
} // namespace plugin::scan
