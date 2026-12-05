// ParamSpecs of StudioComp ("studioComp"): threshold, ratio, attack, release, makeup, mix;
// options type1 (Mode), type2 (SC Filter), lookAhead (2 ms).
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kThreshold{-480, 1}; // -48.0 .. 0.0 dB in 0.1 dB steps
constexpr Grid kRatio{10, 201};     // 1.0:1 .. 20.0:1 in 0.1 steps
constexpr Grid kLog{0, 1001};
constexpr Grid kMakeup{0, 241};     // 0.0 .. +24.0 dB in 0.1 dB steps
constexpr Grid kMix{0, 101};        // 0 .. 100 %

int clip(int len, int n) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

int fmtThreshold(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f dB", static_cast<double>(stepIndex(v, kThreshold)) * 0.1),
                n);
}

int fmtRatio(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kRatio);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d.%d:1", i / 10, i % 10), n);
}

int fmtAttack(float v, char* b, int n) noexcept
{
    const double ms = 0.1 * std::pow(1000.0, static_cast<double>(stepIndex(v, kLog)) / 1000.0);
    if (ms < 10.0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.2f ms", ms), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f ms", ms), n);
}

int fmtRelease(float v, char* b, int n) noexcept
{
    const double ms = 10.0 * std::pow(100.0, static_cast<double>(stepIndex(v, kLog)) / 1000.0);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d ms", static_cast<int>(std::lround(ms))), n);
}

int fmtMakeup(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%.1f dB", static_cast<double>(stepIndex(v, kMakeup)) * 0.1),
                n);
}

int fmtMix(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kMix)), n);
}

constexpr float kRatioDef = 3.0f / 19.0f;
constexpr float kAttackDef = 2.0f / 3.0f;

constexpr EffectParamDef kParams[] = {
    {.key = "threshold",
     .label = "THRESHOLD",
     .shortLabel = "THRESH",
     .k = 0,
     .free = kThreshold,
     .defInsert = 1.0f,
     .defSend = 1.0f,
     .defMaster = 1.0f,
     .format = &fmtThreshold},
    {.key = "ratio",
     .label = "RATIO",
     .shortLabel = "RATIO",
     .k = 1,
     .free = kRatio,
     .defInsert = kRatioDef,
     .defSend = kRatioDef,
     .defMaster = kRatioDef,
     .format = &fmtRatio},
    {.key = "attack",
     .label = "ATTACK",
     .shortLabel = "ATTACK",
     .k = 2,
     .free = kLog,
     .defInsert = kAttackDef,
     .defSend = kAttackDef,
     .defMaster = kAttackDef,
     .format = &fmtAttack},
    {.key = "release",
     .label = "RELEASE",
     .shortLabel = "RELEASE",
     .k = 3,
     .free = kLog,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtRelease},
    {.key = "makeup", .label = "MAKEUP", .shortLabel = "MAKEUP", .k = 4, .free = kMakeup, .format = &fmtMakeup},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .free = kMix,
     .defInsert = 1.0f,
     .defSend = 1.0f,
     .defMaster = 1.0f,
     .format = &fmtMix},
};

constexpr std::string_view kModeLabels[] = {"PEAK", "RMS", "OPTO"};
constexpr std::string_view kScFilterLabels[] = {"OFF", "HPF 90", "HPF 180", "LISTEN"};

constexpr EffectOptionDef kOptions[] = {
    {.key = "type1", .label = "MODE", .shortLabel = "MODE", .enumLabels = kModeLabels},
    {.key = "type2", .label = "SC FILTER", .shortLabel = "SC FLT", .enumLabels = kScFilterLabels},
    {.key = "lookAhead", .label = "LOOK AHEAD", .shortLabel = "LOOK AHD"},
};
} // namespace

const EffectParamSet kStudioCompParamSet{
    "studioComp", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
