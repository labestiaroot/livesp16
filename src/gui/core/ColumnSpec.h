// What a knob-strip column shows of a parameter (v1 drew core::ParamSpec directly): caption, kind, range and the value
// formatter. The GUI does not depend on where a value lives — a catalogue parameter (params::ParamSpec), an effect knob
// (fx descriptors) or a setting all become a ColumnSpec (gui/core/Columns.h makes them).
#pragma once

#include <cstdint>
#include <string_view>

namespace gui
{
struct ColumnSpec
{
    enum class Kind : std::uint8_t
    {
        Continuous,
        Integer,
        Enum,
        Bool
    };
    std::string_view label;
    Kind kind = Kind::Continuous;
    float minValue = 0.0f, maxValue = 1.0f;
    bool lockable = false;                    // the mod dot before the caption (UID-014, UID-165)
    bool bipolar = false;                     // the value track fills from the centre
    float coarseStep = 1.0f, fineStep = 1.0f; // per encoder detent, without / with SHIFT
    // Writes the value as the screen shows it; returns the length (as snprintf). Null: "%g".
    int (*format)(const void* ctx, float v, char* buf, int size) noexcept = nullptr;
    const void* ctx = nullptr;
    float defaultValue = 0.0f;
    bool hasDefault = false;

    float clamp(float v) const noexcept { return v < minValue ? minValue : (v > maxValue ? maxValue : v); }
    float normalised(float v) const noexcept
    {
        return maxValue > minValue ? (clamp(v) - minValue) / (maxValue - minValue) : 0.0f;
    }
    int formatValue(float v, char* buf, int size) const noexcept;
    // `detents` encoder steps (coarse, or fine with SHIFT), clamped; integral kinds stay integral (v1 ParamSpec::step).
    float step(float v, int detents, bool fine) const noexcept;
};
} // namespace gui
