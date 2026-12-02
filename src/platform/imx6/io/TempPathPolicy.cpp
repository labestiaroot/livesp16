// Unit temporary directory policy (see TempPathPolicy.h).
#include "platform/imx6/io/TempPathPolicy.h"

#include <sys/stat.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <cerrno>
#include <limits>

namespace platform::imx6::io
{
namespace
{
std::uint64_t mulSat(std::uint64_t a, std::uint64_t b) noexcept
{
    if (a == 0 || b == 0)
        return 0;
    if (a > std::numeric_limits<std::uint64_t>::max() / b)
        return std::numeric_limits<std::uint64_t>::max();
    return a * b;
}

bool isSmallQuotaTmpfs(const TempFsStat& st) noexcept
{
    return st.exists && st.totalBytes > 0 && st.totalBytes <= kStockTmpfsQuotaLimitBytes;
}
} // namespace

TempFsStat probeTempFs(const std::string& path) noexcept
{
    if (path.empty())
        return {};

    std::string cur = path;
    struct stat st {};
    while (::stat(cur.c_str(), &st) != 0)
    {
        if (errno != ENOENT && errno != ENOTDIR)
            return {};
        while (cur.size() > 1 && cur.back() == '/')
            cur.pop_back();
        const std::size_t slash = cur.rfind('/');
        if (slash == std::string::npos)
            return {};
        if (slash == 0)
        {
            if (cur == "/")
                return {};
            cur = "/";
        }
        else
        {
            cur.resize(slash);
        }
    }

    struct statvfs vfs {};
    if (::statvfs(cur.c_str(), &vfs) != 0)
        return {};

    const std::uint64_t blockSize =
        vfs.f_frsize > 0 ? static_cast<std::uint64_t>(vfs.f_frsize) : static_cast<std::uint64_t>(vfs.f_bsize);
    TempFsStat out;
    out.exists = true;
    out.devId = static_cast<std::uint64_t>(st.st_dev);
    out.totalBytes = mulSat(static_cast<std::uint64_t>(vfs.f_blocks), blockSize);
    out.availBytes = mulSat(static_cast<std::uint64_t>(vfs.f_bavail), blockSize);
    out.readOnly = (vfs.f_flag & ST_RDONLY) != 0;
    return out;
}

TempPathResolution resolveUnitTempPath(const std::string& explicitTempDir, const std::string& appId, TempProbeFn probe)
{
    if (probe == nullptr)
        probe = &probeTempFs;

    if (! explicitTempDir.empty())
    {
        const TempFsStat st = probe(explicitTempDir);
        if (isSmallQuotaTmpfs(st))
            return {explicitTempDir, false, std::min(kMaxStockTmpStagingBytes, st.availBytes)};
        return {explicitTempDir, st.exists && ! st.readOnly, st.availBytes};
    }

    const std::string effectiveAppId = appId.empty() ? std::string("livesp16") : appId;
    const TempFsStat tmpStat = probe("/tmp");

    const TempFsStat bootMenuRun = probe("/tmp/bootmenu/run");
    if (bootMenuRun.exists && ! bootMenuRun.readOnly && (! tmpStat.exists || bootMenuRun.devId != tmpStat.devId) &&
        bootMenuRun.availBytes >= kMinDedicatedTempFreeBytes)
    {
        return {"/tmp/bootmenu/run/" + effectiveAppId, true, bootMenuRun.availBytes};
    }

    const TempFsStat sp16Ram = probe("/dev/sp16-ram");
    if (sp16Ram.exists && ! sp16Ram.readOnly && (! tmpStat.exists || sp16Ram.devId != tmpStat.devId) &&
        sp16Ram.availBytes >= kMinDedicatedTempFreeBytes)
    {
        const TempFsStat devStat = probe("/dev");
        if (! devStat.exists || sp16Ram.devId != devStat.devId)
            return {"/dev/sp16-ram/" + effectiveAppId, true, sp16Ram.availBytes};
    }

    const std::uint64_t fallbackMax =
        isSmallQuotaTmpfs(tmpStat) ? std::min(kMaxStockTmpStagingBytes, tmpStat.availBytes) : tmpStat.availBytes;
    return {"/tmp/" + effectiveAppId, false, fallbackMax};
}

bool allowTempStaging(const std::string& tempDir, std::uint64_t requestedBytes, TempProbeFn probe) noexcept
{
    if (tempDir.empty())
        return false;
    if (probe == nullptr)
        probe = &probeTempFs;

    const TempFsStat st = probe(tempDir);
    if (! st.exists || st.readOnly || st.availBytes < requestedBytes)
        return false;
    if (requestedBytes > kMaxStockTmpStagingBytes && isSmallQuotaTmpfs(st))
        return false;
    return true;
}
} // namespace platform::imx6::io
