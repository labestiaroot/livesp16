// PLUGIN — see Plugin.h.
#include "fx/effects/Plugin.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"

#include <cstring>

namespace fx::effects
{
void Plugin::setParam(int index, float value01) noexcept
{
    if (index != kMix)
        return;
    mix_ = value01 >= 0.0f ? (value01 <= 1.0f ? value01 : 1.0f) : 0.0f; // NaN → 0
    if (node_ != nullptr)
        node_->setMix(mix_);
}

void Plugin::setOption(int which, int value) noexcept
{
    if (which == kBypass)
    {
        bypass_ = value != 0;
        if (node_ != nullptr)
            node_->setBypass(bypass_);
    }
    else if (which == kSend)
        send_ = value != 0;
}

void Plugin::setNode(HostedEffect* node) noexcept
{
    node_ = node;
    if (node_ != nullptr)
    {
        node_->setMix(mix_);
        node_->setBypass(bypass_);
    }
}

void Plugin::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    if (node_ != nullptr)
        node_->process(ctx, left, right);
    else if (send_) // a missing return contributes nothing
    {
        std::memset(left, 0, sizeof(float) * base::kBlockFrames);
        std::memset(right, 0, sizeof(float) * base::kBlockFrames);
    }
    // else: the input passes (WetOnly: the shell's output is this buffer)
}
} // namespace fx::effects

const fx::EffectDescriptor fx::effects::kPluginEffect{
    .id = "plugin",
    .name = "PLUGIN",
    .slots = fx::kAllSlotKinds,
    .params = {"", "", "", "", "", "fx.plugin.mix"},
    .options = {},
    .visual = "meters",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::Plugin>};
