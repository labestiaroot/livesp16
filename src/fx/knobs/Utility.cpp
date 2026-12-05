// ParamSpecs of Utility ("utility"): gain, width, bassMonoFreq, balance, dcFilter, outTrim;
// options type1 (Phase) and type2 (Bass Mono).
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kGain{-120, 49};     // -60.0 .. +24.0 dB in 0.5 dB steps
constexpr Grid kWidth{0, 201};      // 0 .. 200 %
constexpr Grid kBassMono{50, 251};  // 50 .. 250 Hz
constexpr Grid kBalance{-100, 101}; // -100 .. +100 %
constexpr Grid kDcFilter{0, 101};   // 0 .. 100 % (>= 50 % enables 10 Hz DC blocker)
constexpr Grid kOutTrim{-120, 121}; // -12.0 .. +12.0 dB in 0.1 dB steps

int clip(int len, int n) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

int fmtGain(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kGain);
    const double db = static_cast<double>(i) * 0.5;
    if (i > 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%.1f dB", db), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f dB", db), n);
}

int fmtWidth(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kWidth)), n);
}

int fmtBassMono(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d Hz", stepIndex(v, kBassMono)), n);
}

int fmtBalance(float v, char* b, int n) noexcept
{
    const int bal = stepIndex(v, kBalance);
    if (bal == 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "C"), n);
    if (bal < 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d L", -bal), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d R", bal), n);
}

int fmtDcFilter(float v, char* b, int n) noexcept
{
    const int pct = stepIndex(v, kDcFilter);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%s (%d %%)", pct >= 50 ? "ON" : "OFF", pct), n);
}

int fmtOutTrim(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kOutTrim);
    const double db = static_cast<double>(i) * 0.1;
    if (i > 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%.1f dB", db), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f dB", db), n);
}

constexpr float kGainDef = 5.0f / 7.0f;
constexpr float kBassDef = 0.35f;

constexpr EffectParamDef kParams[] = {
    {.key = "gain",
     .label = "GAIN",
     .shortLabel = "GAIN",
     .k = 0,
     .free = kGain,
     .defInsert = kGainDef,
     .defSend = kGainDef,
     .defMaster = kGainDef,
     .format = &fmtGain},
    {.key = "width",
     .label = "WIDTH",
     .shortLabel = "WIDTH",
     .k = 1,
     .free = kWidth,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtWidth},
    {.key = "bassMonoFreq",
     .label = "BASS MONO",
     .shortLabel = "BASS FRQ",
     .k = 2,
     .free = kBassMono,
     .defInsert = kBassDef,
     .defSend = kBassDef,
     .defMaster = kBassDef,
     .format = &fmtBassMono},
    {.key = "balance",
     .label = "BALANCE",
     .shortLabel = "BALANCE",
     .k = 3,
     .free = kBalance,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtBalance},
    {.key = "dcFilter",
     .label = "DC FILTER",
     .shortLabel = "DC FLT",
     .k = 4,
     .free = kDcFilter,
     .format = &fmtDcFilter},
    {.key = "outTrim",
     .label = "OUT TRIM",
     .shortLabel = "TRIM",
     .k = 5,
     .free = kOutTrim,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtOutTrim},
};

constexpr std::string_view kPhaseLabels[] = {"NORM", "INV L", "INV R", "INV LR"};
constexpr std::string_view kBassMonoLabels[] = {"OFF", "ON"};

constexpr EffectOptionDef kOptions[] = {
    {.key = "type1", .label = "PHASE", .shortLabel = "PHASE", .enumLabels = kPhaseLabels},
    {.key = "type2", .label = "BASS MONO", .shortLabel = "BASS MN", .enumLabels = kBassMonoLabels},
};
} // namespace

const EffectParamSet kUtilityParamSet{
    "utility", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
