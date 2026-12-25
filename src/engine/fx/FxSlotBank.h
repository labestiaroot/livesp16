// FxSlotBank — Two-Space Logical (103) / Physical Sparse (439) FX Bank (Pro Groovebox 3/3/2/2/3 & 128 chains):
//
// Logical 1D surface (0..102, projected onto focusedRack_):
//   - 16 tracks x 3 serial units (0..47)
//   - 16 rack buses x 3 serial units (48..95)
//   - Send A x 2 serial units (96..97)
//   - Send B x 2 serial units (98..99)
//   - Master x 3 serial units (100..102)
//
// Physical Sparse 2D pool (kSparseFxSlots = 439):
//   - 128 pooled Track FX chains x 3 serial units (0..383), leased via fxMap_[rack][track]
//   - 16 Rack buses x 3 serial units (384..431)
//   - Send A x 2 serial units (432..433)
//   - Send B x 2 serial units (434..435)
//   - Master x 3 serial units (436..438)
//
// Active slots are tracked in sparseActiveSlotsMask_[kSparseMaskWords] so anyActive(), onTransportStart(),
// silenceAndClear(), and idle checks run in O(active) via std::countr_zero without scanning empty slots.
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
#include <atomic>
#include <bit>
#include <cstddef>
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
struct RackBlockMasks
{
    std::array<std::uint16_t, base::kRacks> duckMask{};
    std::array<std::array<std::int16_t, base::kTracks>, base::kRacks> triggerOffset{};
    std::array<std::uint16_t, base::kRacks> midiTrackMask{};
};

class FxSlotBank
{
public:
    static constexpr int kStepRevertGlideFrames = 485;           // ~11 ms at 44.1 kHz (PR-B6C STEP revert glide)
    static constexpr float kRingTailSilencePeak = 3.1622777e-5f; // -90 dBFS linear amplitude (PR-B6C RING tail)
    static constexpr int kRingTailSilenceHoldFrames = 128;       // 2 consecutive 64-frame blocks

    FxSlotBank();
    ~FxSlotBank();
    FxSlotBank(const FxSlotBank&) = delete;
    FxSlotBank& operator=(const FxSlotBank&) = delete;

    // Message thread. Builds every slot from the registry (types in engineTypes order with `enabledFlags`).
    void build(const ::fx::EffectRegistry& registry, std::span<const std::string_view> enabledFlags = {},
               ::fx::Instances instances = ::fx::Instances::AllTypes);
    bool prepare(double sampleRate, int maxBlock); // message thread: allocates every effect's buffers

    // ---- Sparse 128-Chain Leasing & 2D Multi-Rack Control (ADR-TWL-05, M-MR-05) ----
    int allocateTrackChain(int rack, int track) noexcept;
    bool releaseTrackChain(int rack, int track) noexcept;
    int trackChainFor(int rack, int track) const noexcept;
    std::uint32_t mapGeneration() const noexcept { return mapGeneration_; }
    int insertSlotForRack(int rack, int track, int unit) const noexcept;
    int mapLogicalToPhysical(int rack, int logicalSlot) const noexcept;
    const std::array<std::uint64_t, kTrackChainMaskWords>& allocatedChainsMask() const noexcept
    {
        return allocatedChainsMask_;
    }
    bool hasAllocatedChains() const noexcept
    {
        std::uint64_t any = 0;
        for (const auto w : allocatedChainsMask_)
            any |= w;
        return any != 0;
    }
    int allocatedChainCount() const noexcept
    {
        int total = 0;
        for (const auto w : allocatedChainsMask_)
            total += std::popcount(w);
        return total;
    }
    bool chainPoolExhausted() const noexcept { return allocatedChainCount() >= kMaxTrackChains; }
    std::uint64_t chainAllocFailed() const noexcept { return chainAllocFailed_.load(std::memory_order_relaxed); }
    void setFocusedRack(int rack) noexcept;
    int focusedRack() const noexcept { return focusedRack_; }
    int meteredLogicalSlot() const noexcept { return meteredLogical_; }

    bool setTrackType(int rack, int track, int unit, int type) noexcept;
    bool setTrackBypass(int rack, int track, int unit, bool on) noexcept;
    bool setTrackKnob(int rack, int track, int unit, int type, int k, float v01) noexcept;
    bool setTrackOption(int rack, int track, int unit, int type, int which, int v) noexcept;
    bool setTrackSidechain(int rack, int track, int unit, model::SidechainSource src) noexcept;
    void applyTrackStepLocks(int rack, int track, const FxStepLocks& locks) noexcept;
    void clearStepLocks() noexcept;
    void clearRackStepLocks(int rack) noexcept;
    void clearTrackStepLocks(int rack, int track) noexcept;
    void setTrackModulation(int rack, int track, int unit, int type, int k, float amount) noexcept;
    bool insertIdle(int rack, int track) const noexcept;
    bool insertSleeping(int rack, int track) const noexcept;
    bool rackTracksIdle(int rack) const noexcept;
    bool rackTracksSleeping(int rack) const noexcept;
    void processTrackChain(int rack, int track, float* l, float* r) noexcept;
    void setParallelProcessing(bool on) noexcept { parallelProcessing_ = on; }
    bool parallelProcessing() const noexcept { return parallelProcessing_; }
    void commitParallelSlotUpdates() noexcept;
    void silenceAndClearRack(int rack) noexcept;
    void clearMutedRack(int rack) noexcept;
    float rackGrDb(int rack) const noexcept;
    const std::array<std::uint64_t, kSparseMaskWords>& sparseActiveSlotsMask() const noexcept
    {
        return sparseActiveSlotsMask_;
    }
    ::fx::FxProcessor& physicalSlot(int p) noexcept
    {
        return validSparseSlot(p) ? *slots_[static_cast<std::size_t>(p)] : *emptySlot_;
    }
    const ::fx::FxProcessor& physicalSlot(int p) const noexcept
    {
        return validSparseSlot(p) ? *slots_[static_cast<std::size_t>(p)] : *emptySlot_;
    }

    // ---- control (audio thread, block start — 1D focusedRack_ logical projection) ----
    void setType(int slot, int type) noexcept;                     // -1 = Off; effective := stored, locks off
    void setBypass(int slot, bool on) noexcept;                    // FX-044/046
    void setKnob(int slot, int type, int k, float v01) noexcept;   // the stored value (FX-006/081)
    void setOption(int slot, int type, int which, int v) noexcept; // the descriptor's options[which]
    void setSidechain(int slot, model::SidechainSource src) noexcept;
    void applyScene(const FxSlotState& scene) noexcept;          // FX-004/045, at the switch block
    void applyStepLocks(int track, const FxStepLocks&) noexcept; // FX-079: locked or stored value, every k
    void setModulation(int track, int unit, int type, int k, float amount) noexcept; // FX-084
    void setSlotModulation(int logicalSlot, int type, int k, float amount) noexcept; // logical 0..kFxSlots-1
    void setFxMode(::fx::FxMode) noexcept;                                           // FX-008/009
    void setQuirkProfile(std::uint32_t mask) noexcept;                               // FX-052/053
    void setRestartLfosOnPlay(bool on) noexcept { restartLfos_ = on; }               // preference, default on (FX-089)
    void setMeteredSlot(int slot) noexcept;                  // -1 = none (logical, focused rack)
    void setMeteredSlotForRack(int rack, int slot) noexcept; // -1 = none (logical, explicit rack)
    void setMeteredPhysicalSlot(int physicalSlot, int logicalAlias = -1, int rack = -1) noexcept;
    void onTransportStart() noexcept; // FX-089: retrigger the LFOs
    void silenceAndClear() noexcept;  // FX-036: second STOP

    void setSidechainGraph(SidechainGraph* graph) noexcept
    {
        sidechainGraph_ = graph;
        if (sidechainGraph_ != nullptr)
            sidechainGraph_->setFocusedRack(focusedRack_);
    }
    void flushSidechainGraph() noexcept;
    bool sidechainDirty() const noexcept { return sidechainDirty_; }

    // ---- D7 instances & DevicePool (OnDemand; fx/FxProcessor.h, fx/DevicePool.h) ----
    ::fx::Instances instances() const noexcept { return instances_; }
    std::unique_ptr<::fx::EffectBase> acquireInstance(int slot, int type);
    std::unique_ptr<::fx::EffectBase> acquireInstancePhysical(int physicalSlot, int type);
    ::fx::EffectBase* adopt(int slot, int type, ::fx::EffectBase* e) noexcept;
    ::fx::EffectBase* adoptForRack(int rack, int logicalSlot, int type, ::fx::EffectBase* e) noexcept;
    ::fx::EffectBase* adoptPhysical(int physicalSlot, int type, ::fx::EffectBase* e) noexcept;
    ::fx::EffectBase* takeReleased() noexcept;
    ::fx::FxProcessor::ReleasedInstance takeReleasedWithDescriptor() noexcept;
    void retireReleased(std::uint64_t blockIndex) noexcept;
    ::fx::DevicePool& devicePool() noexcept { return devicePool_; }
    const ::fx::DevicePool& devicePool() const noexcept { return devicePool_; }
    // SSOT-02 (ADR-DSP-LIFECYCLE §6.3): live OnDemand footprint of the bank, O(1) and RT-safe (relaxed atomics).
    // Slot-held instances (live, fading, prefetched) plus the pool's resident slabs; exact for the buffer-heavy
    // types (EffectBase::footprintBytes), 0 for self-contained ones. Instances in flight in a posted install are
    // counted at their adopt. build()/prepare() re-verify the whole sum on the message thread.
    std::size_t onDemandBytes() const noexcept
    {
        return onDemandBytes_.load(std::memory_order_relaxed) + devicePool_.residentBytes();
    }

    // ---- PLUGIN slots (fx/effects/Plugin.h, engine/fx/FxPlugin.h) ----
    void setPlugin(int s, ::fx::HostedEffect* node) noexcept;
    void setPluginPhysical(int physicalSlot, ::fx::HostedEffect* node) noexcept;
    ::fx::HostedEffect* plugin(int s) const noexcept;
    bool hasPluginPhysical(int p) const noexcept;
    void clearPlugins() noexcept;

    // ---- the stage API (audio thread) ----
    const ::fx::ProcessContext& beginBlock(const ::fx::ProcessContext& ctx, bool startedThisBlock) noexcept;
    const ::fx::ProcessContext& beginBlock(const ::fx::ProcessContext& ctx, const RackBlockMasks& rackMasks,
                                           bool startedThisBlock) noexcept;
    bool insertIdle(int track) const noexcept { return insertIdle(focusedRack_, track); }
    bool rackIdle(int rack) const noexcept
    {
        return (rack >= 0 && rack < base::kRackBuses) ? rangeIdlePhysical(sparseRackSlot(rack, 0), kRackUnits) : true;
    }
    bool rackSleeping(int rack) const noexcept;
    bool sendIdle(int bus) const noexcept
    {
        return (bus >= 0 && bus < kSendBuses) ? rangeIdlePhysical(sparseSendBusSlot(bus, 0), kSendUnits) : true;
    }
    bool sendAIdle() const noexcept { return sendIdle(0); }
    bool sendBIdle() const noexcept { return sendIdle(1); }
    bool sendIdle() const noexcept { return sendAIdle() && sendBIdle(); }
    bool masterIdle() const noexcept { return rangeIdlePhysical(kSparseMasterSlotBase, kMasterUnits); }
    bool anyActive() const noexcept
    {
        std::uint64_t any = 0;
        for (const auto w : sparseActiveSlotsMask_)
            any |= w;
        return any != 0;
    }
    bool anyAwake() const noexcept;
    const std::array<std::uint64_t, 3>& activeSlotsMask() const noexcept { return activeSlotsMask_; }

    void processTrackChain(int track, float* l, float* r) noexcept { processTrackChain(focusedRack_, track, l, r); }
    void processRackChain(int rack, float* l, float* r) noexcept;
    bool processSendChain(int bus, float* l, float* r) noexcept;
    bool processSendChain(float* l, float* r) noexcept { return processSendChain(0, l, r); }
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
    ::fx::FxProcessor& slot(int s) noexcept;
    const ::fx::FxProcessor& slot(int s) const noexcept;
    std::span<const ::fx::EffectDescriptor* const> types(::fx::SlotKind) const noexcept;
    float stored(int s, int type, int k) const noexcept;
    float storedTrack(int rack, int track, int unit, int type, int k) const noexcept;
    float effective(int s, int k) const noexcept;
    float effectiveTrack(int rack, int track, int unit, int k) const noexcept;
    std::uint8_t lockMask(int s) const noexcept;
    std::uint8_t lockMaskTrack(int rack, int track, int unit) const noexcept;
    bool ringActiveForTrack(int rack, int track, int unit) const noexcept;
    bool ringActiveForChain(int chain, int unit) const noexcept;
    int ringSilentFramesForChain(int chain, int unit) const noexcept;
    bool glideActiveForTrack(int rack, int track, int unit) const noexcept;
    bool glideActiveForChain(int chain, int unit) const noexcept;
    int glideRemainingFramesForChain(int chain, int unit, int k) const noexcept;
    std::uint8_t holdMaskForChain(int chain, int unit) const noexcept;
    model::SidechainSource sidechain(int s) const noexcept;
    const std::array<model::SidechainSource, kSparseFxSlots>& sidechains() const noexcept { return sidechain_; }
    ::fx::FxMode fxMode() const noexcept { return mode_; }
    static ::fx::SlotKind kindOf(int s) noexcept
    {
        if (s < kSendASlotBase)
            return ::fx::SlotKind::Insert;
        return s < kMasterSlotBase ? ::fx::SlotKind::Send : ::fx::SlotKind::Master;
    }
    static ::fx::SlotKind kindOfPhysical(int p) noexcept
    {
        if (p < kSparseSendASlotBase)
            return ::fx::SlotKind::Insert;
        return p < kSparseMasterSlotBase ? ::fx::SlotKind::Send : ::fx::SlotKind::Master;
    }

private:
    struct SlotParams
    {
        std::vector<float> stored;       // [type][kKnobs]
        float effective[base::kKnobs]{}; // of the pending type
        float amount[base::kKnobs]{};    // LFO
        std::uint8_t lockMask = 0, modMask = 0;
        std::int8_t modType = -1;
    };

    // Per sparse physical chain (0..kMaxTrackChains-1 = 0..127) x insert unit (0..kInsertUnits-1 = 0..2).
    // Strictly chain-indexed so switching focusedRack never interrupts or overwrites any other Rack's locks/tails.
    struct TrackLockUnitState
    {
        std::uint8_t stepMask = 0;        // knobs locked with STEP (LockChange::Revert) on current step
        std::uint8_t holdMask = 0;        // knobs latched with LATCH (LockChange::Hold / Glide)
        std::uint8_t ringLockedMask = 0;  // knobs locked with RING (LockChange::Ring) on this unit
        std::uint8_t glideMask = 0;       // knobs actively gliding back to stored base over 485 frames
        std::int8_t lockedType = -1;      // pending type owning lock/ring/glide state
        bool ringActive = false;          // true while RING tail sustains until peak <= -90 dBFS for 128 frames
        int silentFrames = 0;             // consecutive frames with stereo peak <= kRingTailSilencePeak
        float holdValue[base::kKnobs]{};  // latched parameter values
        float ringValue[base::kKnobs]{};  // held parameter values during RING tail
        float glideStart[base::kKnobs]{}; // linear glide start value per knob
        int glideRem[base::kKnobs]{};     // remaining glide frames [0..kStepRevertGlideFrames]
    };

    int mapLogicalToPhysical(int rack, int logicalSlot, bool allocIfMissing) noexcept;
    void pushPhysical(int p, int type, int k) noexcept;
    ::fx::effects::Plugin* pluginEffectPhysical(int p) const noexcept;
    void attachPluginPhysical(int p) noexcept;
    void retypePhysical(int p, int type) noexcept;
    void setTypePhysical(int p, int type) noexcept;
    void setBypassPhysical(int p, bool on) noexcept;
    void setKnobPhysical(int p, int type, int k, float v01) noexcept;
    void setOptionPhysical(int p, int type, int which, int v) noexcept;
    void setSidechainPhysical(int p, model::SidechainSource src) noexcept;
    void setSlotModulationPhysical(int p, int type, int k, float amount) noexcept;
    void applyTrackStepLocksToChain(int chain, const FxStepLocks& locks) noexcept;
    void clearChainUnitLockState(int chain, int unit, bool restoreStored) noexcept;
    void advanceTrackUnitGlide(int p, TrackLockUnitState& ls, int frames) noexcept;
    void releaseRingTailUnit(int p, TrackLockUnitState& ls) noexcept;
    void markReleaseCandidate(int p) noexcept;
    void updateActiveBitPhysicalNoProject(int p) noexcept;
    void updateActiveBitPhysical(int p) noexcept;
    void recomputeOnDemandBytes() noexcept; // message thread (build/prepare): exact sum over the OnDemand slots
    void projectFocusedActiveMask() const noexcept;
    void rebuildActiveMask() noexcept;
    void captureMeteredPre(const float* l, const float* r, std::array<float, base::kBlockFrames>& preL,
                           std::array<float, base::kBlockFrames>& preR) noexcept;
    void captureMeteredPost(const std::array<float, base::kBlockFrames>& preL,
                            const std::array<float, base::kBlockFrames>& preR, const float* l, const float* r) noexcept;
    void processSlotUnit(int p, float* l, float* r, bool isSend, int rack = -1) noexcept;
    bool rangeIdlePhysical(int firstSlot, int count) const noexcept
    {
        if (firstSlot < 0 || firstSlot + count > kSparseFxSlots)
            return true;
        const int lastSlot = firstSlot + count - 1;
        const int w0 = firstSlot >> 6;
        const int w1 = lastSlot >> 6;
        const int b0 = firstSlot & 63;
        if (w0 == w1)
        {
            const std::uint64_t mask = (count == 64 ? ~0ull : ((std::uint64_t{1} << count) - 1u)) << b0;
            return (sparseActiveSlotsMask_[static_cast<std::size_t>(w0)] & mask) == 0;
        }
        const int loCount = 64 - b0;
        const int hiCount = count - loCount;
        const std::uint64_t loMask = ~0ull << b0;
        const std::uint64_t hiMask = (std::uint64_t{1} << hiCount) - 1u;
        return (sparseActiveSlotsMask_[static_cast<std::size_t>(w0)] & loMask) == 0 &&
               (sparseActiveSlotsMask_[static_cast<std::size_t>(w1)] & hiMask) == 0;
    }
    static bool validSlot(int s) noexcept { return s >= 0 && s < kFxSlots; }
    static bool validSparseSlot(int p) noexcept { return p >= 0 && p < kSparseFxSlots; }

    class Hook final : public mix::BusInsert
    {
    public:
        enum class Target : std::uint8_t
        {
            Track,
            Rack,
            Send,
            Master
        };
        void process(float* l, float* r) noexcept override;
        FxSlotBank* bank = nullptr;
        Target target = Target::Track;
        int busIndex = 0;
    };

    std::array<std::unique_ptr<::fx::FxProcessor>, kSparseFxSlots> slots_{};
    std::unique_ptr<::fx::FxProcessor> emptySlot_;
    std::array<Hook, base::kTracks + base::kRackBuses + kSendBuses + 1> hooks_{};
    ::fx::ProcessContext ctx_{44100.0, 120.0, false, 0u, {}, 0};
    std::array<SlotParams, kSparseFxSlots> state_{};
    std::array<std::array<TrackLockUnitState, kInsertUnits>, kMaxTrackChains> trackLockState_{};
    std::array<model::SidechainSource, kSparseFxSlots> sidechain_{};
    std::array<::fx::HostedEffect*, kSparseFxSlots> plugins_{};
    std::array<std::int8_t, 3> pluginType_{-1, -1, -1};
    std::vector<const ::fx::EffectDescriptor*> insertTypes_, sendTypes_, masterTypes_;
    ::fx::Instances instances_ = ::fx::Instances::AllTypes;
    ::fx::DevicePool devicePool_;
    SidechainGraph* sidechainGraph_ = nullptr;
    bool sidechainDirty_ = false;

    std::array<std::uint64_t, kSparseMaskWords> sparseActiveSlotsMask_{};
    std::array<std::uint64_t, kSparseMaskWords> sparseOccupiedMask_{};
    std::array<std::uint64_t, kSparseMaskWords> releaseCandidateMask_{};
    mutable std::array<std::uint64_t, 3> activeSlotsMask_{};

    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap_{};
    std::uint32_t mapGeneration_ = 1;
    std::array<std::array<bool, base::kTracks>, base::kRacks> pendingChainRelease_{};
    bool hasPendingChainRelease_ = false;
    std::array<std::uint64_t, kTrackChainMaskWords> allocatedChainsMask_{};
    std::atomic<std::uint64_t> chainAllocFailed_{0};
    int focusedRack_ = 0;

    ::fx::FxMode mode_ = ::fx::FxMode::Both;
    std::uint16_t midiMask_ = 0;
    std::array<std::uint16_t, base::kRacks> midiMasks_{};
    std::array<std::uint16_t, base::kRacks> rackDuckMasks_{};
    std::array<std::array<std::int16_t, base::kTracks>, base::kRacks> rackTriggerOffsets_{};
    std::array<std::uint32_t, base::kRacks> rackTriggerFlash_{};
    std::uint32_t triggerFlash_ = 0;
    std::uint64_t blockIndex_ = 0;
    int metered_ = -1;
    int meteredLogical_ = -1;
    int meteredRack_ = -1;
    std::array<float, 2> meteredInPeak_{};
    std::array<float, 2> meteredOutPeak_{};
    float meteredCorrelation_ = 1.0f;
    std::uint32_t meteredTelemetrySeq_ = 0;
    std::uint64_t meteredEpoch_ = 0;
    int meteredPhysicalSeen_ = -1;
    bool restartLfos_ = true;
    bool parallelProcessing_ = false;
    std::atomic<std::size_t> onDemandBytes_{0}; // SSOT-02: slot-held OnDemand instance footprints
    alignas(64) std::atomic<bool> hasParallelUpdates_{false};
    std::atomic<bool> hasParallelChainReleases_{false};
    std::array<std::atomic<std::uint64_t>, kSparseMaskWords> parallelTouchedMask_{};
    std::array<std::atomic<std::uint16_t>, base::kRacks> parallelChainReleaseMask_{};
    SpectrumTap spectrumTap_{};
};
} // namespace engine::fxbank
