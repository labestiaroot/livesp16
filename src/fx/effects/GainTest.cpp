// Registration of GainTest (see GainTest.h): test-only, behind the feature flag "fx.test"; every slot kind.
#include "fx/effects/GainTest.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Effects.h"

const fx::EffectDescriptor fx::effects::kGainTestEffect{.id = "gainTest",
                                                  .name = "GAIN TEST",
                                                  .slots = fx::kAllSlotKinds,
                                                  .params = {"fx.gainTest.gain", "", "", "", "", ""},
                                                  .options = {},
                                                  .visual = "meters",
                                                  .shell = {},
                                                  .create = &fx::make<fx::effects::GainTest>,
                                                  .featureFlag = fx::kTestEffectFlag};
