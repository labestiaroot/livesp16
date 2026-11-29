// CPU temperature and frequency from sysfs (plan §13.2 "Sensors", for the CPU meter / temperature readout): the CPU's
// hwmon sensor (k10temp, coretemp, zenpower, cpu_thermal …), else a CPU thermal zone (x86_pkg_temp, cpu-thermal,
// soc_thermal …), else thermal_zone0; cpufreq's scaling_cur_freq per core. The sysfs root is a parameter so tests run
// on a fixture tree. The files are found once, read on every call (message thread).
#pragma once

#include "hal/System.h"

#include <string>

namespace platform::shared::linux_sys
{
class SysfsSensors final : public hal::Sensors
{
public:
    explicit SysfsSensors(std::string root = "/sys");
    std::optional<float> socTemperatureC() override;
    std::optional<float> cpuFrequencyMHz(int core) override;
    const std::string& temperatureSource() const noexcept { return temperatureFile_; } // empty: none found

private:
    std::string root_;
    std::string temperatureFile_;
};
} // namespace platform::shared::linux_sys
