// Registration of GainTest (see GainTest.h): test-only, behind the feature flag "fx.test"; every slot kind.
// Disabled in production Release builds unless APP_ENABLE_DEV_FX is explicitly defined (DSP-02).
#if ! defined(NDEBUG) || defined(APP_ENABLE_DEV_FX)
#include "engine/fx/effects/GainTest.h"

#include "engine/fx/EffectRegistryOrder.h"

APP_REGISTER_EFFECT((engine::fx::EffectDescriptor{.id = "gainTest",
                                                  .name = "GAIN TEST",
                                                  .slots = engine::fx::kAllSlotKinds,
                                                  .params = {"fx.gainTest.gain", "", "", "", "", ""},
                                                  .options = {},
                                                  .visual = "meters",
                                                  .shell = {},
                                                  .create = &engine::fx::make<engine::fx::effects::GainTest>,
                                                  .featureFlag = engine::fx::kTestEffectFlag}))
#else
namespace
{
[[maybe_unused]] int kGainTestDisabled = 0;
} // namespace
#endif
