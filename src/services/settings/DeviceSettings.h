// Typed view and hardware-level mapping over services::settings::Preferences for stage/device settings:
// linkStartStop (NET-01), proDjLinkEnabled (NET-01), stageLock (NET-01), lcdBrightness 1..5 (RED-07),
// touchDebounceFrames 3 vs 4 (TCH-02), and dacCurveMode Cube vs StockLut (DSF-03).
#pragma once

#include "services/settings/Preferences.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace services::settings
{
enum class DacCurveMode : std::uint8_t
{
    Cube = 0,
    StockLut = 1
};

inline constexpr std::array<std::uint8_t, 5> kLcdBacklightLevels{0x13u, 0x2cu, 0x5bu, 0x9eu, 0xf8u}; // RED-07

struct DeviceSettingsKeys
{
    static constexpr std::string_view kLinkStartStop = "settings.linkStartStop";
    static constexpr std::string_view kProDjLinkEnabled = "settings.proDjLinkEnabled";
    static constexpr std::string_view kStageLock = "settings.stageLock";
    static constexpr std::string_view kLcdBrightness = "settings.lcdBrightness";
    static constexpr std::string_view kTouchDebounceFrames = "settings.touchDebounceFrames";
    static constexpr std::string_view kDacCurveMode = "settings.dacCurveMode";
};

struct DeviceSettingsSnapshot
{
    bool linkStartStop = false;
    bool proDjLinkEnabled = false;
    bool stageLock = false;
    int lcdBrightness = 5;       // 1..5 (RED-07)
    int touchDebounceFrames = 4; // 3 or 4 (TCH-02)
    DacCurveMode dacCurveMode = DacCurveMode::StockLut;
    friend bool operator==(const DeviceSettingsSnapshot&, const DeviceSettingsSnapshot&) = default;
};

DeviceSettingsSnapshot readDeviceSettings(const Preferences& prefs) noexcept;
void writeDeviceSettings(Preferences& prefs, const DeviceSettingsSnapshot& s);

// Maps lcdBrightness 1..5 to calibrated IC7101 BD81A04EFV-M /dev/backlight ioctl level (RED-07).
std::uint8_t lcdBacklightValue(int level1To5) noexcept;
} // namespace services::settings
