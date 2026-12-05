// ParamSpecs of Saturator ("saturator"): drive, tone, outTrim, bias, lowCut, mix;
// options type1 (Curve) and type2 (Oversampling).
#include "fx/Knobs.h"

#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kDrive{0, 361};   // 0.0 .. +36.0 dB in 0.1 dB steps
constexpr Grid kTone{-120, 121}; // -12.0 .. +12.0 dB in 0.1 dB steps
constexpr Grid kTrim{-240, 61};  // -24.0 .. +6.0 dB in 0.1 dB steps
constexpr Grid kBias{-100, 101}; // -100 .. +100 %
constexpr Grid kLowCut{20, 251}; // 20 .. 250 Hz
constexpr Grid kMix{0, 101};     // 0 .. 100 %

int clip(int len, int n) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

int fmtDrive(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%.1f dB", static_cast<double>(stepIndex(v, kDrive)) * 0.1),
                n);
}

int fmtTone(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kTone);
    const double db = static_cast<double>(i) * 0.1;
    if (i > 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%.1f dB", db), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f dB", db), n);
}

int fmtTrim(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kTrim);
    const double db = static_cast<double>(i) * 0.1;
    if (i > 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%.1f dB", db), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f dB", db), n);
}

int fmtBias(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kBias);
    if (i > 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%d %%", i), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", i), n);
}

int fmtLowCut(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d Hz", stepIndex(v, kLowCut)), n);
}

int fmtMix(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kMix)), n);
}

constexpr EffectParamDef kParams[] = {
    {.key = "drive", .label = "DRIVE", .shortLabel = "DRIVE", .k = 0, .free = kDrive, .format = &fmtDrive},
    {.key = "tone",
     .label = "TONE",
     .shortLabel = "TONE",
     .k = 1,
     .free = kTone,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtTone},
    {.key = "outTrim",
     .label = "OUT TRIM",
     .shortLabel = "TRIM",
     .k = 2,
     .free = kTrim,
     .defInsert = 0.8f,
     .defSend = 0.8f,
     .defMaster = 0.8f,
     .format = &fmtTrim},
    {.key = "bias",
     .label = "BIAS",
     .shortLabel = "BIAS",
     .k = 3,
     .free = kBias,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtBias},
    {.key = "lowCut", .label = "LOW CUT", .shortLabel = "LOW CUT", .k = 4, .free = kLowCut, .format = &fmtLowCut},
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

constexpr std::string_view kCurveLabels[] = {"SOFT CLIP", "TAPE", "TUBE", "WAVEFOLD", "DIGITAL"};
constexpr std::string_view kOsLabels[] = {"1X", "2X"};

constexpr EffectOptionDef kOptions[] = {
    {.key = "type1", .label = "CURVE", .shortLabel = "CURVE", .enumLabels = kCurveLabels},
    {.key = "type2", .label = "OVERSAMPLE", .shortLabel = "OS", .enumLabels = kOsLabels},
};
} // namespace

const EffectParamSet kSaturatorParamSet{
    "saturator", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
