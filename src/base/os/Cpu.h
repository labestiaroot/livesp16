// CPU facts and a cheap time stamp for load meters.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace base::os
{
struct CpuFeatures
{
    bool neon = false;
    bool sse2 = false;
    bool avx2 = false;
};

inline constexpr int kMaxStatCores = 8;

struct ProcStatSample
{
    std::array<std::uint64_t, kMaxStatCores> busy {};
    std::array<std::uint64_t, kMaxStatCores> total {};
    std::uint64_t aggBusy = 0, aggTotal = 0;
    int count = 0;
};

struct CoreLoads
{
    std::array<int, kMaxStatCores> percent {};
    int count = 0;
    int overall = 0;
};

int coreCount() noexcept;       // configured cores (≤ 64)
int onlineCoreCount() noexcept;
CpuFeatures cpuFeatures() noexcept;
std::string cpuModel();         // "ARMv7 Processor rev 10 (v7l)", "AMD Ryzen …" (from /proc/cpuinfo)

// Pure /proc/stat parser and per-core load calculation (no I/O, no allocation).
ProcStatSample parseProcStat(std::string_view text) noexcept;
CoreLoads computeCoreLoads(const ProcStatSample& prev, const ProcStatSample& cur) noexcept;
// Reads /proc/stat on Linux (message/console thread only; NEVER call from audio thread). Returns false on non-Linux.
bool readProcStat(ProcStatSample& out) noexcept;

// A monotonic time stamp in nanoseconds for measuring short sections (load meters, benches). On systems with a vDSO
// this is clock_gettime; on the unit (no vDSO) the platform may replace it with the PMU cycle counter later.
std::int64_t stampNs() noexcept;
} // namespace base::os
