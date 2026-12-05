// ParamSpecs of StudioEq ("studioEq"): lowGain, lowFreq, midFreq, midGain, midQ, highGain;
// options type1 (Channel Mode) and type2 (Low Cut).
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kGain{-180, 181}; // -18.0 .. +18.0 dB in 0.1 dB steps
constexpr Grid kLog{0, 1001};

int clip(int len, int n) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

int fmtGain(float v, char* b, int n) noexcept
{
    const int i = stepIndex(v, kGain);
    const double db = static_cast<double>(i) * 0.1;
    if (i > 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%.1f dB", db), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f dB", db), n);
}

int fmtLowFreq(float v, char* b, int n) noexcept
{
    const double hz = 30.0 * std::pow(500.0 / 30.0, static_cast<double>(stepIndex(v, kLog)) / 1000.0);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d Hz", static_cast<int>(std::lround(hz))), n);
}

int fmtMidFreq(float v, char* b, int n) noexcept
{
    const double hz = 150.0 * std::pow(8000.0 / 150.0, static_cast<double>(stepIndex(v, kLog)) / 1000.0);
    if (hz >= 1000.0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.2f kHz", hz / 1000.0), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d Hz", static_cast<int>(std::lround(hz))), n);
}

int fmtQ(float v, char* b, int n) noexcept
{
    const double q = 0.3 * std::pow(10.0 / 0.3, static_cast<double>(stepIndex(v, kLog)) / 1000.0);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.2f", q), n);
}

constexpr EffectParamDef kParams[] = {
    {.key = "lowGain",
     .label = "LOW GAIN",
     .shortLabel = "LO GAIN",
     .k = 0,
     .free = kGain,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtGain},
    {.key = "lowFreq",
     .label = "LOW FREQ",
     .shortLabel = "LO FREQ",
     .k = 1,
     .free = kLog,
     .defInsert = 0.493f,
     .defSend = 0.493f,
     .defMaster = 0.493f,
     .format = &fmtLowFreq},
    {.key = "midFreq",
     .label = "MID FREQ",
     .shortLabel = "MID FREQ",
     .k = 2,
     .free = kLog,
     .defInsert = 0.477f,
     .defSend = 0.477f,
     .defMaster = 0.477f,
     .format = &fmtMidFreq},
    {.key = "midGain",
     .label = "MID GAIN",
     .shortLabel = "MID GAIN",
     .k = 3,
     .free = kGain,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtGain},
    {.key = "midQ",
     .label = "MID Q",
     .shortLabel = "MID Q",
     .k = 4,
     .free = kLog,
     .defInsert = 0.343f,
     .defSend = 0.343f,
     .defMaster = 0.343f,
     .format = &fmtQ},
    {.key = "highGain",
     .label = "HIGH GAIN",
     .shortLabel = "HI GAIN",
     .k = 5,
     .free = kGain,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtGain},
};

constexpr std::string_view kChModeLabels[] = {"STEREO", "MID/SIDE"};
constexpr std::string_view kLowCutLabels[] = {"OFF", "12 dB", "24 dB"};

constexpr EffectOptionDef kOptions[] = {
    {.key = "type1", .label = "CH MODE", .shortLabel = "MODE", .enumLabels = kChModeLabels},
    {.key = "type2", .label = "LOW CUT", .shortLabel = "LOW CUT", .enumLabels = kLowCutLabels},
};
} // namespace

const EffectParamSet kStudioEqParamSet{
    "studioEq", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
