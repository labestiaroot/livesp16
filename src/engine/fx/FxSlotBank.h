// FxSlotBank — the 34 FX slots of one engine (spec 02-features/effects/README.md FX-002…012, effect-shell.md,
// parameters.md FX-056/076…094): 16 tracks × {FX1, FX2} inserts in series, the Send FX on the send bus (output =
// return, no dry path, FX-003) and the Master FX on the main bus. Every slot holds one instance of every type its kind
// lists (fx/EffectRegistryOrder.h engineTypes), built and prepared on the message thread (FX-005).
//
// Parameter state per slot and type: stored[k] (the model's value) and, for the slot's pending type, effective[k]
// (stored, or a step lock until the next trigger, FX-079…081), plus an LFO amount per k (FX-084:
// clamp(effective + amount, 0, 1)). Every write reaches the effect at the block start it is applied in (FX-056/076).
//
// v2: the bank takes typed controls (slot, type index, internal knob k) instead of v1's ParamSpec route table; the
// model → slot translation is engine/fx/FxModel.h (EffectType ↔ effect id, knob page order → k, the options).
//
// PLUGIN slots (plan §10.2): each slot keeps the hosted effect of the current scene (setPlugin, from the engine's
// per-scene table) and gives it to its PLUGIN instance whenever it holds one (built, or adopted on demand).
//
// Per 64-frame block (the engine's fx stage):
//     auto ctx = bank.beginBlock(processContext, startedThisBlock); // FX-089 restart, FX-002 MIDI disable
//     b.activeTracks |= bank.claimTailTracks(b);                    // silent tracks whose inserts still ring
//     bank.fillHooks(hooks);                                        // idle slots → null hooks
//     mixer.process(b, hooks);                                      // insert[t] / sendFx / masterFx once per block
//     bank.publish(feed);                                           // once per period
// Budget (tests/bench/bench_fx_bank.cpp): idle slot ≤ 25 cycles (all 34 idle ≤ 1 k); framework worst case (34
// running, HPF) ≤ 31 k cycles per block on the unit.
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/fx/FxSlotState.h"
#include "engine/mix/Mixer.h"
#include "fx/FxMode.h"
#include "fx/FxProcessor.h"

#include <array>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace fx
{
class EffectRegistry;
class HostedEffect;
namespace effects
{
class Plugin;
}
} // namespace fx

namespace engine::fxbank
{
class FxSlotBank
{
public:
    FxSlotBank();
    ~FxSlotBank();
    FxSlotBank(const FxSlotBank&) = delete;
    FxSlotBank& operator= (const FxSlotBank&) = delete;

    // Message thread. Builds every slot from the registry (types in engineTypes order with `enabledFlags`).
    void build(const ::fx::EffectRegistry& registry, std::span<const std::string_view> enabledFlags = {},
               ::fx::Instances instances = ::fx::Instances::AllTypes);
    bool prepare(double sampleRate, int maxBlock); // message thread: allocates every effect's buffers

    // ---- control (audio thread, block start) ----
    void setType(int slot, int type) noexcept;                     // −1 = Off; effective := stored, locks off
    void setBypass(int slot, bool on) noexcept;                    // FX-044/046
    void setKnob(int slot, int type, int k, float v01) noexcept;   // the stored value (FX-006/081)
    void setOption(int slot, int type, int which, int v) noexcept; // the descriptor's options[which]
    void applyScene(const FxSlotState& scene) noexcept;            // FX-004/045, at the switch block
    void applyStepLocks(int track, const FxStepLocks&) noexcept;   // FX-079: locked or stored value, every k
    void setModulation(int track, int unit, int type, int k, float amount) noexcept; // FX-084
    void setFxMode(::fx::FxMode) noexcept;                                           // FX-008/009
    void setQuirkProfile(std::uint32_t mask) noexcept;                               // FX-052/053
    void setRestartLfosOnPlay(bool on) noexcept { restartLfos_ = on; }               // preference, default on (FX-089)
    void setMeteredSlot(int slot) noexcept;                                          // −1 = none
    void onTransportStart() noexcept;                                                // FX-089: retrigger the LFOs
    void silenceAndClear() noexcept;                                                 // FX-036: second STOP

    // ---- D7 instances (OnDemand; fx/FxProcessor.h) ----
    // Audio thread: a prepared instance for (slot, type); returns null when taken, else `e` to be freed off-thread.
    ::fx::EffectBase* adopt(int slot, int type, ::fx::EffectBase* e) noexcept
    {
        if (! validSlot(slot))
            return e;
        auto* rejected = this->slot(slot).adopt(type, e);
        if (rejected == nullptr)
            attachPlugin(slot); // a PLUGIN instance runs the slot's hosted effect
        return rejected;
    }
    // Audio thread: one released instance of any slot (null when none), to be freed off the audio thread.
    ::fx::EffectBase* takeReleased() noexcept;

    // ---- PLUGIN slots (fx/effects/Plugin.h, engine/fx/FxPlugin.h) ----
    // Audio thread: the hosted effect slot `s` runs while it holds PLUGIN (null = none: inserts and MASTER pass, SEND
    // returns silence). The one it replaces lets go of the audio thread in this call (HostedEffect::drop).
    void setPlugin(int s, ::fx::HostedEffect* node) noexcept;
    ::fx::HostedEffect* plugin(int s) const noexcept
    {
        return validSlot(s) ? plugins_[static_cast<std::size_t>(s)] : nullptr;
    }
    // Message thread, the engine stopped (teardown): forgets every hosted effect without calling it.
    void clearPlugins() noexcept;

    // ---- the stage API (audio thread) ----
    // The block's context (tempo, triggers, MIDI tracks: ctx.midiTrackMask disables both inserts of a MIDI track,
    // FX-002); startedThisBlock retriggers the LFO effects (FX-089).
    const ::fx::ProcessContext& beginBlock(const ::fx::ProcessContext& ctx, bool startedThisBlock) noexcept;
    bool insertIdle(int track) const noexcept
    {
        return slot(insertSlot(track, 0)).idle() && slot(insertSlot(track, 1)).idle();
    }
    bool sendIdle() const noexcept { return slot(kSendSlot).idle(); }
    bool masterIdle() const noexcept { return slot(kMasterSlot).idle(); }
    void processInsert(int track, float* l, float* r) noexcept
    {
        auto& a = slot(insertSlot(track, 0));
        auto& b = slot(insertSlot(track, 1));
        if (! a.idle())
            a.process(l, r, ctx_);
        if (! b.idle())
            b.process(l, r, ctx_);
    }
    bool processSend(float* l, float* r) noexcept
    {
        auto& s = slot(kSendSlot);
        return s.idle() ? false : s.process(l, r, ctx_);
    }
    void processMaster(float* l, float* r) noexcept
    {
        auto& m = slot(kMasterSlot);
        if (! m.idle())
            m.process(l, r, ctx_);
    }
    void publish(FxMeterFeed&) const noexcept;

    // ---- the mixer seams (engine/mix/Mixer.h Hooks) ----
    const ::fx::ProcessContext& context() const noexcept { return ctx_; }
    // Idle slots get null hooks (Send null = Send FX Off = silent return, which is what an idle Send produces).
    void fillHooks(mix::Hooks& h) noexcept;
    // Tracks not in `b.activeTracks` whose inserts are not idle (delay/reverb tails): their buffers are cleared so the
    // insert runs from silence; the caller ORs the result into b.activeTracks.
    std::uint32_t claimTailTracks(BlockBuffers& b) noexcept;

    // ---- inspection (tests, UI through the feed, the translator at set-up) ----
    ::fx::FxProcessor& slot(int s) noexcept { return *slots_[static_cast<std::size_t>(s)]; }
    const ::fx::FxProcessor& slot(int s) const noexcept { return *slots_[static_cast<std::size_t>(s)]; }
    std::span<const ::fx::EffectDescriptor* const> types(::fx::SlotKind) const noexcept;
    float stored(int s, int type, int k) const noexcept;
    float effective(int s, int k) const noexcept { return state_[static_cast<std::size_t>(s)].effective[k]; }
    std::uint8_t lockMask(int s) const noexcept { return state_[static_cast<std::size_t>(s)].lockMask; }
    ::fx::FxMode fxMode() const noexcept { return mode_; }
    static ::fx::SlotKind kindOf(int s) noexcept
    {
        return s < kInsertSlots ? ::fx::SlotKind::Insert
                                : (s == kSendSlot ? ::fx::SlotKind::Send : ::fx::SlotKind::Master);
    }

private:
    struct SlotParams
    {
        std::vector<float> stored;         // [type][kKnobs]
        float effective[base::kKnobs]{};   // of the pending type
        float amount[base::kKnobs]{};      // LFO
        std::uint8_t lockMask = 0, modMask = 0;
        std::int8_t modType = -1;
    };
    void push(int s, int type, int k) noexcept; // effective (+ modulation) of k → the effect
    ::fx::effects::Plugin* pluginEffect(int s) const noexcept; // the slot's PLUGIN instance (null: none held)
    void attachPlugin(int s) noexcept;                         // gives it plugins_[s]
    void retype(int s, int type) noexcept;      // a type change: effective := stored of the new type, locks off
    static bool validSlot(int s) noexcept { return s >= 0 && s < kFxSlots; }

    class Hook final : public mix::BusInsert
    {
    public:
        void process(float* l, float* r) noexcept override;
        FxSlotBank* bank = nullptr;
        int which = 0; // track 0…15, kSendSlot, kMasterSlot
    };

    std::array<std::unique_ptr<::fx::FxProcessor>, kFxSlots> slots_{};
    std::array<Hook, base::kTracks + 2> hooks_{};
    ::fx::ProcessContext ctx_{44100.0, 120.0, false, 0u, {}, 0};
    std::array<SlotParams, kFxSlots> state_{};
    std::array<::fx::HostedEffect*, kFxSlots> plugins_{};
    std::array<std::int8_t, 3> pluginType_{-1, -1, -1}; // PLUGIN's type index per slot kind (Insert, Send, Master)
    std::vector<const ::fx::EffectDescriptor*> insertTypes_, sendTypes_, masterTypes_;
    ::fx::FxMode mode_ = ::fx::FxMode::Both;
    std::uint16_t midiMask_ = 0;
    std::uint32_t triggerFlash_ = 0;
    std::uint64_t blockIndex_ = 0;
    int metered_ = -1;
    bool restartLfos_ = true;
};
} // namespace engine::fxbank
