// PLUGIN (freesp16 PR #16's "plugin" effect; plan §10.2): an FX slot that runs a hosted CLAP effect. The slot's shell
// and processor wrap it like any other type (type changes fade, FX mode, idle, the knob's step locks and LFO); what it
// runs is a HostedEffect the engine hands it per scene and slot (engine/fx/FxPlugin.h: plugin/adapters/PluginEffect,
// installed by the plug-in host through the bridge). The hosted effect mixes and bypasses against its own
// latency-aligned dry path, so the shell's mix law is WetOnly and the two controls are passed on:
//   k5       MIX, 0–100 % (default 100 %): dry 1 − v, wet v (v1's CrossfadeK5 law)
//   kBypass  the slot's BYPASS (engine/fx/FxModel puts it here instead of the processor's own bypass, whose dry copy
//            would not be delayed by the plug-in's latency)
//   kSend    the slot is the Send FX (FxModel)
// Without a hosted effect (none chosen, not installed, the scan still running) an insert or MASTER slot passes its
// input, a SEND slot returns silence. Registered as "plugin", every slot kind; the model's EffectType::Plugin.
#pragma once

#include "fx/EffectBase.h"
#include "fx/effects/Effects.h"

namespace fx
{
// What a PLUGIN slot runs. Audio thread, except as noted; never allocates or locks.
class HostedEffect
{
public:
    // Exactly 64 frames, in place: what the slot hears (MIX and BYPASS applied, latency compensated).
    virtual void process(const ProcessContext& ctx, float* left, float* right) noexcept = 0;
    virtual void setMix(float wet01) noexcept = 0; // any thread
    virtual void setBypass(bool on) noexcept = 0;  // any thread
    virtual int latencySamples() const noexcept = 0;
    // The slot runs it no more (another scene's took its place, it was uninstalled): a plug-in that is processing
    // stops processing in this call, on the audio thread. Run again later, it starts again.
    virtual void drop(const ProcessContext& ctx) noexcept = 0;
    // True when the hosted effect holds work its next process() must take (queued CLAP parameter edits, a wake
    // request, strip-mod events waiting in the bus). A slot whose tail is asleep on silence wakes for it
    // (SSOT-07) instead of starving until audio returns; default: nothing pending.
    virtual bool pendingWake() const noexcept { return false; }

protected:
    ~HostedEffect() = default; // owned above fx (refcounted by the plug-in host and the bridge)
};

namespace effects
{
class Plugin final : public EffectBase
{
public:
    enum Option : int
    {
        kBypass = 0,
        kSend = 1
    };
    static constexpr int kMix = 5; // the knob (internal index k)

    void prepare(double, int) override {}
    void reset() noexcept override {}
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext& ctx) noexcept override;
    int latencySamples() const noexcept override { return node_ != nullptr ? node_->latencySamples() : 0; }

    // The slot's hosted effect (FxSlotBank; null = none), given the slot's MIX and BYPASS. The one it replaces is not
    // called again here (the bank drops it).
    void setNode(HostedEffect* node) noexcept;
    HostedEffect* node() const noexcept { return node_; }
    float mix() const noexcept { return mix_; }
    bool bypassed() const noexcept { return bypass_; }
    bool send() const noexcept { return send_; }

private:
    HostedEffect* node_ = nullptr;
    float mix_ = 1.0f;
    bool bypass_ = false, send_ = false;
};
} // namespace effects

inline bool isPluginEffect(const EffectDescriptor& d) noexcept // the descriptor of effects::Plugin
{
    return d.create == effects::kPluginEffect.create;
}
} // namespace fx
