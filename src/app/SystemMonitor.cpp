﻿#include "app/SystemMonitor.h"

#include "app/Telemetry.h"

#include "base/os/Cpu.h"

#if defined(APP_PLATFORM_linux) || defined(APP_PLATFORM_imx6)
#include "platform/shared/linux/system/SysfsSensors.h"
#endif

#include <algorithm>
#include <mutex>
#include <utility>

namespace app
{
namespace
{
int clampedCoreCount(int v) noexcept
{
    if (v < 0)
        v = 0;
    if (v > 4)
        v = 4;
    return v;
}
} // namespace

SystemMonitor::SystemMonitor() : sysfsRoot_("/sys")
{
#if defined(APP_PLATFORM_linux) || defined(APP_PLATFORM_imx6)
    ownedSensors_ = std::make_unique<platform::shared::linux_sys::SysfsSensors>(sysfsRoot_);
    sensors_ = ownedSensors_.get();
#endif
}

SystemMonitor::SystemMonitor(std::string sysfsRoot) : sysfsRoot_(std::move(sysfsRoot))
{
#if defined(APP_PLATFORM_linux) || defined(APP_PLATFORM_imx6)
    if (! sysfsRoot_.empty())
    {
        ownedSensors_ = std::make_unique<platform::shared::linux_sys::SysfsSensors>(sysfsRoot_);
        sensors_ = ownedSensors_.get();
    }
#endif
}

SystemMonitor::SystemMonitor(const char* sysfsRoot)
    : SystemMonitor(sysfsRoot == nullptr ? std::string{} : std::string(sysfsRoot))
{
}

SystemMonitor::SystemMonitor(const std::filesystem::path& sysfsRoot)
    : SystemMonitor(sysfsRoot.string())
{
}

SystemMonitor::SystemMonitor(hal::Sensors& sensors) : sensors_(&sensors) {}

SystemMonitor::SystemMonitor(hal::Sensors* sensors) : sensors_(sensors) {}

SystemMonitor::SystemMonitor(hal::Platform& platform) : sensors_(&platform.sensors()) {}

SystemMonitor::SystemMonitor(hal::Platform* platform) : sensors_(platform == nullptr ? nullptr : &platform->sensors()) {}

SystemMonitor::SystemMonitor(std::nullptr_t) {}

SystemMonitor::SystemMonitor(std::function<std::optional<float>()> tempReader, std::string sysfsRoot)
    : tempReader_(std::move(tempReader)), sysfsRoot_(std::move(sysfsRoot))
{
}

void SystemMonitor::setSensors(hal::Sensors* sensors)
{
    std::lock_guard lock(mutex_);
    sensors_ = sensors;
}

void SystemMonitor::setSysfsRoot(std::string root)
{
    std::lock_guard lock(mutex_);
    sysfsRoot_ = std::move(root);
    if (sensors_ == ownedSensors_.get())
        sensors_ = nullptr;
    ownedSensors_.reset();
#if defined(APP_PLATFORM_linux) || defined(APP_PLATFORM_imx6)
    if (! sysfsRoot_.empty() && sensors_ == nullptr && ! tempReader_)
    {
        ownedSensors_ = std::make_unique<platform::shared::linux_sys::SysfsSensors>(sysfsRoot_);
        sensors_ = ownedSensors_.get();
    }
#endif
}

void SystemMonitor::setTempReader(std::function<std::optional<float>()> reader)
{
    std::lock_guard lock(mutex_);
    tempReader_ = std::move(reader);
}

float SystemMonitor::readTemp() const
{
    if (tempReader_)
    {
        const auto v = tempReader_();
        if (! v.has_value())
            return -1.0f;
        return *v;
    }
    if (sensors_ != nullptr)
    {
        const auto v = sensors_->socTemperatureC();
        if (! v.has_value())
            return -1.0f;
        return *v;
    }
#if defined(APP_PLATFORM_linux) || defined(APP_PLATFORM_imx6)
    if (! sysfsRoot_.empty())
    {
        platform::shared::linux_sys::SysfsSensors s(sysfsRoot_);
        const auto v = s.socTemperatureC();
        if (! v.has_value())
            return -1.0f;
        return *v;
    }
#endif
    return -1.0f;
}

SystemSnapshot SystemMonitor::sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                        float tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                        std::uint64_t onDemandFxBytes)
{
    const auto loads = base::os::computeCoreLoads(prev, cur);
    SystemSnapshot s;
    s.cpuPct = loads.overall;
    s.corePct.fill(0);
    for (int i = 0; i < 4 && i < loads.count; ++i)
        s.corePct[static_cast<std::size_t>(i)] = loads.percent[static_cast<std::size_t>(i)];
    s.coreCount = loads.count > 0 ? clampedCoreCount(loads.count) : 0;
    s.tempC = tempC;
    s.rssKb = rssKb;
    s.samplePoolBytes = samplePoolBytes;
    s.onDemandFxBytes = onDemandFxBytes;
    return s;
}

SystemSnapshot SystemMonitor::sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                        double tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                        std::uint64_t onDemandFxBytes)
{
    return sampleFrom(prev, cur, static_cast<float>(tempC), rssKb, samplePoolBytes, onDemandFxBytes);
}

SystemSnapshot SystemMonitor::sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                        std::optional<float> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                        std::uint64_t onDemandFxBytes)
{
    if (! tempC.has_value())
        return sampleFrom(prev, cur, -1.0f, rssKb, samplePoolBytes, onDemandFxBytes);
    return sampleFrom(prev, cur, *tempC, rssKb, samplePoolBytes, onDemandFxBytes);
}

SystemSnapshot SystemMonitor::sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                        std::optional<double> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                        std::uint64_t onDemandFxBytes)
{
    if (! tempC.has_value())
        return sampleFrom(prev, cur, -1.0f, rssKb, samplePoolBytes, onDemandFxBytes);
    return sampleFrom(prev, cur, static_cast<float>(*tempC), rssKb, samplePoolBytes, onDemandFxBytes);
}

SystemSnapshot SystemMonitor::sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                        float tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                        std::uint64_t onDemandFxBytes)
{
    SystemSnapshot s = SystemMonitor::sampleFrom(prev, cur, tempC, rssKb, samplePoolBytes, onDemandFxBytes);
    {
        std::lock_guard lock(mutex_);
        prev_ = cur;
        hasPrev_ = true;
        latest_ = s;
    }
    return s;
}

SystemSnapshot SystemMonitor::sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                        double tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                        std::uint64_t onDemandFxBytes)
{
    return sampleFrom(prev, cur, static_cast<float>(tempC), rssKb, samplePoolBytes, onDemandFxBytes);
}

SystemSnapshot SystemMonitor::sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                        std::optional<float> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                        std::uint64_t onDemandFxBytes)
{
    if (! tempC.has_value())
        return sampleFrom(prev, cur, -1.0f, rssKb, samplePoolBytes, onDemandFxBytes);
    return sampleFrom(prev, cur, *tempC, rssKb, samplePoolBytes, onDemandFxBytes);
}

SystemSnapshot SystemMonitor::sampleFrom(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                                        std::optional<double> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                                        std::uint64_t onDemandFxBytes)
{
    if (! tempC.has_value())
        return sampleFrom(prev, cur, -1.0f, rssKb, samplePoolBytes, onDemandFxBytes);
    return sampleFrom(prev, cur, static_cast<float>(*tempC), rssKb, samplePoolBytes, onDemandFxBytes);
}

void SystemMonitor::sample(std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes)
{
    std::lock_guard lock(mutex_);
    base::os::ProcStatSample cur {};
    const bool ok = base::os::readProcStat(cur);
    base::os::CoreLoads loads {};
    if (ok && hasPrev_)
        loads = base::os::computeCoreLoads(prev_, cur);
    if (ok)
    {
        prev_ = cur;
        hasPrev_ = true;
    }
    const float temp = readTemp();
    const std::uint64_t rss = app::readRssKb();

    latest_.cpuPct = loads.overall;
    latest_.corePct.fill(0);
    for (int i = 0; i < 4 && i < loads.count; ++i)
        latest_.corePct[static_cast<std::size_t>(i)] = loads.percent[static_cast<std::size_t>(i)];
    if (loads.count > 0)
        latest_.coreCount = clampedCoreCount(loads.count);
    else if (ok)
        latest_.coreCount = clampedCoreCount(cur.count);
    else
        latest_.coreCount = clampedCoreCount(base::os::onlineCoreCount());
    if (latest_.coreCount == 0)
        latest_.coreCount = clampedCoreCount(base::os::coreCount());
    latest_.tempC = temp;
    latest_.rssKb = rss;
    latest_.samplePoolBytes = samplePoolBytes;
    latest_.onDemandFxBytes = onDemandFxBytes;
}

SystemSnapshot SystemMonitor::snapshot() const
{
    std::lock_guard lock(mutex_);
    return latest_;
}

void SystemMonitor::update(const SystemSnapshot& snap)
{
    std::lock_guard lock(mutex_);
    latest_ = snap;
}

void SystemMonitor::update(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur, float tempC,
                          std::uint64_t rssKb, std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes)
{
    const auto s = SystemMonitor::sampleFrom(prev, cur, tempC, rssKb, samplePoolBytes, onDemandFxBytes);
    std::lock_guard lock(mutex_);
    prev_ = cur;
    hasPrev_ = true;
    latest_ = s;
}

void SystemMonitor::update(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur, double tempC,
                          std::uint64_t rssKb, std::uint64_t samplePoolBytes, std::uint64_t onDemandFxBytes)
{
    update(prev, cur, static_cast<float>(tempC), rssKb, samplePoolBytes, onDemandFxBytes);
}

void SystemMonitor::update(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                          std::optional<float> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                          std::uint64_t onDemandFxBytes)
{
    if (! tempC.has_value())
        update(prev, cur, -1.0f, rssKb, samplePoolBytes, onDemandFxBytes);
    else
        update(prev, cur, *tempC, rssKb, samplePoolBytes, onDemandFxBytes);
}

void SystemMonitor::update(const base::os::ProcStatSample& prev, const base::os::ProcStatSample& cur,
                          std::optional<double> tempC, std::uint64_t rssKb, std::uint64_t samplePoolBytes,
                          std::uint64_t onDemandFxBytes)
{
    if (! tempC.has_value())
        update(prev, cur, -1.0f, rssKb, samplePoolBytes, onDemandFxBytes);
    else
        update(prev, cur, static_cast<float>(*tempC), rssKb, samplePoolBytes, onDemandFxBytes);
}

void SystemMonitor::reset()
{
    std::lock_guard lock(mutex_);
    prev_ = {};
    hasPrev_ = false;
    latest_ = {};
}

bool SystemMonitor::hasPrevious() const noexcept
{
    std::lock_guard lock(mutex_);
    return hasPrev_;
}

const base::os::ProcStatSample& SystemMonitor::previous() const noexcept
{
    return prev_;
}
} // namespace app
