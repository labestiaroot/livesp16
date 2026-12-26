#include "plugin/scan/Scanner.h"

#include "plugin/clap/StateFiles.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <system_error>

namespace plugin::scan
{
namespace
{
constexpr const char* kTag = "clap-scan";
constexpr const char* kCacheMagic = "sp16-clap-cache";
constexpr const char* kProbeMagic = "sp16-clap-probe";
namespace fs = std::filesystem;

bool fileStamp(const std::string& path, std::uint64_t& size, std::int64_t& mtime)
{
    std::error_code ec;
    size = fs::file_size(path, ec);
    if (ec)
        return false;
    const auto t = fs::last_write_time(path, ec);
    if (ec)
        return false;
    mtime = static_cast<std::int64_t>(t.time_since_epoch().count());
    return true;
}

std::vector<std::string> lines(const std::vector<std::byte>& bytes)
{
    std::vector<std::string> out;
    std::string cur;
    for (std::byte b : bytes)
    {
        const char c = static_cast<char>(b);
        if (c == '\n')
        {
            out.push_back(cur);
            cur.clear();
        }
        else
            cur += c;
    }
    if (! cur.empty())
        out.push_back(cur);
    return out;
}

} // namespace

Scanner::Scanner(ScanOptions options) : opt_(std::move(options))
{
    if (opt_.workDir.empty())
        opt_.workDir = base::os::tempDirectory();
}

Scanner::~Scanner()
{
    if (! sessionDir_.empty())
    {
        std::error_code ec;
        fs::remove_all(sessionDir_, ec);
        sessionDir_.clear();
    }
}

bool Scanner::ensureSessionDir(std::string& errorDetail)
{
    if (! sessionDir_.empty())
        return true;
    std::error_code ec;
    if (! fs::is_directory(opt_.workDir, ec))
    {
        ec.clear();
        fs::create_directories(opt_.workDir, ec);
        if (ec)
        {
            errorDetail = "Cannot create probe work directory " + opt_.workDir + ": " + ec.message();
            return false;
        }
    }
    auto dir = base::os::makePrivateTempDir(opt_.workDir, "clap-scan-");
    if (! dir)
    {
        errorDetail = dir.error().detail;
        return false;
    }
    sessionDir_ = std::move(dir.value());
    return true;
}

std::vector<std::string> Scanner::defaultSearchPaths()
{
    std::vector<std::string> dirs;
    if (auto env = base::os::environment("CLAP_PATH"))
    {
        std::string cur;
        for (char c : *env + ":")
            if (c == ':')
            {
                if (! cur.empty())
                    dirs.push_back(cur);
                cur.clear();
            }
            else
                cur += c;
    }
    dirs.push_back(base::os::homeDirectory() + "/.clap");
    dirs.emplace_back("/usr/lib/clap");
    dirs.emplace_back("/usr/local/lib/clap");
    return dirs;
}

std::vector<std::string> Scanner::findBinaries(const std::vector<std::string>& dirs)
{
    // sp16plugins 2.3: the folders in the order given, the paths of each in byte order (std::string compares as
    // unsigned chars); a file reached twice (a folder listed twice, a link) keeps its first place.
    std::vector<std::string> out;
    for (const auto& d : dirs)
    {
        std::error_code ec;
        if (! fs::is_directory(d, ec))
            continue;
        std::vector<fs::path> found;
        for (fs::recursive_directory_iterator it(d, fs::directory_options::skip_permission_denied, ec), end;
             ! ec && it != end; it.increment(ec))
        {
            if (it.depth() > 4)
            {
                it.disable_recursion_pending();
                continue;
            }
            if (it->path().extension() == ".clap" && it->is_regular_file(ec))
                found.push_back(it->path());
        }
        std::sort(found.begin(), found.end(),
                  [](const fs::path& x, const fs::path& y) { return x.native() < y.native(); });
        for (const auto& f : found)
        {
            std::string canon = fs::weakly_canonical(f, ec).string();
            if (ec)
                canon = f.string();
            if (std::find(out.begin(), out.end(), canon) == out.end())
                out.push_back(std::move(canon));
        }
    }
    return out;
}

ScannedFile& Scanner::slot(const std::string& path)
{
    for (auto& f : files_)
        if (f.path == path)
            return f;
    files_.emplace_back();
    files_.back().path = path;
    return files_.back();
}

const ScannedFile* Scanner::find(const std::string& path) const
{
    for (const auto& f : files_)
        if (f.path == path)
            return &f;
    return nullptr;
}

const ScannedPlugin* Scanner::plugin(const std::string& pluginId, std::string* binary) const
{
    for (const auto& f : files_)
        if (f.blocked.empty())
            for (const auto& p : f.plugins)
                if (p.info.id == pluginId && p.usable())
                {
                    if (binary != nullptr)
                        *binary = f.path;
                    return &p;
                }
    return nullptr;
}

const ScannedFile& Scanner::scan(const std::string& path)
{
    if (! failureLogsHydrated_)
        prunePersistedFailureLogs();
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
    ScannedFile& s = slot(path);
    if (! fileStamp(path, size, mtime))
    {
        s = {};
        s.path = path;
        s.blocked = "The plug-in file cannot be read";
        return s;
    }
    if (s.fromCache && s.size == size && s.mtime == mtime)
        return s;
    if (! s.fromCache && s.size == size && s.mtime == mtime && (! s.plugins.empty() || ! s.blocked.empty()))
        return s; // scanned in this session
    s = probe(path, size, mtime);
    return s;
}

void Scanner::scanAll(const std::vector<std::string>& dirs)
{
    auto binaries = findBinaries(dirs);
    scanTruncated_ = false;
    if (opt_.maxScannedBinaries > 0 && binaries.size() > opt_.maxScannedBinaries)
    {
        APP_LOG_WARN(kTag, "scan truncated: %zu binaries found, cap is %zu", binaries.size(), opt_.maxScannedBinaries);
        binaries.resize(opt_.maxScannedBinaries);
        scanTruncated_ = true;
    }
    for (const auto& p : binaries)
        scan(p);
    // sp16plugins 2.3: files_ in search order (the cache keeps the order of an earlier scan), files the search did not
    // reach after them, so plugin() and the pickers take the first file that offers an id.
    std::vector<ScannedFile> ordered;
    ordered.reserve(files_.size());
    std::vector<std::uint8_t> taken(files_.size(), 0);
    for (const auto& p : binaries)
        for (std::size_t i = 0; i < files_.size(); ++i)
            if (! taken[i] && files_[i].path == p)
            {
                ordered.push_back(std::move(files_[i]));
                taken[i] = 1;
                break;
            }
    for (std::size_t i = 0; i < files_.size(); ++i)
        if (! taken[i] && ! files_[i].path.empty())
            ordered.push_back(std::move(files_[i]));
    files_ = std::move(ordered);
    // The duplicates it ignores, named.
    for (std::size_t k = 0; k < files_.size(); ++k)
        if (files_[k].blocked.empty())
            for (const auto& p : files_[k].plugins)
            {
                if (! p.usable())
                    continue;
                std::string first;
                if (plugin(p.info.id, &first) != nullptr && first != files_[k].path)
                    APP_LOG_WARN(kTag, "%s: plug-in %s ignored, %s offers it first", files_[k].path.c_str(),
                                 p.info.id.c_str(), first.c_str());
            }
}

void Scanner::unblock(const std::string& path)
{
    files_.erase(std::remove_if(files_.begin(), files_.end(), [&](const ScannedFile& f) { return f.path == path; }),
                 files_.end());
}

void Scanner::prunePersistedFailureLogs()
{
    failureLogsHydrated_ = true;
    failureLogs_.clear();
    if (opt_.workDir.empty())
        return;
    std::error_code ec;
    if (! fs::is_directory(opt_.workDir, ec))
        return;
    struct LogEntry
    {
        fs::file_time_type mtime;
        std::string path;
    };
    std::vector<LogEntry> found;
    for (fs::directory_iterator it(opt_.workDir, fs::directory_options::skip_permission_denied, ec), end;
         ! ec && it != end; it.increment(ec))
    {
        std::error_code entryEc;
        const auto st = it->symlink_status(entryEc);
        if (entryEc || ! fs::is_regular_file(st))
            continue;
        const std::string name = it->path().filename().string();
        if (! name.starts_with("clap-probe-") || ! name.ends_with(".log"))
            continue;
        const auto mtime = it->last_write_time(entryEc);
        found.push_back({entryEc ? fs::file_time_type::min() : mtime, it->path().string()});
    }
    std::sort(found.begin(), found.end(), [](const LogEntry& a, const LogEntry& b) {
        return a.mtime != b.mtime ? a.mtime < b.mtime : a.path < b.path;
    });
    const std::size_t keep = opt_.maxFailureLogs;
    const std::size_t dropCount = found.size() > keep ? found.size() - keep : 0;
    for (std::size_t i = 0; i < dropCount; ++i)
    {
        std::error_code rmEc;
        fs::remove(found[i].path, rmEc);
    }
    for (std::size_t i = dropCount; i < found.size(); ++i)
        failureLogs_.push_back(std::move(found[i].path));
}

std::string Scanner::retainFailureLog(const std::string& tempLogPath, const std::string& fileName)
{
    std::error_code ec;
    if (opt_.maxFailureLogs == 0)
    {
        fs::remove(tempLogPath, ec);
        return {};
    }
    constexpr std::size_t kMaxFailureLogBytes = 1024u * 1024u;
    const std::string dstPath = (fs::path(opt_.workDir) / fileName).string();
    const auto persisted = base::os::copyFileExclusiveCapped(tempLogPath, dstPath, kMaxFailureLogBytes);
    fs::remove(tempLogPath, ec);
    if (! persisted)
    {
        APP_LOG_WARN(kTag, "could not persist probe failure log: %s", persisted.error().detail.c_str());
        return {};
    }
    failureLogs_.push_back(dstPath);
    while (failureLogs_.size() > opt_.maxFailureLogs)
    {
        fs::remove(failureLogs_.front(), ec);
        failureLogs_.pop_front();
    }
    return dstPath;
}

ScannedFile Scanner::probe(const std::string& path, std::uint64_t size, std::int64_t mtime)
{
    ScannedFile out;
    out.path = path;
    out.size = size;
    out.mtime = mtime;
    const auto block = [&](std::string why, std::string detail, bool crashed) {
        out.blocked = std::move(why);
        out.detail = std::move(detail);
        out.crashed = crashed;
        APP_LOG_WARN(kTag, "%s: %s (%s)", path.c_str(), out.blocked.c_str(), out.detail.c_str());
        return out;
    };

    if (opt_.maxBinaryBytes > 0 && size > opt_.maxBinaryBytes)
        return block("The plug-in file is too large",
                     std::to_string(size) + " bytes exceeds " + std::to_string(opt_.maxBinaryBytes) + " byte cap",
                     false);

    auto elf = readElf(path);
    if (! elf)
        return block(elf.error().message, elf.error().detail, false);
    if (const ElfInfo* host = hostElf(); host != nullptr)
        if (auto ok = checkCompatible(elf.value(), *host, opt_.abi); ! ok)
            return block(ok.error().message, ok.error().detail, false);

    std::string dirErr;
    if (! ensureSessionDir(dirErr))
        return block("The plug-in could not be checked", dirErr, false);
    const std::string baseName =
        "clap-probe-" + std::to_string(base::os::processId()) + "-" + std::to_string(++serial_);
    const std::string stem = (fs::path(sessionDir_) / baseName).string();
    const std::string result = stem + ".txt", log = stem + ".log";
    std::vector<std::string> args = opt_.probeArgs;
    args.push_back(path);
    args.push_back(result);
    ++probes_;
    auto child = base::os::Child::spawn(opt_.probeExe, args, log);
    std::error_code ec;
    if (! child)
    {
        fs::remove(result, ec);
        fs::remove(log, ec);
        return block("The plug-in could not be checked", child.error().message + " " + child.error().detail, false);
    }
    const auto status = child.value().wait(opt_.timeoutNs);
    if (! status)
    {
        child.value().kill();
        fs::remove(result, ec);
        const std::string savedLog = retainFailureLog(log, baseName + ".log");
        return block("The plug-in hangs while loading",
                     "no answer in " + std::to_string(opt_.timeoutNs / 1'000'000) + " ms" +
                         (savedLog.empty() ? "" : " (log: " + savedLog + ")"),
                     true);
    }
    constexpr int kSignalBase = 128;
    if (*status > kSignalBase)
    {
        fs::remove(result, ec);
        const std::string savedLog = retainFailureLog(log, baseName + ".log");
        return block("The plug-in crashes while loading",
                     "probe killed by signal " + std::to_string(*status - kSignalBase) +
                         (savedLog.empty() ? "" : " (log: " + savedLog + ")"),
                     true);
    }
    constexpr std::size_t kMaxProbeResultBytes = 4u * 1024u * 1024u;
    auto bytes = base::os::readFile(result, kMaxProbeResultBytes);
    fs::remove(result, ec);
    if (*status != 0 || ! bytes)
    {
        const std::string savedLog = retainFailureLog(log, baseName + ".log");
        return block("The plug-in could not be checked",
                     "probe exit status " + std::to_string(*status) +
                         (savedLog.empty() ? "" : " (log: " + savedLog + ")"),
                     true);
    }
    const auto ls = lines(bytes.value());
    if (ls.empty() || splitFields(ls.front()).front() != kProbeMagic || ls.back() != "end")
    {
        const std::string savedLog = retainFailureLog(log, baseName + ".log");
        return block("The plug-in could not be checked",
                     savedLog.empty() ? "incomplete probe result" : "incomplete probe result (log: " + savedLog + ")",
                     true);
    }
    fs::remove(log, ec);
    for (std::size_t i = 1; i + 1 < ls.size(); ++i)
    {
        const auto f = splitFields(ls[i]);
        if (f.front() == "error")
            return block(f.size() > 1 ? f[1] : "error", f.size() > 2 ? f[2] : "", false);
        ScannedPlugin p;
        if (parsePluginLine(f, p))
        {
            p.info.path = path;
            out.plugins.push_back(std::move(p));
        }
    }
    if (out.plugins.empty())
        return block("The file holds no plug-ins", "", false);
    APP_LOG_INFO(kTag, "%s: %zu plug-in(s)", path.c_str(), out.plugins.size());
    return out;
}

// file <path> <size> <mtime> <crashed> <blocked> <detail>, followed by its plugin lines.
base::Result<void> Scanner::saveCache() const
{
    if (opt_.cacheFile.empty())
        return {};
    std::string text = std::string(kCacheMagic) + "\t1\n";
    for (const auto& f : files_)
    {
        text += "file\t" + escapeField(f.path) + "\t" + std::to_string(f.size) + "\t" + std::to_string(f.mtime) + "\t" +
                (f.crashed ? "1" : "0") + "\t" + escapeField(f.blocked) + "\t" + escapeField(f.detail) + "\n";
        for (const auto& p : f.plugins)
            text += pluginLine(p) + "\n";
    }
    text += "end\n";
    return clap::writeFileAtomically(opt_.cacheFile, {reinterpret_cast<const std::byte*>(text.data()), text.size()});
}

base::Result<void> Scanner::loadCache()
{
    prunePersistedFailureLogs();
    if (opt_.cacheFile.empty())
        return {};
    std::error_code ec;
    const auto cacheSize = fs::file_size(opt_.cacheFile, ec);
    if (! ec && opt_.maxCacheBytes > 0 && cacheSize > opt_.maxCacheBytes)
        return base::Result<void>::failure("The plug-in cache is too large",
                                           std::to_string(cacheSize) + " bytes exceeds " +
                                               std::to_string(opt_.maxCacheBytes) + " byte cap");
    const std::size_t maxCacheRead = opt_.maxCacheBytes > 0
                                         ? static_cast<std::size_t>(std::min<std::uint64_t>(
                                               opt_.maxCacheBytes, std::numeric_limits<std::size_t>::max()))
                                         : std::numeric_limits<std::size_t>::max();
    auto bytes = base::os::readFile(opt_.cacheFile, maxCacheRead);
    if (! bytes)
        return base::Result<void>::failure("No plug-in cache", bytes.error().detail);
    const auto ls = lines(bytes.value());
    if (ls.empty() || splitFields(ls.front()).front() != kCacheMagic || ls.back() != "end")
        return base::Result<void>::failure("The plug-in cache is damaged", opt_.cacheFile);
    std::vector<ScannedFile> loaded;
    enum Field : std::size_t { Kind, Path, Size, Mtime, Crashed, Blocked, Detail, kFileFields };
    for (std::size_t i = 1; i + 1 < ls.size(); ++i)
    {
        const auto f = splitFields(ls[i]);
        if (f[Kind] == "file" && f.size() == kFileFields)
        {
            ScannedFile s;
            s.path = f[Path];
            s.size = std::strtoull(f[Size].c_str(), nullptr, 10);
            s.mtime = std::strtoll(f[Mtime].c_str(), nullptr, 10);
            s.crashed = f[Crashed] == "1";
            s.blocked = f[Blocked];
            s.detail = f[Detail];
            s.fromCache = true;
            loaded.push_back(std::move(s));
        }
        else if (ScannedPlugin p; ! loaded.empty() && parsePluginLine(f, p))
        {
            p.info.path = loaded.back().path;
            loaded.back().plugins.push_back(std::move(p));
        }
        else
            return base::Result<void>::failure("The plug-in cache is damaged", "line " + std::to_string(i + 1));
    }
    files_ = std::move(loaded);
    return {};
}
} // namespace plugin::scan
