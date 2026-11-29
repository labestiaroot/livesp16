#include "plugin/scan/Scanner.h"

#include "plugin/clap/StateFiles.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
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
    std::vector<std::string> out;
    for (const auto& d : dirs)
    {
        std::error_code ec;
        if (! fs::is_directory(d, ec))
            continue;
        for (fs::recursive_directory_iterator it(d, fs::directory_options::skip_permission_denied, ec), end;
             ! ec && it != end; it.increment(ec))
        {
            if (it.depth() > 4)
            {
                it.disable_recursion_pending();
                continue;
            }
            if (it->path().extension() == ".clap" && it->is_regular_file(ec))
                out.push_back(fs::weakly_canonical(it->path(), ec).string());
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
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
    for (const auto& p : findBinaries(dirs))
        scan(p);
}

void Scanner::unblock(const std::string& path)
{
    files_.erase(std::remove_if(files_.begin(), files_.end(), [&](const ScannedFile& f) { return f.path == path; }),
                 files_.end());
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

    auto elf = readElf(path);
    if (! elf)
        return block(elf.error().message, elf.error().detail, false);
    if (const ElfInfo* host = hostElf(); host != nullptr)
        if (auto ok = checkCompatible(elf.value(), *host, opt_.abi); ! ok)
            return block(ok.error().message, ok.error().detail, false);

    const std::string stem = opt_.workDir + "/clap-probe-" + std::to_string(base::os::processId()) + "-" +
                             std::to_string(++serial_);
    const std::string result = stem + ".txt", log = stem + ".log";
    std::vector<std::string> args = opt_.probeArgs;
    args.push_back(path);
    args.push_back(result);
    ++probes_;
    auto child = base::os::Child::spawn(opt_.probeExe, args, log);
    if (! child)
        return block("The plug-in could not be checked", child.error().message + " " + child.error().detail, false);
    const auto status = child.value().wait(opt_.timeoutNs);
    std::error_code ec;
    if (! status)
    {
        child.value().kill();
        fs::remove(result, ec);
        return block("The plug-in hangs while loading",
                     "no answer in " + std::to_string(opt_.timeoutNs / 1'000'000) + " ms (log: " + log + ")", true);
    }
    constexpr int kSignalBase = 128;
    if (*status > kSignalBase)
    {
        fs::remove(result, ec);
        return block("The plug-in crashes while loading",
                     "probe killed by signal " + std::to_string(*status - kSignalBase) + " (log: " + log + ")", true);
    }
    auto bytes = base::os::readFile(result);
    fs::remove(result, ec);
    if (*status != 0 || ! bytes)
        return block("The plug-in could not be checked", "probe exit status " + std::to_string(*status), true);
    fs::remove(log, ec);
    const auto ls = lines(bytes.value());
    if (ls.empty() || splitFields(ls.front()).front() != kProbeMagic || ls.back() != "end")
        return block("The plug-in could not be checked", "incomplete probe result", true);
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
    if (opt_.cacheFile.empty())
        return {};
    auto bytes = base::os::readFile(opt_.cacheFile);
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
