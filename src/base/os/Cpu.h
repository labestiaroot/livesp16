// CPU facts and a cheap time stamp for load meters.
#pragma once

#include <cstdint>
#include <string>

namespace base::os
{
struct CpuFeatures
{
    bool neon = false;
    bool sse2 = false;
    bool avx2 = false;
};

int coreCount() noexcept;       // configured cores (≤ 64)
int onlineCoreCount() noexcept;
CpuFeatures cpuFeatures() noexcept;
std::string cpuModel();         // "ARMv7 Processor rev 10 (v7l)", "AMD Ryzen …" (from /proc/cpuinfo)

// A monotonic time stamp in nanoseconds for measuring short sections (load meters, benches). On systems with a vDSO
// this is clock_gettime; on the unit (no vDSO) the platform may replace it with the PMU cycle counter later.
std::int64_t stampNs() noexcept;
} // namespace base::os
