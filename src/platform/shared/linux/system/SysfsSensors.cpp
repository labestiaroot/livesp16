#include "platform/shared/linux/system/SysfsSensors.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace platform::shared::linux_sys
{
namespace
{
namespace fs = std::filesystem;

std::string firstLine(const fs::path& p)
{
    std::ifstream in(p);
    std::string s;
    std::getline(in, s);
    return s;
}

std::string readTextBounded(const fs::path& p, std::size_t maxBytes = 65536)
{
    std::ifstream in(p);
    if (! in.is_open())
        return {};
    std::string out;
    std::string line;
    while (out.size() < maxBytes && std::getline(in, line))
    {
        out.append(line);
        out.push_back('\n');
    }
    return out;
}

std::optional<long long> readNumber(const std::string& path)
{
    if (path.empty())
        return std::nullopt;
    const auto s = firstLine(path);
    if (s.empty())
        return std::nullopt;
    char* end = nullptr;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (end == s.c_str())
        return std::nullopt;
    return v;
}

template <typename Pred>
std::string findIn(const fs::path& dir, const char* nameFile, const char* valueFile, Pred match)
{
    std::error_code ec;
    std::string best;
    std::string bestName;
    for (const auto& e : fs::directory_iterator(dir, ec))
    {
        const auto name = firstLine(e.path() / nameFile);
        if (! match(name) || ! fs::exists(e.path() / valueFile, ec))
            continue;
        // Deterministic among several matches: the lowest-numbered entry.
        const auto entry = e.path().filename().string();
        if (best.empty() || entry < bestName)
        {
            best = (e.path() / valueFile).string();
            bestName = entry;
        }
    }
    return best;
}
} // namespace

SysfsSensors::SysfsSensors(std::string root) : root_(std::move(root))
{
    const auto isCpuHwmon = [](const std::string& n)
    { return n == "k10temp" || n == "coretemp" || n == "zenpower" || n == "cpu_thermal" || n == "cpu-thermal"; };
    const auto isCpuZone = [](const std::string& n)
    {
        return n == "x86_pkg_temp" || n == "cpu-thermal" || n == "cpu_thermal" || n == "soc_thermal" ||
               n == "cpu0-thermal" || n == "imx_thermal_zone";
    };
    temperatureFile_ = findIn(fs::path(root_) / "class/hwmon", "name", "temp1_input", isCpuHwmon);
    if (temperatureFile_.empty())
        temperatureFile_ = findIn(fs::path(root_) / "class/thermal", "type", "temp", isCpuZone);
    if (temperatureFile_.empty())
    {
        std::error_code ec;
        const auto zone0 = fs::path(root_) / "class/thermal/thermal_zone0/temp";
        if (fs::exists(zone0, ec))
            temperatureFile_ = zone0.string();
    }
}

std::optional<float> SysfsSensors::socTemperatureC()
{
    const auto milli = readNumber(temperatureFile_);
    if (! milli)
        return std::nullopt;
    if (*milli >= 1000 || *milli <= -1000)
        return static_cast<float>(*milli) / 1000.0f;
    return static_cast<float>(*milli);
}

std::optional<float> SysfsSensors::cpuFrequencyMHz(int core)
{
    if (core < 0)
        return std::nullopt;
    const auto khz = readNumber(root_ + "/devices/system/cpu/cpu" + std::to_string(core) + "/cpufreq/scaling_cur_freq");
    if (! khz)
        return std::nullopt;
    return static_cast<float>(*khz) / 1000.0f;
}

bool SysfsSensors::usbOvercurrent()
{
    // Passive read-only inspection via debugfs / sysfs only (H-05: never touches chardev).
    if (const auto debugText = readTextBounded(fs::path(root_) / "kernel/debug/gpio"); ! debugText.empty())
    {
        if (const auto fault = platform::shared::findUsbOvercurrentDebugGpio(debugText))
            return *fault;
    }
    const auto valLine = firstLine(fs::path(root_) / "class/gpio/gpio110/value");
    if (valLine.empty())
        return false;
    return parseGpioSysfsValue(valLine);
}
} // namespace platform::shared::linux_sys
