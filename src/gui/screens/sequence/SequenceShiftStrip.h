// SEQUENCE screen SHIFT-layer knob strip spec, local formatters, and column/turn helpers (B6B).
// Pure app::gui + app::base dependencies only (no model/ includes).
#pragma once

#include "base/Limits.h"
#include "gui/core/ColumnSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/widgets/ParamColumn.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string_view>

namespace gui::screens::seq_shift
{
inline constexpr std::array<std::string_view, 38> kCondLabels{
    "ALWAYS", "1ST", "!1ST", "1:2", "2:2", "1:3", "2:3", "3:3", "1:4", "2:4", "3:4", "4:4", "1:5",
    "2:5",    "3:5", "4:5",  "5:5", "1:6", "2:6", "3:6", "4:6", "5:6", "6:6", "1:7", "2:7", "3:7",
    "4:7",    "5:7", "6:7",  "7:7", "1:8", "2:8", "3:8", "4:8", "5:8", "6:8", "7:8", "8:8"};
inline constexpr std::array<std::string_view, 7> kResetLabels{"FREE",  "PAT",   "1 BAR", "2 BAR",
                                                              "4 BAR", "8 BAR", "16 BAR"};
inline constexpr std::array<std::string_view, 6> kRateLabels{"1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4"};
inline constexpr StripSpec kShiftStrip{
    "SEQ SHIFT",
    {"seq.offset", "seq.stepCond", "seq.stepProb", "seq.phaseReset", "seq.trackRate", "seq.trackLoopLen"},
    1u << 3};

inline int formatShift(const void*, float, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "\xE2\x80\xB9 \xE2\x80\xBA");
}
inline int formatCond(const void*, float v, char* buf, int n) noexcept
{
    const auto idx = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 37));
    const auto lbl = kCondLabels[idx];
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(lbl.size()),
                         lbl.data());
}
inline int formatProb(const void*, float v, char* buf, int n) noexcept
{
    const long iv = std::clamp(std::lround(v), 0L, 100L);
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld%%", iv);
}
inline int formatReset(const void*, float v, char* buf, int n) noexcept
{
    const auto idx = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 6));
    const auto lbl = kResetLabels[idx];
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(lbl.size()),
                         lbl.data());
}
inline int formatRate(const void*, float v, char* buf, int n) noexcept
{
    const auto idx = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 5));
    const auto lbl = kRateLabels[idx];
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(lbl.size()),
                         lbl.data());
}
inline int formatLoopLen(const void*, float v, char* buf, int n) noexcept
{
    const long iv = std::clamp(std::lround(v), 1L, static_cast<long>(base::kStepsPerPattern));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld ST", iv);
}

// Column 4: v1's seq.shift (relative; no model value behind it).
inline const ColumnSpec kShiftColumn = []
{
    ColumnSpec c;
    c.label = "SHIFT";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1000;
    c.maxValue = 1000;
    c.format = &formatShift;
    return c;
}();
inline const ColumnSpec kStepCondColumn = []
{
    ColumnSpec c;
    c.label = "CONDITION";
    c.kind = ColumnSpec::Kind::Enum;
    c.minValue = 0;
    c.maxValue = 37;
    c.format = &formatCond;
    return c;
}();
inline const ColumnSpec kStepProbColumn = []
{
    ColumnSpec c;
    c.label = "PROBABILITY";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = 0;
    c.maxValue = 100;
    c.defaultValue = 100;
    c.hasDefault = true;
    c.format = &formatProb;
    return c;
}();
inline const ColumnSpec kPhaseResetColumn = []
{
    ColumnSpec c;
    c.label = "RESET";
    c.kind = ColumnSpec::Kind::Enum;
    c.minValue = 0;
    c.maxValue = 6;
    c.format = &formatReset;
    return c;
}();
inline const ColumnSpec kTrackRateColumn = []
{
    ColumnSpec c;
    c.label = "RATE";
    c.kind = ColumnSpec::Kind::Enum;
    c.minValue = 0;
    c.maxValue = 5;
    c.defaultValue = 2;
    c.hasDefault = true;
    c.format = &formatRate;
    return c;
}();
inline const ColumnSpec kTrackLoopLenColumn = []
{
    ColumnSpec c;
    c.label = "LENGTH";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = 1;
    c.maxValue = static_cast<float>(base::kStepsPerPattern);
    c.defaultValue = static_cast<float>(kStepsPerBar);
    c.hasDefault = true;
    c.format = &formatLoopLen;
    return c;
}();

inline const ColumnSpec* findColumnSpec(std::string_view key) noexcept
{
    if (key == "seq.shift")
        return &kShiftColumn;
    if (key == "seq.stepCond")
        return &kStepCondColumn;
    if (key == "seq.stepProb")
        return &kStepProbColumn;
    if (key == "seq.phaseReset")
        return &kPhaseResetColumn;
    if (key == "seq.trackRate")
        return &kTrackRateColumn;
    if (key == "seq.trackLoopLen")
        return &kTrackLoopLenColumn;
    return nullptr;
}

inline void fillShiftColumn(int column, const SequenceView& v, std::uint64_t stepMask, ParamColumnModel& c,
                            std::array<char, 24>& text) noexcept
{
    c.disabled = false;
    c.readOnly = false;
    auto setFormatted = [&](int len)
    {
        const int clamped = std::clamp(len, 0, static_cast<int>(text.size()) - 1);
        c.valueText = std::string_view(text.data(), static_cast<std::size_t>(clamped));
    };
    if (column == 1 || column == 2)
    {
        int first = 0;
        bool mixed = false;
        int count = 0;
        auto inspect = [&](int i)
        {
            const int val = column == 1 ? static_cast<int>(v.stepCond[static_cast<std::size_t>(i)])
                                        : static_cast<int>(v.stepProb[static_cast<std::size_t>(i)]);
            if (count++ == 0)
                first = val;
            else if (val != first)
                mixed = true;
        };
        if (stepMask != 0)
        {
            for (int i = 0; i < base::kStepsPerPattern; ++i)
                if ((stepMask >> i & 1u) != 0)
                    inspect(i);
        }
        else
        {
            const int lim = std::clamp(v.length, 1, base::kStepsPerPattern);
            for (int i = 0; i < lim; ++i)
                inspect(i);
        }
        c.value = static_cast<float>(first);
        if (mixed)
            c.valueText = "\xE2\x80\x94"; // —
        else if (column == 1)
            setFormatted(formatCond(nullptr, c.value, text.data(), static_cast<int>(text.size())));
        else
            setFormatted(formatProb(nullptr, c.value, text.data(), static_cast<int>(text.size())));
    }
    else if (column == 3)
    {
        c.value = static_cast<float>(v.phaseReset);
        setFormatted(formatReset(nullptr, c.value, text.data(), static_cast<int>(text.size())));
    }
    else if (column == 4)
    {
        c.value = static_cast<float>(v.trackRate);
        setFormatted(formatRate(nullptr, c.value, text.data(), static_cast<int>(text.size())));
    }
    else if (column == 5)
    {
        c.value = static_cast<float>(v.trackLoopLen);
        setFormatted(std::snprintf(text.data(), text.size(), "%d ST", v.trackLoopLen));
    }
}

inline bool handleShiftTurn(int column, int detents, int track, const SequenceView& v, std::uint64_t stepMask,
                            ScreenHost& host)
{
    if (column == 1)
    {
        int base = static_cast<int>(v.hasTrackDefaults ? v.trackCond : v.stepCond[0]);
        if (stepMask != 0)
        {
            const int firstIdx = std::countr_zero(stepMask);
            if (firstIdx < base::kStepsPerPattern)
                base = static_cast<int>(v.stepCond[static_cast<std::size_t>(firstIdx)]);
        }
        const int next = std::clamp(base + detents, 0, 37);
        if (stepMask == 0)
            host.command({"seq.setStepCond", track, -1, next});
        else
            for (int i = 0; i < base::kStepsPerPattern; ++i)
                if ((stepMask >> i & 1u) != 0)
                    host.command({"seq.setStepCond", track, i, next});
        return true;
    }
    if (column == 2)
    {
        int base = static_cast<int>(v.hasTrackDefaults ? v.trackProb : v.stepProb[0]);
        if (stepMask != 0)
        {
            const int firstIdx = std::countr_zero(stepMask);
            if (firstIdx < base::kStepsPerPattern)
                base = static_cast<int>(v.stepProb[static_cast<std::size_t>(firstIdx)]);
        }
        const int next = std::clamp(base + detents, 0, 100);
        if (stepMask == 0)
            host.command({"seq.setStepProb", track, -1, next});
        else
            for (int i = 0; i < base::kStepsPerPattern; ++i)
                if ((stepMask >> i & 1u) != 0)
                    host.command({"seq.setStepProb", track, i, next});
        return true;
    }
    if (column == 3)
    {
        host.command({"seq.setPhaseReset", std::clamp(v.phaseReset + detents, 0, 6)});
        return true;
    }
    if (column == 4)
    {
        host.command({"seq.setTrackRate", track, std::clamp(v.trackRate + detents, 0, 5)});
        return true;
    }
    if (column == 5)
    {
        const int maxLen = std::max(1, v.length - v.trackLoopStart);
        host.command({"seq.setTrackLoop", track, v.trackLoopStart, std::clamp(v.trackLoopLen + detents, 1, maxLen)});
        return true;
    }
    return false;
}
} // namespace gui::screens::seq_shift
