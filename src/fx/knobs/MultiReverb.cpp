// ParamSpecs of MultiReverb ("multiReverb"): decay, preDelay, damping, size, mod, mix;
// option type1 (Algorithm: Hall, Room, Plate, Chamber, Shimmer, SpringNonLinear).
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kDecay{0, 1001};
constexpr Grid kPercent{0, 101};

int clip(int len, int n) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

int fmtDecay(float v, char* b, int n) noexcept
{
    if (b == nullptr || n <= 0)
        return 0;
    const double x = static_cast<double>(stepIndex(v, kDecay)) / 1000.0;
    const double s = 0.05 * std::pow(600.0, x);
    if (s < 10.0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.2f s", s), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f s", s), n);
}

int fmtPreDelay(float v, char* b, int n) noexcept
{
    if (b == nullptr || n <= 0)
        return 0;
    const double ms = static_cast<double>(stepIndex(v, kPercent));
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f ms", ms), n);
}

int fmtDamping(float v, char* b, int n) noexcept
{
    if (b == nullptr || n <= 0)
        return 0;
    const double x = 1.0 - static_cast<double>(stepIndex(v, kPercent)) / 100.0;
    const double hz = 1000.0 * std::pow(18.0, x);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f kHz", hz / 1000.0), n);
}

int fmtPercent(float v, char* b, int n) noexcept
{
    if (b == nullptr || n <= 0)
        return 0;
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent)), n);
}

constexpr EffectParamDef kParams[] = {
    {.key = "decay",
     .label = "DECAY",
     .shortLabel = "DECAY",
     .k = 0,
     .free = kDecay,
     .defInsert = 0.50f,
     .defSend = 0.65f,
     .defMaster = 0.40f,
     .format = &fmtDecay},
    {.key = "preDelay",
     .label = "PRE DELAY",
     .shortLabel = "PRE DLY",
     .k = 1,
     .free = kPercent,
     .defInsert = 0.05f,
     .defSend = 0.15f,
     .defMaster = 0.05f,
     .format = &fmtPreDelay},
    {.key = "damping",
     .label = "DAMPING",
     .shortLabel = "DAMPING",
     .k = 2,
     .free = kPercent,
     .defInsert = 0.35f,
     .defSend = 0.30f,
     .defMaster = 0.40f,
     .format = &fmtDamping},
    {.key = "size",
     .label = "SIZE",
     .shortLabel = "SIZE",
     .k = 3,
     .free = kPercent,
     .defInsert = 0.50f,
     .defSend = 0.65f,
     .defMaster = 0.45f,
     .format = &fmtPercent},
    {.key = "mod",
     .label = "MOD / SHIM",
     .shortLabel = "MOD/SHM",
     .k = 4,
     .free = kPercent,
     .defInsert = 0.45f,
     .defSend = 0.45f,
     .defMaster = 0.45f,
     .format = &fmtPercent},
    {.key = "mix",
     .label = "MIX RATIO",
     .shortLabel = "MIX",
     .k = 5,
     .free = kPercent,
     .defInsert = 0.30f,
     .defSend = 1.0f,
     .defMaster = 0.35f,
     .format = &fmtPercent},
};

constexpr std::string_view kAlgoLabels[] = {"HALL", "ROOM", "PLATE", "CHAMBER", "SHIMMER", "SPRING NL"};

constexpr EffectOptionDef kOptions[] = {
    {.key = "type1", .label = "ALGORITHM", .shortLabel = "ALGO", .enumLabels = kAlgoLabels},
};
} // namespace

extern const EffectParamSet kMultiReverbParamSet{
    "multiReverb", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
