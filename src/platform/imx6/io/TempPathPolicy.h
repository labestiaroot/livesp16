// Unit temporary directory policy (TMPFS-QUOTA-TRAP): on stock SP-16 firmware, /tmp shares a 10 MiB tmpfs with
// /etc and /var. Exhausting /tmp crashes boot/system services. Prefer a dedicated tmpfs mount (/tmp/bootmenu/run or
// /dev/sp16-ram) when available with >= 32 MiB free, and otherwise cap staging to 2 MiB on small tmpfs.
#pragma once

#include <cstdint>
#include <string>

namespace platform::imx6::io
{
inline constexpr std::uint64_t kMinDedicatedTempFreeBytes = 32ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kStockTmpfsQuotaLimitBytes = 16ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kMaxStockTmpStagingBytes = 2ULL * 1024ULL * 1024ULL;

struct TempFsStat
{
    bool exists = false;
    std::uint64_t devId = 0;
    std::uint64_t totalBytes = 0;
    std::uint64_t availBytes = 0;
    bool readOnly = false;
};

using TempProbeFn = TempFsStat (*)(const std::string&) noexcept;

TempFsStat probeTempFs(const std::string& path) noexcept;

struct TempPathResolution
{
    std::string path;
    bool dedicatedTmpfs = false;
    std::uint64_t maxStagingBytes = 0;
};

TempPathResolution resolveUnitTempPath(const std::string& explicitTempDir, const std::string& appId,
                                       TempProbeFn probe = &probeTempFs);

bool allowTempStaging(const std::string& tempDir, std::uint64_t requestedBytes,
                      TempProbeFn probe = &probeTempFs) noexcept;
} // namespace platform::imx6::io
