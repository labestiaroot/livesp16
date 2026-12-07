// The built-in effects' descriptors (one per effect, defined in its own file; the catalogue order is
// fx/EffectRegistry.cpp's). No static registration: the registry lists these explicitly.
#pragma once

#include "fx/EffectDescriptor.h"

namespace fx::effects
{
extern const EffectDescriptor kAutoFilterEffect;
extern const EffectDescriptor kChorusEffect;
extern const EffectDescriptor kCompressorEffect;
extern const EffectDescriptor kDistortionEffect;
extern const EffectDescriptor kDuckerEffect;
extern const EffectDescriptor kFlangerEffect;
extern const EffectDescriptor kGainTestEffect;
extern const EffectDescriptor kInsertDelayEffect;
extern const EffectDescriptor kLoFiEffect;
extern const EffectDescriptor kMasterLimiterEffect;
extern const EffectDescriptor kMultiDelayEffect;
extern const EffectDescriptor kMultiModeFilterEffect;
extern const EffectDescriptor kMultiReverbEffect;
extern const EffectDescriptor kNoneEffect;
extern const EffectDescriptor kParametricEqEffect;
extern const EffectDescriptor kPhaserEffect;
extern const EffectDescriptor kPluginEffect;
extern const EffectDescriptor kReverbEffect;
extern const EffectDescriptor kSaturatorEffect;
extern const EffectDescriptor kSendDelayEffect;
extern const EffectDescriptor kStudioCompEffect;
extern const EffectDescriptor kStudioEqEffect;
extern const EffectDescriptor kUtilityEffect;
extern const EffectDescriptor kVintagePitchEffect;
} // namespace fx::effects
