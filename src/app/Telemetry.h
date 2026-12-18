// Live telemetry snapshot (H-6): writes /tmp/livesp16/telemetry.json every 1 s in tmpfs and copies it to the USB
// stick only on clean exit. Header-only, message-thread only (never call from audio thread).
#pragma once

#include "base/os/Cpu.h"
#include "base/os/File.h"
#include "base/os/Memory.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace app
{
inline constexpr const char* kTelemetryTmpPath = "/tmp/livesp16/telemetry.json";

struct TelemetrySnapshot
{
    std::array<int, 4> cores {0, 0, 0, 0};
    int cpuOverall = 0;
    float dspLoad = -1.0f;
    std::uint64_t xruns = 0;
    std::uint64_t periods = 0;
    int periodFrames = 0;
    std::uint64_t rssKb = 0;
    double tempC = -1.0;
    std::uint64_t samplePoolBytes = 0;
    std::uint64_t onDemandFxBytes = 0;
    int scene = 1;
    int pattern = 1;
    std::uint64_t ampEnvelopeDropped = 0;
    std::uint64_t cmdDropped = 0;
    std::uint64_t installDropped = 0;
    std::uint64_t noteDropped = 0;
    std::uint64_t auxDrops = 0;    // PHONES / FILTER SEND periods the codec group dropped (hal::AudioStats, W6)
    std::uint64_t captureGaps = 0; // LINE IN / FILTER RETURN periods without fresh capture (W6)
    // SSOT-03: DevicePool / EngineBridge / voice-pool drop & pressure telemetry (message-thread relaxed reads).
    std::uint64_t devicePoolRetireFull = 0;
    std::uint64_t devicePoolFullDrops = 0;
    std::uint64_t devicePoolPooled = 0;
    std::uint64_t bridgeCmdDropped = 0;
    std::uint64_t bridgeInstallDropped = 0;
    std::uint64_t bridgeNoteDropped = 0;
    std::uint64_t voiceDroppedEvents = 0;
    std::uint64_t stretchLaneFallbacks = 0;
};

inline std::uint64_t readRssKb() noexcept
{
    std::ifstream in("/proc/self/statm");
    std::uint64_t sizePages = 0, rssPages = 0;
    if (! (in >> sizePages >> rssPages))
        return 0;
    const std::size_t pageBytes = base::os::pageSize();
    return (rssPages * static_cast<std::uint64_t>(pageBytes)) / 1024u;
}

inline double normalizeSocTempC(long long raw) noexcept
{
    return (raw >= 1000 || raw <= -1000) ? static_cast<double>(raw) / 1000.0 : static_cast<double>(raw);
}

inline bool writeTelemetryJson(const std::filesystem::path& path, const TelemetrySnapshot& s) noexcept
{
    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    const std::filesystem::path tmp = path.string() + ".tmp";
    std::FILE* f = std::fopen(tmp.c_str(), "w");
    if (f == nullptr)
        return false;
    const double dspPct =
        (s.dspLoad >= 0.0f && std::isfinite(s.dspLoad)) ? std::clamp(static_cast<double>(s.dspLoad) * 100.0, 0.0, 999.0) : -1.0;
    char tempBuf[32];
    if (s.tempC >= 0.0 && std::isfinite(s.tempC))
        std::snprintf(tempBuf, sizeof tempBuf, "%.1f", s.tempC);
    else
        std::snprintf(tempBuf, sizeof tempBuf, "null");
    const int n = std::fprintf(
        f,
        "{\n"
        "  \"c0\": %d,\n"
        "  \"c1\": %d,\n"
        "  \"c2\": %d,\n"
        "  \"c3\": %d,\n"
        "  \"cpu_pct\": %d,\n"
        "  \"dsp_load_pct\": %.1f,\n"
        "  \"xruns\": %llu,\n"
        "  \"periods\": %llu,\n"
        "  \"period_frames\": %d,\n"
        "  \"rss_kb\": %llu,\n"
        "  \"temp_c\": %s,\n"
        "  \"scene\": %d,\n"
        "  \"pattern\": %d,\n"
        "  \"amp_envelope_dropped\": %llu,\n"
        "  \"cmd_dropped\": %llu,\n"
        "  \"install_dropped\": %llu,\n"
        "  \"note_dropped\": %llu,\n"
        "  \"aux_drops\": %llu,\n"
        "  \"capture_gaps\": %llu,\n"
        "  \"sample_pool_bytes\": %llu,\n"
        "  \"on_demand_fx_bytes\": %llu,\n"
        "  \"device_pool_retire_full\": %llu,\n"
        "  \"device_pool_full_drops\": %llu,\n"
        "  \"device_pool_pooled\": %llu,\n"
        "  \"bridge_cmd_dropped\": %llu,\n"
        "  \"bridge_install_dropped\": %llu,\n"
        "  \"bridge_note_dropped\": %llu,\n"
        "  \"voice_dropped_events\": %llu,\n"
        "  \"stretch_lane_fallbacks\": %llu\n"
        "}\n",
        s.cores[0], s.cores[1], s.cores[2], s.cores[3], s.cpuOverall, dspPct,
        static_cast<unsigned long long>(s.xruns), static_cast<unsigned long long>(s.periods), s.periodFrames,
        static_cast<unsigned long long>(s.rssKb), tempBuf, s.scene, s.pattern,
        static_cast<unsigned long long>(s.ampEnvelopeDropped), static_cast<unsigned long long>(s.cmdDropped),
        static_cast<unsigned long long>(s.installDropped), static_cast<unsigned long long>(s.noteDropped),
        static_cast<unsigned long long>(s.auxDrops), static_cast<unsigned long long>(s.captureGaps),
        static_cast<unsigned long long>(s.samplePoolBytes), static_cast<unsigned long long>(s.onDemandFxBytes),
        static_cast<unsigned long long>(s.devicePoolRetireFull),
        static_cast<unsigned long long>(s.devicePoolFullDrops),
        static_cast<unsigned long long>(s.devicePoolPooled),
        static_cast<unsigned long long>(s.bridgeCmdDropped),
        static_cast<unsigned long long>(s.bridgeInstallDropped),
        static_cast<unsigned long long>(s.bridgeNoteDropped),
        static_cast<unsigned long long>(s.voiceDroppedEvents),
        static_cast<unsigned long long>(s.stretchLaneFallbacks));
    const bool ok = n > 0 && base::os::syncStdioFile(f);
    if (std::fclose(f) != 0 || ! ok)
    {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec)
    {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    if (path.has_parent_path())
        (void) base::os::syncDirectory(path.parent_path().string());
    return true;
}

inline bool copyTelemetryToStick(const std::filesystem::path& src, const std::string& stickDir) noexcept
{
    if (stickDir.empty())
        return false;
    std::error_code ec;
    if (! std::filesystem::exists(src, ec))
        return false;
    const std::filesystem::path dst = std::filesystem::path(stickDir) / "livesp16-telemetry.json";
    const std::filesystem::path tmp = dst.string() + ".tmp";
    if (! std::filesystem::copy_file(src, tmp, std::filesystem::copy_options::overwrite_existing, ec))
        return false;
    if (! base::os::syncFile(tmp.string()))
    {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    std::filesystem::rename(tmp, dst, ec);
    if (ec)
    {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    if (dst.has_parent_path())
        (void) base::os::syncDirectory(dst.parent_path().string());
    return true;
}
} // namespace app
