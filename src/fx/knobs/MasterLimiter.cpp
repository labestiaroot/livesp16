// ParamSpecs of MasterLimiter ("masterLimiter"): gain, ceiling, release, softClip, link, autoRel;
// option type1 (Mode).
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kGain{0, 241};      // 0.0 .. +24.0 dB in 0.1 dB steps
constexpr Grid kCeiling{-120, 1}; // -12.0 .. 0.0 dB in 0.1 dB steps
constexpr Grid kLog{0, 1001};
constexpr Grid kPercent{0, 101};

int clip(int len, int n) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

int fmtGain(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%.1f dB", static_cast<double>(stepIndex(v, kGain)) * 0.1),
                n);
}

int fmtCeiling(float v, char* b, int n) noexcept
{
    return clip(
        std::snprintf(b, static_cast<std::size_t>(n), "%.1f dB", static_cast<double>(stepIndex(v, kCeiling)) * 0.1), n);
}

int fmtRelease(float v, char* b, int n) noexcept
{
    const double ms = 10.0 * std::pow(100.0, static_cast<double>(stepIndex(v, kLog)) / 1000.0);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d ms", static_cast<int>(std::lround(ms))), n);
}

int fmtPercent(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)), n);
}

constexpr EffectParamDef kParams[] = {
    {.key = "gain", .label = "GAIN", .shortLabel = "GAIN", .k = 0, .free = kGain, .format = &fmtGain},
    {.key = "ceiling",
     .label = "CEILING",
     .shortLabel = "CEIL",
     .k = 1,
     .free = kCeiling,
     .defInsert = 0.975f,
     .defSend = 0.975f,
     .defMaster = 0.975f,
     .format = &fmtCeiling},
    {.key = "release",
     .label = "RELEASE",
     .shortLabel = "RELEASE",
     .k = 2,
     .free = kLog,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtRelease},
    {.key = "softClip", .label = "SOFT CLIP", .shortLabel = "CLIP", .k = 3, .free = kPercent, .format = &fmtPercent},
    {.key = "link",
     .label = "LINK",
     .shortLabel = "LINK",
     .k = 4,
     .free = kPercent,
     .defInsert = 1.0f,
     .defSend = 1.0f,
     .defMaster = 1.0f,
     .format = &fmtPercent},
    {.key = "autoRel",
     .label = "AUTO REL",
     .shortLabel = "AUTO RL",
     .k = 5,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtPercent},
};

constexpr std::string_view kModeLabels[] = {"TRANSPARENT", "PUNCH", "CLIP+LIMIT"};

constexpr EffectOptionDef kOptions[] = {
    {.key = "type1", .label = "MODE", .shortLabel = "MODE", .enumLabels = kModeLabels},
};
} // namespace

const EffectParamSet kMasterLimiterParamSet{
    "masterLimiter", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
