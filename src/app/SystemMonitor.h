// Unified system monitor (PR-HF3): ONE source of truth for CPU / temperature / RAM & pools.
// Message-thread only: reads /proc/stat, sysfs thermal sensors and /proc/self/statm; never call from the audio thread.
#pragma once

#include "app/Telemetry.h"

#include "base/os/Cpu.h"

#include "hal/System.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace app
{
struct SystemSnapshot
{
    int cpuPct = 0;
    std::array<int, 4> corePct {0, 0, 0, 0};
    int coreCount = [] {
        int v = base::os::coreCount();
        if (v < 1)
            v = 1;
        if (v > 4)
            v = 4;
        return v;
    }();
    float tempC = -1.0f;
    std::uint64_t rssKb = 0;
    std::uint64_t samplePoolBytes = 0;
    std::uint64_t onDemandFxBytes = 0;
};

class SystemMonitor
{
public:
    SystemMonitor();
    explicit SystemMonitor(std::string sysfsRoot);
    explicit SystemMonitor(const char* sysfsRoot);
    explicit SystemMonitor(const std::filesystem::path& sysfsRoot);
    explicit SystemMonitor(hal::Sensors& sensors);
    explicit SystemMonitor(hal::Sensors* sensors);
    explicit SystemMonitor(hal::Platform& platform);
    explicit SystemMonitor(hal::Platform* platform);
    explicit SystemMonitor(std::nullptr_t);
    SystemMonitor(std::function<std::optional<float>()> tempReader, std::string sysfsRoot = {});

    SystemMonitor(const SystemMonitor&) = delete;
    SystemMonitor& operator=(const SystemMonitor&) = delete;

    void sample(std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes);

    SystemSnapshot snapshot() const;

    static SystemSnapshot sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                    float tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                    std::uint64_t onDemandFxBytes);
    static SystemSnapshot sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                    double tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                    std::uint64_t onDemandFxBytes);
    static SystemSnapshot sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                    std::optional<float> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                    std::uint64_t onDemandFxBytes);
    static SystemSnapshot sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                    std::optional<double> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                    std::uint64_t onDemandFxBytes);

    SystemSnapshot sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur, float tempC,
                             std::uint64_t rssKb, std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes);
    SystemSnapshot sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur, double tempC,
                             std::uint64_t rssKb, std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes);
    SystemSnapshot sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                             std::optional<float> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                             std::uint64_t onDemandFxBytes);
    SystemSnapshot sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                             std::optional<double> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                             std::uint64_t onDemandFxBytes);

    void update(const SystemSnapshot& snap);

    void update(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur, float tempC,
                std::uint64_t rssKb, std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes);
    void update(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur, double tempC,
                std::uint64_t rssKb, std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes);
    void update(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur, std::optional<float> tempC,
                std::uint64_t rssKb, std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes);
    void update(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur, std::optional<double> tempC,
                std::uint64_t rssKb, std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes);

    void setSensors(hal::Sensors* sensors);
    void setSysfsRoot(std::string root);
    void setTempReader(std::function<std::optional<float>()> reader);

    void reset();

    bool hasPrevious() const noexcept;
    const base::os::ProcStatSample& previous() const noexcept;

private:
    float readTemp() const;

    mutable std::mutex mutex_;
    hal::Sensors* sensors_ = nullptr;
    std::function<std::optional<float>()> tempReader_;
    std::string sysfsRoot_;
    std::unique_ptr<hal::Sensors> ownedSensors_;
    base::os::ProcStatSample prev_ {};
    bool hasPrev_ = false;
    SystemSnapshot latest_ {};
};
} // namespace app
