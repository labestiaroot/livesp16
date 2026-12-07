// ParamSpecs of MultiDelay ("multiDelay"): time (Family::SendDelay + sync), feedback, tone, mod, spread, mix;
// options type1 (Algorithm 0..5), sync (Bool).
#include "fx/Knobs.h"

#include <cstdio>

namespace fx
{
extern const EffectParamSet kMultiDelayParamSet;

namespace
{
constexpr Grid kTime{10, 2001};
constexpr Grid kPercent{0, 101};
constexpr Grid kTone{-100, 101};

int clip(int len, int n) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

int fmtTime(float v, char* b, int n) noexcept
{
    if (b == nullptr || n <= 0)
        return 0;
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d ms", stepIndex(v, kTime)), n);
}

int fmtPercent(float v, char* b, int n) noexcept
{
    if (b == nullptr || n <= 0)
        return 0;
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)), n);
}

int fmtTone(float v, char* b, int n) noexcept
{
    if (b == nullptr || n <= 0)
        return 0;
    const int t = stepIndex(v, kTone);
    if (t > 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%d %%", t), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", t), n);
}

constexpr float kTimeDefault = 490.0f / 1990.0f; // 500 ms

constexpr EffectParamDef kParams[] = {
    {.key = "time",
     .label = "TIME",
     .shortLabel = "TIME",
     .k = 0,
     .free = kTime,
     .sync = {0, 8},
     .family = Family::SendDelay,
     .defInsert = kTimeDefault,
     .defSend = kTimeDefault,
     .defMaster = kTimeDefault,
     .format = &fmtTime},
    {.key = "feedback",
     .label = "FEEDBACK",
     .shortLabel = "FEEDBK",
     .k = 1,
     .free = kPercent,
     .defInsert = 0.45f,
     .defSend = 0.45f,
     .defMaster = 0.45f,
     .format = &fmtPercent},
    {.key = "tone",
     .label = "TONE",
     .shortLabel = "TONE",
     .k = 2,
     .free = kTone,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtTone},
    {.key = "mod",
     .label = "MOD / WOW",
     .shortLabel = "MOD",
     .k = 3,
     .free = kPercent,
     .defInsert = 0.25f,
     .defSend = 0.25f,
     .defMaster = 0.25f,
     .format = &fmtPercent},
    {.key = "spread",
     .label = "SPREAD",
     .shortLabel = "SPREAD",
     .k = 4,
     .free = kPercent,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .format = &fmtPercent},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .free = kPercent,
     .defInsert = 0.35f,
     .defSend = 1.0f,
     .defMaster = 0.35f,
     .format = &fmtPercent},
};

constexpr std::string_view kAlgoLabels[] = {"DIGITAL", "PING PONG", "TAPE WARM", "BBD ANALOG", "DUAL TAP", "DIFFUSED"};

constexpr EffectOptionDef kOptions[] = {
    {.key = "type1", .label = "ALGORITHM", .shortLabel = "ALGO", .enumLabels = kAlgoLabels},
    {.key = "sync", .label = "SYNC", .shortLabel = "SYNC"},
};
} // namespace

const EffectParamSet kMultiDelayParamSet{
    "multiDelay", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
