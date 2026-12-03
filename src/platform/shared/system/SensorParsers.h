// Pure, OS-neutral sensor classification and passive GPIO readout parsers (host-testable across all platforms).
#pragma once

#include <cctype>
#include <cstdint>
#include <optional>
#include <string_view>

namespace platform::shared
{
inline constexpr float kThermalCautionC = 80.0f;
inline constexpr float kThermalClearC = 75.0f;

enum class ThermalState : std::uint8_t
{
    Unknown,
    Normal,
    Caution,
};

constexpr ThermalState classifyThermal(std::optional<float> tempC) noexcept
{
    if (! tempC)
        return ThermalState::Unknown;
    if (*tempC >= kThermalCautionC)
        return ThermalState::Caution;
    if (*tempC < kThermalCautionC)
        return ThermalState::Normal;
    return ThermalState::Unknown;
}

// Sysfs /sys/class/gpio/gpio110/value: active-LOW overcurrent ('0' -> true, '1' -> false).
inline bool parseGpioSysfsValue(std::string_view valueText) noexcept
{
    std::size_t lo = 0;
    std::size_t hi = valueText.size();
    while (lo < hi && std::isspace(static_cast<unsigned char>(valueText[lo])))
        ++lo;
    while (hi > lo && std::isspace(static_cast<unsigned char>(valueText[hi - 1])))
        --hi;
    return valueText.substr(lo, hi - lo) == "0";
}

namespace detail
{
inline bool equalsAsciiIgnoreCase(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

inline bool containsUsbOcLabel(std::string_view line) noexcept
{
    constexpr std::string_view kLabel = "USB_H1_OC";
    if (line.size() < kLabel.size())
        return false;
    for (std::size_t i = 0; i + kLabel.size() <= line.size(); ++i)
    {
        if (equalsAsciiIgnoreCase(line.substr(i, kLabel.size()), kLabel))
            return true;
    }
    return false;
}

inline bool containsGpio110Token(std::string_view line) noexcept
{
    constexpr std::string_view kPin = "gpio-110";
    std::size_t pos = 0;
    while ((pos = line.find(kPin, pos)) != std::string_view::npos)
    {
        const bool leftOk = (pos == 0) || std::isspace(static_cast<unsigned char>(line[pos - 1]));
        const std::size_t after = pos + kPin.size();
        const bool rightOk = (after >= line.size()) || ! std::isdigit(static_cast<unsigned char>(line[after]));
        if (leftOk && rightOk)
            return true;
        pos = after;
    }
    return false;
}

inline bool isUsbOcDebugLine(std::string_view line) noexcept
{
    return containsGpio110Token(line) || containsUsbOcLabel(line);
}

// Tokenize whitespace and parentheses to isolate "lo" / "hi" level tokens reliably.
inline std::optional<bool> parseDebugGpioLineLevel(std::string_view line) noexcept
{
    auto isSep = [](unsigned char ch) noexcept { return std::isspace(ch) != 0 || ch == '(' || ch == ')'; };
    std::size_t i = 0;
    while (i < line.size())
    {
        while (i < line.size() && isSep(static_cast<unsigned char>(line[i])))
            ++i;
        if (i >= line.size())
            break;
        std::size_t j = i;
        while (j < line.size() && ! isSep(static_cast<unsigned char>(line[j])))
            ++j;
        const std::string_view tok = line.substr(i, j - i);
        if (tok == "lo")
            return true;
        if (tok == "hi")
            return false;
        i = j;
    }
    return std::nullopt;
}
} // namespace detail

// Passive /sys/kernel/debug/gpio readout for GPIO 110 (USB_H1_OC, active-LOW): returns true on fault ("lo").
inline std::optional<bool> findUsbOvercurrentDebugGpio(std::string_view debugGpioText) noexcept
{
    std::size_t start = 0;
    while (start < debugGpioText.size())
    {
        const std::size_t nl = debugGpioText.find('\n', start);
        const std::size_t end = (nl == std::string_view::npos) ? debugGpioText.size() : nl;
        const std::string_view line = debugGpioText.substr(start, end - start);
        if (detail::isUsbOcDebugLine(line))
        {
            if (const auto fault = detail::parseDebugGpioLineLevel(line))
                return *fault;
        }
        if (nl == std::string_view::npos)
            break;
        start = nl + 1;
    }
    return std::nullopt;
}

inline bool parseUsbOvercurrentDebugGpio(std::string_view debugGpioText) noexcept
{
    return findUsbOvercurrentDebugGpio(debugGpioText).value_or(false);
}
} // namespace platform::shared
