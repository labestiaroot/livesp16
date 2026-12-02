// Parameter catalogue of PLUGIN (freesp16 PR #16; engine side fx/effects/Plugin.cpp, descriptor "plugin", knob
// fx.plugin.mix). Every slot kind; no SYNC form, no options. The plug-in's own parameters are not slot knobs: the
// encoders reach them through the plug-in's remote-control pages (the effect panel's PLUGIN page).
//   k5 MIX  0 … 100 % (the hosted effect's crossfade: dry 1 − v, wet v), 100 % in every slot (v1)
#include "fx/Knobs.h"

#include <cstdio>

namespace fx
{
namespace
{
constexpr Grid kPercent{0, 101};

int fmtPercent(float v, char* b, int n) noexcept
{
    const int len = std::snprintf(b, static_cast<std::size_t>(n), "%d %%", stepIndex(v, kPercent));
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

constexpr EffectParamDef kParams[] = {
    {.key = "mix",
     .label = "MIX",
     .shortLabel = "MIX",
     .k = 5,
     .free = kPercent,
     .defInsert = 1.0f,
     .defSend = 1.0f,
     .defMaster = 1.0f,
     .format = &fmtPercent},
};
} // namespace

const EffectParamSet kPluginParamSet{
    "plugin", kParams, {}, static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster), {}};
} // namespace fx
