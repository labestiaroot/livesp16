// FxSlotBank — the 170 FX slots of one engine (ADR-TWL-02, spec 02-features/effects/):
//   - 16 tracks x 6 serial units (0..95)
//   - 16 rack buses x 4 serial units (96..159)
//   - 1 Send bus x 4 serial units (160..163)
//   - 1 Master bus x 6 serial units (164..169)
//
// Active slots are tracked in activeSlotsMask_[3] (192 >= 170 bits) so fillHooks(), publish(), onTransportStart(),
// silenceAndClear(), and bus idle checks run in O(active) via std::countr_zero without scanning empty slots.
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/fx/SpectrumTap.h"
#include "engine/mix/Mixer.h"
#include "fx/DevicePool.h"
#include "fx/FxMode.h"
#include "fx/FxProcessor.h"

#include <array>
#include <cstdint>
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
    void setType(int slot, int type) noexcept;                     // -1 = Off; effective := stored, locks off
    void setBypass(int slot, bool on) noexcept;                    // FX-044/046
    void setKnob(int slot, int type, int k, float v01) noexcept;   // the stored value (FX-006/081)
    void setOption(int slot, int type, int which, int v) noexcept; // the descriptor's options[which]
    void setSidechain(int slot, model::SidechainSource src) noexcept;
    void applyScene(const FxSlotState& scene) noexcept;            // FX-004/045, at the switch block
    void applyStepLocks(int track, const FxStepLocks&) noexcept;   // FX-079: locked or stored value, every k
    void setModulation(int track, int unit, int type, int k, float amount) noexcept; // FX-084
    void setFxMode(::fx::FxMode) noexcept;                                           // FX-008/009
    void setQuirkProfile(std::uint32_t mask) noexcept;                               // FX-052/053
    void setRestartLfosOnPlay(bool on) noexcept { restartLfos_ = on; }               // preference, default on (FX-089)
    void setMeteredSlot(int slot) noexcept;                                          // -1 = none
    void onTransportStart() noexcept;                                                // FX-089: retrigger the LFOs
    void silenceAndClear() noexcept;                                                 // FX-036: second STOP

    void setSidechainGraph(SidechainGraph* graph) noexcept { sidechainGraph_ = graph; }

    // ---- D7 instances & DevicePool (OnDemand; fx/FxProcessor.h, fx/DevicePool.h) ----
    // Message thread: acquires a prepared instance from DevicePool (reusing recycled instances when available).
    std::unique_ptr<::fx::EffectBase> acquireInstance(int slot, int type);
    // Audio thread: a prepared instance for (slot, type); returns null when taken, else `e` to be freed off-thread.
    ::fx::EffectBase* adopt(int slot, int type, ::fx::EffectBase* e) noexcept
    {
        if (! validSlot(slot))
            return e;
        auto* rejected = this->slot(slot).adopt(type, e);
        if (rejected == nullptr)
        {
            attachPlugin(slot); // a PLUGIN instance runs the slot's hosted effect
            updateActiveBit(slot);
        }
        return rejected;
    }
    // Audio thread: one released instance of any slot (null when none), to be freed off the audio thread.
    ::fx::EffectBase* takeReleased() noexcept;
    // Audio thread: drains released instances into DevicePool's lock-free RetireQueue (grace >= 2 blocks).
    void retireReleased(std::uint64_t blockIndex) noexcept;
    ::fx::DevicePool& devicePool() noexcept { return devicePool_; }
    const ::fx::DevicePool& devicePool() const noexcept { return devicePool_; }

    // ---- PLUGIN slots (fx/effects/Plugin.h, engine/fx/FxPlugin.h) ----
    void setPlugin(int s, ::fx::HostedEffect* node) noexcept;
    ::fx::HostedEffect* plugin(int s) const noexcept
    {
        return validSlot(s) ? plugins_[static_cast<std::size_t>(s)] : nullptr;
    }
    void clearPlugins() noexcept;

    // ---- the stage API (audio thread) ----
    const ::fx::ProcessContext& beginBlock(const ::fx::ProcessContext& ctx, bool startedThisBlock) noexcept;
    bool insertIdle(int track) const noexcept { return rangeIdle(insertSlot(track, 0), kInsertUnits); }
    bool rackIdle(int rack) const noexcept { return rangeIdle(rackSlot(rack, 0), kRackUnits); }
    bool sendIdle() const noexcept { return rangeIdle(kSendSlotBase, kSendUnits); }
    bool masterIdle() const noexcept { return rangeIdle(kMasterSlotBase, kMasterUnits); }
    bool anyActive() const noexcept
    {
        return (activeSlotsMask_[0] | activeSlotsMask_[1] | activeSlotsMask_[2]) != 0;
    }
    const std::array<std::uint64_t, 3>& activeSlotsMask() const noexcept { return activeSlotsMask_; }

    void processTrackChain(int track, float* l, float* r) noexcept;
    void processRackChain(int rack, float* l, float* r) noexcept;
    bool processSendChain(float* l, float* r) noexcept;
    void processMasterChain(float* l, float* r) noexcept;

    void processInsert(int track, float* l, float* r) noexcept { processTrackChain(track, l, r); }
    bool processSend(float* l, float* r) noexcept { return processSendChain(l, r); }
    void processMaster(float* l, float* r) noexcept { processMasterChain(l, r); }
    void publish(FxMeterFeed&) const noexcept;
    SpectrumTap& spectrumTap() noexcept { return spectrumTap_; }
    const SpectrumTap& spectrumTap() const noexcept { return spectrumTap_; }

    // ---- the mixer seams (engine/mix/Mixer.h Hooks) ----
    const ::fx::ProcessContext& context() const noexcept { return ctx_; }
    void fillHooks(mix::Hooks& h) noexcept;
    std::uint32_t claimTailTracks(BlockBuffers& b) noexcept;
    std::uint16_t claimTailRacks(BlockBuffers& b) noexcept;

    // ---- inspection (tests, UI through the feed, the translator at set-up) ----
    ::fx::FxProcessor& slot(int s) noexcept { return *slots_[static_cast<std::size_t>(s)]; }
    const ::fx::FxProcessor& slot(int s) const noexcept { return *slots_[static_cast<std::size_t>(s)]; }
    std::span<const ::fx::EffectDescriptor* const> types(::fx::SlotKind) const noexcept;
    float stored(int s, int type, int k) const noexcept;
    float effective(int s, int k) const noexcept { return state_[static_cast<std::size_t>(s)].effective[k]; }
    std::uint8_t lockMask(int s) const noexcept { return state_[static_cast<std::size_t>(s)].lockMask; }
    model::SidechainSource sidechain(int s) const noexcept
    {
        return validSlot(s) ? sidechain_[static_cast<std::size_t>(s)] : model::SidechainSource {};
    }
    const std::array<model::SidechainSource, kFxSlots>& sidechains() const noexcept { return sidechain_; }
    ::fx::FxMode fxMode() const noexcept { return mode_; }
    static ::fx::SlotKind kindOf(int s) noexcept
    {
        if (s < kSendSlotBase)
            return ::fx::SlotKind::Insert;
        return s < kMasterSlotBase ? ::fx::SlotKind::Send : ::fx::SlotKind::Master;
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
    void push(int s, int type, int k) noexcept;
    ::fx::effects::Plugin* pluginEffect(int s) const noexcept;
    void attachPlugin(int s) noexcept;
    void retype(int s, int type) noexcept;
    void updateActiveBit(int s) noexcept;
    void rebuildActiveMask() noexcept;
    void processSlotUnit(int s, float* l, float* r, bool isSend) noexcept;
    bool rangeIdle(int firstSlot, int count) const noexcept
    {
        const int lastSlot = firstSlot + count - 1;
        const int w0 = firstSlot >> 6;
        const int w1 = lastSlot >> 6;
        const int b0 = firstSlot & 63;
        if (w0 == w1)
        {
            const std::uint64_t mask = (count == 64 ? ~0ull : ((std::uint64_t {1} << count) - 1u)) << b0;
            return (activeSlotsMask_[static_cast<std::size_t>(w0)] & mask) == 0;
        }
        const int loCount = 64 - b0;
        const int hiCount = count - loCount;
        const std::uint64_t loMask = ~0ull << b0;
        const std::uint64_t hiMask = (std::uint64_t {1} << hiCount) - 1u;
        return (activeSlotsMask_[static_cast<std::size_t>(w0)] & loMask) == 0 &&
               (activeSlotsMask_[static_cast<std::size_t>(w1)] & hiMask) == 0;
    }
    static bool validSlot(int s) noexcept { return s >= 0 && s < kFxSlots; }

    class Hook final : public mix::BusInsert
    {
    public:
        enum class Target : std::uint8_t { Track, Rack, Send, Master };
        void process(float* l, float* r) noexcept override;
        FxSlotBank* bank = nullptr;
        Target target = Target::Track;
        int busIndex = 0;
    };

    std::array<std::unique_ptr<::fx::FxProcessor>, kFxSlots> slots_{};
    std::array<Hook, base::kTracks + base::kRackBuses + 2> hooks_{};
    ::fx::ProcessContext ctx_{44100.0, 120.0, false, 0u, {}, 0};
    std::array<SlotParams, kFxSlots> state_{};
    std::array<model::SidechainSource, kFxSlots> sidechain_{};
    std::array<::fx::HostedEffect*, kFxSlots> plugins_{};
    std::array<std::int8_t, 3> pluginType_{-1, -1, -1};
    std::vector<const ::fx::EffectDescriptor*> insertTypes_, sendTypes_, masterTypes_;
    ::fx::Instances instances_ = ::fx::Instances::AllTypes;
    ::fx::DevicePool devicePool_;
    SidechainGraph* sidechainGraph_ = nullptr;
    std::array<std::uint64_t, 3> activeSlotsMask_{};
    std::array<std::uint64_t, 3> occupiedMask_{};
    ::fx::FxMode mode_ = ::fx::FxMode::Both;
    std::uint16_t midiMask_ = 0;
    std::uint32_t triggerFlash_ = 0;
    std::uint64_t blockIndex_ = 0;
    int metered_ = -1;
    bool restartLfos_ = true;
    SpectrumTap spectrumTap_ {};
};
} // namespace engine::fxbank
