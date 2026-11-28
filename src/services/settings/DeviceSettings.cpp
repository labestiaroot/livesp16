#include "services/settings/DeviceSettings.h"

#include <algorithm>
#include <cmath>

namespace services::settings
{
DeviceSettingsSnapshot readDeviceSettings(const Preferences& prefs) noexcept
{
    DeviceSettingsSnapshot s;
    s.linkStartStop = prefs.get(DeviceSettingsKeys::kLinkStartStop) >= 0.5f;
    s.proDjLinkEnabled = prefs.get(DeviceSettingsKeys::kProDjLinkEnabled) >= 0.5f;
    s.stageLock = prefs.get(DeviceSettingsKeys::kStageLock) >= 0.5f;
    s.lcdBrightness = std::clamp(static_cast<int>(std::lround(prefs.get(DeviceSettingsKeys::kLcdBrightness))), 1, 5);
    s.touchDebounceFrames =
        std::clamp(static_cast<int>(std::lround(prefs.get(DeviceSettingsKeys::kTouchDebounceFrames))), 3, 4);
    const int dacRaw = static_cast<int>(std::lround(prefs.get(DeviceSettingsKeys::kDacCurveMode)));
    s.dacCurveMode = dacRaw == 0 ? DacCurveMode::Cube : DacCurveMode::StockLut;
    return s;
}

void writeDeviceSettings(Preferences& prefs, const DeviceSettingsSnapshot& s)
{
    prefs.set(DeviceSettingsKeys::kLinkStartStop, s.linkStartStop ? 1.0f : 0.0f);
    prefs.set(DeviceSettingsKeys::kProDjLinkEnabled, s.proDjLinkEnabled ? 1.0f : 0.0f);
    prefs.set(DeviceSettingsKeys::kStageLock, s.stageLock ? 1.0f : 0.0f);
    prefs.set(DeviceSettingsKeys::kLcdBrightness, static_cast<float>(std::clamp(s.lcdBrightness, 1, 5)));
    prefs.set(DeviceSettingsKeys::kTouchDebounceFrames, static_cast<float>(std::clamp(s.touchDebounceFrames, 3, 4)));
    prefs.set(DeviceSettingsKeys::kDacCurveMode, s.dacCurveMode == DacCurveMode::Cube ? 0.0f : 1.0f);
}

std::uint8_t lcdBacklightValue(int level1To5) noexcept
{
    return kLcdBacklightLevels[static_cast<std::size_t>(std::clamp(level1To5, 1, 5) - 1)];
}
} // namespace services::settings
