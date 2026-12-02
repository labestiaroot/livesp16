// The built-in effects' descriptors (one per effect, defined in its own file; the catalogue order is
// fx/EffectRegistry.cpp's). No static registration: the registry lists these explicitly.
#pragma once

#include "fx/EffectDescriptor.h"

namespace fx::effects
{
extern const EffectDescriptor kChorusEffect;
extern const EffectDescriptor kCompressorEffect;
extern const EffectDescriptor kDistortionEffect;
extern const EffectDescriptor kDuckerEffect;
extern const EffectDescriptor kFlangerEffect;
extern const EffectDescriptor kGainTestEffect;
extern const EffectDescriptor kInsertDelayEffect;
extern const EffectDescriptor kLoFiEffect;
extern const EffectDescriptor kMultiModeFilterEffect;
extern const EffectDescriptor kNoneEffect;
extern const EffectDescriptor kParametricEqEffect;
extern const EffectDescriptor kPhaserEffect;
extern const EffectDescriptor kPluginEffect;
extern const EffectDescriptor kReverbEffect;
extern const EffectDescriptor kSendDelayEffect;
extern const EffectDescriptor kVintagePitchEffect;
} // namespace fx::effects
