#include "fx/EffectRegistry.h"

#include "fx/effects/Effects.h"

namespace fx
{
EffectRegistry& EffectRegistry::builtin()
{
    static EffectRegistry registry = []
    {
        EffectRegistry r;
        r.add(effects::kAutoFilterEffect);
        r.add(effects::kChorusEffect);
        r.add(effects::kCompressorEffect);
        r.add(effects::kDistortionEffect);
        r.add(effects::kDuckerEffect);
        r.add(effects::kFlangerEffect);
        r.add(effects::kGainTestEffect);
        r.add(effects::kInsertDelayEffect);
        r.add(effects::kLoFiEffect);
        r.add(effects::kMasterLimiterEffect);
        r.add(effects::kMultiDelayEffect);
        r.add(effects::kMultiModeFilterEffect);
        r.add(effects::kMultiReverbEffect);
        r.add(effects::kNoneEffect);
        r.add(effects::kParametricEqEffect);
        r.add(effects::kPhaserEffect);
        r.add(effects::kPluginEffect);
        r.add(effects::kReverbEffect);
        r.add(effects::kSaturatorEffect);
        r.add(effects::kSendDelayEffect);
        r.add(effects::kStudioCompEffect);
        r.add(effects::kStudioEqEffect);
        r.add(effects::kUtilityEffect);
        r.add(effects::kVintagePitchEffect);
        return r;
    }();
    return registry;
}
} // namespace fx
