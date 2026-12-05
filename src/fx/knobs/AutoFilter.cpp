// ParamSpecs of AutoFilter ("autoFilter"): cutoff, resonance, drive, envAmt, lfoRate (Family::Phaser + sync), mix;
// options type1 (Topology), type2 (LFO), sync (Bool).
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kLog{0, 1001};
constexpr Grid kRes{0, 101};
constexpr Grid kDrive{0, 241};    // 0.0 .. +24.0 dB in 0.1 dB steps
constexpr Grid kEnv{-100, 101};   // -100 .. +100 %
constexpr Grid kMix{0, 101};

int clip(int len, int n) noexcept
{
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

int fmtCutoff(float v, char* b, int n) noexcept
{
    const double hz = 20.0 * std::pow(1000.0, static_cast<double>(stepIndex(v, kLog)) / 1000.0);
    if (hz >= 1000.0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), hz < 10000.0 ? "%.2f kHz" : "%.1f kHz", hz / 1000.0),
                    n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d Hz", static_cast<int>(std::lround(hz))), n);
}

int fmtPercent(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kRes)), n);
}

int fmtDrive(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%.1f dB", static_cast<double>(stepIndex(v, kDrive)) * 0.1),
                n);
}

int fmtEnv(float v, char* b, int n) noexcept
{
    const int e = stepIndex(v, kEnv);
    if (e > 0)
        return clip(std::snprintf(b, static_cast<std::size_t>(n), "+%d %%", e), n);
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", e), n);
}

int fmtMix(float v, char* b, int n) noexcept
{
    return clip(std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kMix)), n);
}

constexpr float kCutoffDef = 0.926f;
constexpr float kRateDef = 99.0f / 999.0f;

constexpr EffectParamDef kParams[] = {
    {.key = "cutoff",
     .label = "CUTOFF",
     .shortLabel = "CUTOFF",
     .k = 0,
     .free = kLog,
     .defInsert = kCutoffDef,
     .defSend = kCutoffDef,
     .defMaster = kCutoffDef,
     .format = &fmtCutoff},
    {.key = "resonance", .label = "RESONANCE", .shortLabel = "RESO", .k = 1, .free = kRes, .format = &fmtPercent},
    {.key = "drive", .label = "DRIVE", .shortLabel = "DRIVE", .k = 2, .free = kDrive, .format = &fmtDrive},
    {.key = "envAmt",
     .label = "ENV AMT",
     .shortLabel = "ENV AMT",
     .k = 3,
     .free = kEnv,
     .defInsert = 0.5f,
     .defSend = 0.5f,
     .defMaster = 0.5f,
     .bipolar = true,
     .format = &fmtEnv},
    {.key = "lfoRate",
     .label = "LFO RATE",
     .shortLabel = "LFO RT",
     .k = 4,
     .free = {1, 1001},
     .sync = {0, 12},
     .family = Family::Phaser,
     .defInsert = kRateDef,
     .defSend = kRateDef,
     .defMaster = kRateDef},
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

constexpr std::string_view kTopoLabels[] = {"SVF LP12", "SVF HP12", "SVF BP12", "SVF NOTCH", "LADDER 24"};
constexpr std::string_view kLfoLabels[] = {"OFF", "SINE 25%", "SINE 60%", "TRI 50%", "S&H 50%"};

constexpr EffectOptionDef kOptions[] = {
    {.key = "type1", .label = "TOPOLOGY", .shortLabel = "TOPO", .enumLabels = kTopoLabels},
    {.key = "type2", .label = "LFO", .shortLabel = "LFO", .enumLabels = kLfoLabels},
    {.key = "sync", .label = "SYNC", .shortLabel = "SYNC"},
};
} // namespace

const EffectParamSet kAutoFilterParamSet{
    "autoFilter", kParams, kOptions, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
