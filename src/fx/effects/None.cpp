// Registration of None (see None.h): test-only, behind the feature flag "fx.test"; every slot kind.
#include "fx/effects/None.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Effects.h"
#include "fx/FxShell.h"

const fx::EffectDescriptor fx::effects::kNoneEffect{
    .id = "none",
    .name = "NONE",
    .slots = fx::kAllSlotKinds,
    .params = {"", "", "", "", "", "fx.none.mix"},
    .options = {},
    .visual = "meters",
    .shell = {.gateMode = 0,
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::None>,
    .featureFlag = fx::kTestEffectFlag};
