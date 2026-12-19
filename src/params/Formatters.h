// Shared column value formatters for UTILITY and backend settings (PR-R1).
// Eliminates duplication between app/SettingsValues.cpp and gui/screens/utility/SettingsColumns.cpp.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string_view>

namespace params
{
struct EnumLabels
{
    const std::string_view* text;
    int count;
};

inline int formatLabel(const void* ctx, float v, char* buf, int n) noexcept
{
    const auto& l = *static_cast<const EnumLabels*>(ctx);
    const long i = std::lround(v);
    const auto size = static_cast<std::size_t>(n > 0 ? n : 0);
    if (i < 0 || i >= l.count)
        return std::snprintf(buf, size, "%ld", i);
    const auto s = l.text[i];
    return std::snprintf(buf, size, "%.*s", static_cast<int>(s.size()), s.data());
}

inline int formatOffOn(const void*, float v, char* buf, int n) noexcept
{
    static constexpr std::string_view kOffOn[] = {"OFF", "ON"};
    static constexpr EnumLabels kLabels {kOffOn, 2};
    return formatLabel(&kLabels, v, buf, n);
}

inline int formatInteger(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}

inline int formatNudgePercent(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld%%", std::lround(v));
}
} // namespace params
