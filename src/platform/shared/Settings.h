// Reading PlatformSettings values with defaults.
#pragma once

#include "hal/Platform.h"

#include <charconv>
#include <string>

namespace platform::shared
{
inline std::string setting(const hal::PlatformSettings& s, const std::string& key, std::string fallback = {})
{
    const auto it = s.find(key);
    return it == s.end() ? std::move(fallback) : it->second;
}

inline int settingInt(const hal::PlatformSettings& s, const std::string& key, int fallback)
{
    const auto it = s.find(key);
    if (it == s.end())
        return fallback;
    int v = fallback;
    const auto* b = it->second.data();
    const auto r = std::from_chars(b, b + it->second.size(), v);
    return r.ec == std::errc {} && r.ptr == b + it->second.size() ? v : fallback;
}

inline double settingDouble(const hal::PlatformSettings& s, const std::string& key, double fallback)
{
    const auto it = s.find(key);
    if (it == s.end())
        return fallback;
    double v = fallback;
    const auto* b = it->second.data();
    const auto r = std::from_chars(b, b + it->second.size(), v);
    return r.ec == std::errc {} && r.ptr == b + it->second.size() ? v : fallback;
}

inline bool settingBool(const hal::PlatformSettings& s, const std::string& key, bool fallback)
{
    const auto it = s.find(key);
    if (it == s.end())
        return fallback;
    const auto& v = it->second;
    if (v == "1" || v == "on" || v == "true" || v == "yes")
        return true;
    if (v == "0" || v == "off" || v == "false" || v == "no")
        return false;
    return fallback;
}
} // namespace platform::shared
