// FxSlotBank — cold allocation, sparse chain pooling, plugins & lifecycle (see FxSlotBank.h).
#include "engine/fx/FxSlotBank.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"

#include <algorithm>
#include <bit>

namespace engine::fxbank
{
namespace
{
constexpr int kK = base::kKnobs;
} // namespace

void FxSlotBank::markReleaseCandidate(int p) noexcept
{
    if (! validSparseSlot(p))
        return;
    const auto w = static_cast<std::size_t>(p >> 6);
    releaseCandidateMask_[w] |= std::uint64_t{1} << (p & 63);
}

int FxSlotBank::allocateTrackChain(int rack, int track) noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks)
        return -1;
    auto& cell = fxMap_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
    if (cell >= 0)
        return cell;
    int chain = -1;
    for (int w = 0; w < kTrackChainMaskWords; ++w)
    {
        const std::uint64_t word = allocatedChainsMask_[static_cast<std::size_t>(w)];
        if (word != ~std::uint64_t{0})
        {
            const int bit = std::countr_one(word);
            const int candidate = (w << 6) + bit;
            if (candidate < kMaxTrackChains)
                chain = candidate;
            break;
        }
    }
    if (chain < 0)
    {
        chainAllocFailed_.fetch_add(1u, std::memory_order_relaxed);
        return -1; // M-MR-05: hard cap kMaxTrackChains chains, clean rejection without RT alloc or UB
    }
    allocatedChainsMask_[static_cast<std::size_t>(chain >> 6)] |=
        (std::uint64_t{1} << static_cast<unsigned>(chain & 63));
    cell = static_cast<std::int8_t>(chain);
    ++mapGeneration_;
    pendingChainRelease_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)] = false;
    const bool midiDisabled = ((midiMasks_[static_cast<std::size_t>(rack)] >> track) & 1u) != 0;
    for (int u = 0; u < kInsertUnits; ++u)
    {
        trackLockState_[static_cast<std::size_t>(chain)][static_cast<std::size_t>(u)] = {};
        slots_[static_cast<std::size_t>(sparseInsertSlot(chain, u))]->setDisabled(midiDisabled);
    }
    if (metered_ < 0 && meteredLogical_ >= 0 && meteredLogical_ < kRackSlotBase && meteredRack_ == rack &&
        (meteredLogical_ / kInsertUnits) == track)
    {
        metered_ = sparseInsertSlot(chain, meteredLogical_ % kInsertUnits);
        physicalSlot(metered_).setMetered(true);
    }
    if (sidechainGraph_ != nullptr && (sidechainGraph_->hasActiveEdges() || sidechainGraph_->isSparseCompiled()))
        sidechainDirty_ = true;
    return chain;
}

bool FxSlotBank::releaseTrackChain(int rack, int track) noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks)
        return false;
    auto& cell = fxMap_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
    const int chain = cell;
    if (chain < 0)
        return false;
    for (int u = 0; u < kInsertUnits; ++u)
    {
        const int p = sparseInsertSlot(chain, u);
        if (plugins_[static_cast<std::size_t>(p)] != nullptr)
            setPluginPhysical(p, nullptr);
        auto& proc = physicalSlot(p);
        proc.requestType(-1);
        proc.silenceAndClear();
        proc.setDisabled(false);
        proc.setBypass(false);
        auto& st = state_[static_cast<std::size_t>(p)];
        std::fill(st.stored.begin(), st.stored.end(), 0.0f);
        std::fill(std::begin(st.effective), std::end(st.effective), 0.0f);
        std::fill(std::begin(st.amount), std::end(st.amount), 0.0f);
        st.lockMask = 0;
        st.modMask = 0;
        st.modType = -1;
        trackLockState_[static_cast<std::size_t>(chain)][static_cast<std::size_t>(u)] = {};
        sidechain_[static_cast<std::size_t>(p)] = {};
        if (metered_ == p)
        {
            proc.setMetered(false);
            metered_ = -1;
            meteredLogical_ = -1;
            meteredRack_ = -1;
            spectrumTap_.bumpEpoch();
        }
        updateActiveBitPhysical(p);
        if (proc.hasReleased())
            markReleaseCandidate(p);
    }
    cell = -1;
    ++mapGeneration_;
    pendingChainRelease_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)] = false;
    allocatedChainsMask_[static_cast<std::size_t>(chain >> 6)] &=
        ~(std::uint64_t{1} << static_cast<unsigned>(chain & 63));
    if (rack == focusedRack_)
        projectFocusedActiveMask();
    if (sidechainGraph_ != nullptr)
        sidechainDirty_ = true;
    return true;
}

int FxSlotBank::trackChainFor(int rack, int track) const noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks)
        return -1;
    return fxMap_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
}

int FxSlotBank::insertSlotForRack(int rack, int track, int unit) const noexcept
{
    if (unit < 0 || unit >= kInsertUnits)
        return -1;
    const int chain = trackChainFor(rack, track);
    return chain >= 0 ? sparseInsertSlot(chain, unit) : -1;
}

void FxSlotBank::setFocusedRack(int rack) noexcept
{
    const int next = rack & (base::kRacks - 1);
    if (next == focusedRack_)
        return;
    focusedRack_ = next;
    midiMask_ = midiMasks_[static_cast<std::size_t>(focusedRack_)];
    triggerFlash_ = rackTriggerFlash_[static_cast<std::size_t>(focusedRack_)];
    if (sidechainGraph_ != nullptr)
    {
        sidechainGraph_->setFocusedRack(focusedRack_);
        if (sidechainGraph_->hasActiveEdges() || sidechainGraph_->isSparseCompiled())
            sidechainDirty_ = true;
    }
    projectFocusedActiveMask();
}

int FxSlotBank::mapLogicalToPhysical(int rack, int logicalSlot, bool allocIfMissing) noexcept
{
    if (! validSlot(logicalSlot))
        return -1;
    if (logicalSlot >= kMasterSlotBase)
        return kSparseMasterSlotBase + (logicalSlot - kMasterSlotBase);
    if (logicalSlot >= kSendASlotBase)
        return kSparseSendASlotBase + (logicalSlot - kSendASlotBase);
    if (logicalSlot >= kRackSlotBase)
        return kSparseRackSlotBase + (logicalSlot - kRackSlotBase);
    const int track = logicalSlot / kInsertUnits;
    const int unit = logicalSlot % kInsertUnits;
    const int chain = allocIfMissing ? allocateTrackChain(rack, track) : trackChainFor(rack, track);
    return chain >= 0 ? sparseInsertSlot(chain, unit) : -1;
}

int FxSlotBank::mapLogicalToPhysical(int rack, int logicalSlot) const noexcept
{
    if (! validSlot(logicalSlot))
        return -1;
    if (logicalSlot >= kMasterSlotBase)
        return kSparseMasterSlotBase + (logicalSlot - kMasterSlotBase);
    if (logicalSlot >= kSendASlotBase)
        return kSparseSendASlotBase + (logicalSlot - kSendASlotBase);
    if (logicalSlot >= kRackSlotBase)
        return kSparseRackSlotBase + (logicalSlot - kRackSlotBase);
    const int track = logicalSlot / kInsertUnits;
    const int unit = logicalSlot % kInsertUnits;
    const int chain = trackChainFor(rack, track);
    return chain >= 0 ? sparseInsertSlot(chain, unit) : -1;
}

void FxSlotBank::updateActiveBitPhysicalNoProject(int p) noexcept
{
    if (! validSparseSlot(p))
        return;
    physicalSlot(p).refreshIdle();
    const auto w = static_cast<std::size_t>(p >> 6);
    const std::uint64_t bit = std::uint64_t{1} << (p & 63);
    const auto& proc = physicalSlot(p);
    const bool hasPlugin = plugins_[static_cast<std::size_t>(p)] != nullptr;
    const bool dispatchable = ! proc.idle();
    if (dispatchable)
        sparseActiveSlotsMask_[w] |= bit;
    else
        sparseActiveSlotsMask_[w] &= ~bit;
    if (! proc.idle() || proc.current() >= 0 || proc.pending() >= 0 || hasPlugin)
        sparseOccupiedMask_[w] |= bit;
    else
        sparseOccupiedMask_[w] &= ~bit;
    if (proc.hasReleased())
        releaseCandidateMask_[w] |= bit;
}

void FxSlotBank::updateActiveBitPhysical(int p) noexcept
{
    if (! validSparseSlot(p))
        return;
    updateActiveBitPhysicalNoProject(p);
    projectFocusedActiveMask();
}

void FxSlotBank::projectFocusedActiveMask() const noexcept
{
    activeSlotsMask_.fill(0);
    if (! anyActive())
        return;
    const auto& row = fxMap_[static_cast<std::size_t>(focusedRack_)];
    for (int t = 0; t < base::kTracks; ++t)
    {
        const int chain = row[static_cast<std::size_t>(t)];
        if (chain < 0)
            continue;
        const int physBase = sparseInsertSlot(chain, 0);
        const int logBase = insertSlot(t, 0);
        for (int u = 0; u < kInsertUnits; ++u)
        {
            const int p = physBase + u;
            if (((sparseActiveSlotsMask_[static_cast<std::size_t>(p >> 6)] >> (p & 63)) & 1u) != 0)
            {
                const int ls = logBase + u;
                activeSlotsMask_[static_cast<std::size_t>(ls >> 6)] |= (std::uint64_t{1} << (ls & 63));
            }
        }
    }
    // Project physical bus slots [kSparseRackSlotBase .. kSparseFxSlots) onto logical [kRackSlotBase .. kFxSlots).
    static_assert(kSparseFxSlots - kSparseRackSlotBase == kFxSlots - kRackSlotBase,
                  "Physical and logical bus slot counts must match");
    static_assert((kSparseRackSlotBase & 63) == 0, "Physical bus region starts on a 64-bit word boundary");
    constexpr int kBusWords = ((kSparseFxSlots - kSparseRackSlotBase) + 63) >> 6;
    constexpr int kSrcWord0 = kSparseRackSlotBase >> 6;
    constexpr int kDstWord0 = kRackSlotBase >> 6;
    constexpr int kDstBit0 = kRackSlotBase & 63;
    for (int i = 0; i < kBusWords; ++i)
    {
        const std::uint64_t w = sparseActiveSlotsMask_[static_cast<std::size_t>(kSrcWord0 + i)];
        if (w == 0)
            continue;
        activeSlotsMask_[static_cast<std::size_t>(kDstWord0 + i)] |= (w << kDstBit0);
        if constexpr (kDstBit0 != 0)
        {
            if (kDstWord0 + i + 1 < static_cast<int>(activeSlotsMask_.size()))
                activeSlotsMask_[static_cast<std::size_t>(kDstWord0 + i + 1)] |= (w >> (64 - kDstBit0));
        }
    }
}

void FxSlotBank::rebuildActiveMask() noexcept
{
    sparseActiveSlotsMask_.fill(0);
    sparseOccupiedMask_.fill(0);
    releaseCandidateMask_.fill(0);
    for (int p = 0; p < kSparseFxSlots; ++p)
    {
        physicalSlot(p).refreshIdle();
        const auto w = static_cast<std::size_t>(p >> 6);
        const std::uint64_t bit = std::uint64_t{1} << (p & 63);
        const auto& proc = physicalSlot(p);
        const bool hasPlugin = plugins_[static_cast<std::size_t>(p)] != nullptr;
        const bool dispatchable = ! proc.idle();
        if (dispatchable)
            sparseActiveSlotsMask_[w] |= bit;
        if (! proc.idle() || proc.current() >= 0 || proc.pending() >= 0 || hasPlugin)
            sparseOccupiedMask_[w] |= bit;
        if (proc.hasReleased())
            releaseCandidateMask_[w] |= bit;
    }
    projectFocusedActiveMask();
}

void FxSlotBank::build(const ::fx::EffectRegistry& registry, std::span<const std::string_view> enabledFlags,
                       ::fx::Instances instances)
{
    instances_ = instances;
    for (auto& row : fxMap_)
        row.fill(-1);
    ++mapGeneration_;
    for (auto& row : pendingChainRelease_)
        row.fill(false);
    for (auto& chainRow : trackLockState_)
        chainRow.fill({});
    allocatedChainsMask_.fill(0);
    focusedRack_ = 0;
    sidechainDirty_ = false;
    midiMask_ = 0;
    midiMasks_.fill(0);
    rackDuckMasks_.fill(0);
    for (auto& row : rackTriggerOffsets_)
        row.fill(-1);
    rackTriggerFlash_.fill(0);
    triggerFlash_ = 0;
    metered_ = -1;
    meteredLogical_ = -1;

    insertTypes_ = ::fx::listFor(registry, ::fx::SlotKind::Insert, enabledFlags);
    sendTypes_ = ::fx::listFor(registry, ::fx::SlotKind::Send, enabledFlags);
    masterTypes_ = ::fx::listFor(registry, ::fx::SlotKind::Master, enabledFlags);
    for (int k = 0; k < 3; ++k)
    {
        const auto list =
            types(k == 0 ? ::fx::SlotKind::Insert : (k == 1 ? ::fx::SlotKind::Send : ::fx::SlotKind::Master));
        auto& t = pluginType_[static_cast<std::size_t>(k)];
        t = -1;
        for (std::size_t i = 0; i < list.size() && t < 0; ++i)
            if (::fx::isPluginEffect(*list[i]))
                t = static_cast<std::int8_t>(i);
    }
    emptySlot_->build(::fx::SlotKind::Insert, insertTypes_, ::fx::Instances::OnDemand);

    // Memory guard: under AllTypes (legacy benches/memory suites), preallocate only the 170 logical-equivalent
    // baseline slots (chains 0..15 + Rack/Send/Master) and keep overflow sparse chains (16..63) OnDemand.
    for (int p = 0; p < kSparseFxSlots; ++p)
    {
        const auto kind = kindOfPhysical(p);
        const auto list = types(kind);
        const bool baselineLogicalSlot = (p < kInsertSlots) || (p >= kSparseRackSlotBase);
        const ::fx::Instances slotMode = (instances == ::fx::Instances::AllTypes && baselineLogicalSlot)
                                             ? ::fx::Instances::AllTypes
                                             : ::fx::Instances::OnDemand;
        physicalSlot(p).build(kind, list, slotMode);
        auto& st = state_[static_cast<std::size_t>(p)];
        st = SlotParams{};
        st.stored.assign(list.size() * kK, 0.0f); // rt-ok: message thread, build()
        sidechain_[static_cast<std::size_t>(p)] = {};
        plugins_[static_cast<std::size_t>(p)] = nullptr;
        attachPluginPhysical(p);
    }
    rebuildActiveMask();
    recomputeOnDemandBytes(); // SSOT-02: build() dropped the previous instances; re-verify the live sum
}

::fx::effects::Plugin* FxSlotBank::pluginEffectPhysical(int p) const noexcept
{
    const auto k = kindOfPhysical(p);
    const int t = pluginType_[k == ::fx::SlotKind::Insert ? 0u : (k == ::fx::SlotKind::Send ? 1u : 2u)];
    return t < 0 ? nullptr
                 : static_cast<::fx::effects::Plugin*>(physicalSlot(p).effect(t)); // isPluginEffect: its class
}

void FxSlotBank::attachPluginPhysical(int p) noexcept
{
    if (auto* pl = pluginEffectPhysical(p); pl != nullptr && pl->node() != plugins_[static_cast<std::size_t>(p)])
        pl->setNode(plugins_[static_cast<std::size_t>(p)]);
}

void FxSlotBank::setPluginPhysical(int p, ::fx::HostedEffect* node) noexcept
{
    if (! validSparseSlot(p))
        return;
    auto& cell = plugins_[static_cast<std::size_t>(p)];
    ::fx::HostedEffect* old = cell;
    if (old == node)
        return;
    cell = node;
    attachPluginPhysical(p);
    updateActiveBitPhysical(p);
    if (old != nullptr)
        old->drop(ctx_); // never run again here
}

void FxSlotBank::setPlugin(int s, ::fx::HostedEffect* node) noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s, node != nullptr);
    if (p < 0)
        return;
    setPluginPhysical(p, node);
}

::fx::HostedEffect* FxSlotBank::plugin(int s) const noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s);
    return p >= 0 ? plugins_[static_cast<std::size_t>(p)] : nullptr;
}

bool FxSlotBank::hasPluginPhysical(int p) const noexcept
{
    if (! validSparseSlot(p))
        return false;
    return plugins_[static_cast<std::size_t>(p)] != nullptr;
}

void FxSlotBank::clearPlugins() noexcept
{
    bool changed = false;
    for (int p = 0; p < kSparseFxSlots; ++p)
    {
        if (plugins_[static_cast<std::size_t>(p)] != nullptr)
        {
            plugins_[static_cast<std::size_t>(p)] = nullptr;
            if (auto* pl = pluginEffectPhysical(p))
                pl->setNode(nullptr);
            updateActiveBitPhysicalNoProject(p);
            changed = true;
        }
        else if (auto* pl = pluginEffectPhysical(p))
        {
            pl->setNode(nullptr);
        }
    }
    if (changed)
        projectFocusedActiveMask();
}

std::unique_ptr<::fx::EffectBase> FxSlotBank::acquireInstance(int s, int type)
{
    if (! validSlot(s))
        return nullptr;
    const auto list = types(kindOf(s));
    if (type < 0 || static_cast<std::size_t>(type) >= list.size())
        return nullptr;
    return devicePool_.acquire(list[static_cast<std::size_t>(type)]);
}

std::unique_ptr<::fx::EffectBase> FxSlotBank::acquireInstancePhysical(int p, int type)
{
    if (! validSparseSlot(p))
        return nullptr;
    const auto list = types(kindOfPhysical(p));
    if (type < 0 || static_cast<std::size_t>(type) >= list.size())
        return nullptr;
    return devicePool_.acquire(list[static_cast<std::size_t>(type)]);
}

::fx::EffectBase* FxSlotBank::adopt(int s, int type, ::fx::EffectBase* e) noexcept
{
    return adoptForRack(focusedRack_, s, type, e);
}

::fx::EffectBase* FxSlotBank::adoptForRack(int rack, int s, int type, ::fx::EffectBase* e) noexcept
{
    if (e == nullptr)
        return nullptr;
    const int p = mapLogicalToPhysical(rack & (base::kRacks - 1), s, true);
    if (p < 0)
        return e;
    return adoptPhysical(p, type, e);
}

::fx::EffectBase* FxSlotBank::adoptPhysical(int p, int type, ::fx::EffectBase* e) noexcept
{
    if (! validSparseSlot(p))
        return e;
    auto& proc = physicalSlot(p);
    if (proc.instances() == ::fx::Instances::OnDemand)
        onDemandBytes_.fetch_add(e->footprintBytes(),
                                 std::memory_order_relaxed); // SSOT-02: counted from offer to retire
    auto* rejected = proc.adopt(type, e);
    if (rejected != nullptr && proc.instances() == ::fx::Instances::OnDemand)
        onDemandBytes_.fetch_sub(rejected->footprintBytes(), std::memory_order_relaxed); // never entered the slot
    if (rejected == nullptr)
    {
        attachPluginPhysical(p); // a PLUGIN instance runs the slot's hosted effect
        updateActiveBitPhysical(p);
    }
    return rejected;
}

::fx::EffectBase* FxSlotBank::takeReleased() noexcept
{
    return takeReleasedWithDescriptor().instance;
}

::fx::FxProcessor::ReleasedInstance FxSlotBank::takeReleasedWithDescriptor() noexcept
{
    for (int w = 0; w < kSparseMaskWords; ++w)
    {
        std::uint64_t m = releaseCandidateMask_[static_cast<std::size_t>(w)];
        while (m != 0)
        {
            const int bit = std::countr_zero(m);
            const int p = (w << 6) + bit;
            const std::uint64_t bitMask = std::uint64_t{1} << bit;
            m &= m - 1;
            if (p >= kSparseFxSlots)
                continue;
            auto& proc = physicalSlot(p);
            if (proc.hasReleased())
            {
                const auto out = proc.takeReleasedWithDescriptor();
                if (out.instance != nullptr && proc.instances() == ::fx::Instances::OnDemand)
                    onDemandBytes_.fetch_sub(out.instance->footprintBytes(),
                                             std::memory_order_relaxed); // SSOT-02: leaves the slot's books
                if (! proc.hasReleased())
                    releaseCandidateMask_[static_cast<std::size_t>(w)] &= ~bitMask;
                return out;
            }
            releaseCandidateMask_[static_cast<std::size_t>(w)] &= ~bitMask;
        }
    }
    return {};
}

void FxSlotBank::retireReleased(std::uint64_t blockIndex) noexcept
{
    std::uint64_t pending = 0;
    for (const auto w : releaseCandidateMask_)
        pending |= w;
    if (pending == 0)
        return;
    for (int w = 0; w < kSparseMaskWords; ++w)
    {
        std::uint64_t m = releaseCandidateMask_[static_cast<std::size_t>(w)];
        while (m != 0)
        {
            const int bit = std::countr_zero(m);
            const int p = (w << 6) + bit;
            const std::uint64_t bitMask = std::uint64_t{1} << bit;
            m &= m - 1;
            if (p >= kSparseFxSlots)
                continue;
            auto& proc = physicalSlot(p);
            while (proc.hasReleased())
            {
                if (! devicePool_.canRetire())
                    return; // leave remaining entries safely in proc outbox for next block
                const auto rel = proc.peekReleased();
                if (rel.instance == nullptr)
                {
                    (void)proc.takeReleasedWithDescriptor();
                    continue;
                }
                if (! devicePool_.retire(rel.instance, rel.descriptor, blockIndex, proc.sampleRate(),
                                         base::kBlockFrames))
                    return; // ring full: never pop or drop the pointer
                if (proc.instances() == ::fx::Instances::OnDemand)
                    onDemandBytes_.fetch_sub(rel.instance->footprintBytes(),
                                             std::memory_order_relaxed); // SSOT-02: pool-resident from here
                (void)proc.takeReleasedWithDescriptor();
            }
            if (! proc.hasReleased())
                releaseCandidateMask_[static_cast<std::size_t>(w)] &= ~bitMask;
        }
    }
}

std::span<const ::fx::EffectDescriptor* const> FxSlotBank::types(::fx::SlotKind k) const noexcept
{
    return k == ::fx::SlotKind::Insert ? insertTypes_ : (k == ::fx::SlotKind::Send ? sendTypes_ : masterTypes_);
}

void FxSlotBank::recomputeOnDemandBytes() noexcept
{
    // Message thread (build/prepare): the exact slot-held sum, so a rebuild, a re-prepare at a new rate or a
    // torn-down outbox re-bases the incrementally maintained counter (SSOT-02).
    std::size_t total = 0;
    for (int p = 0; p < kSparseFxSlots; ++p)
    {
        auto& proc = physicalSlot(p);
        if (proc.instances() != ::fx::Instances::OnDemand)
            continue;
        for (int t = 0; t < proc.typeCount(); ++t)
            if (const auto* e = proc.effect(t); e != nullptr)
                total += e->footprintBytes();
    }
    onDemandBytes_.store(total, std::memory_order_relaxed);
}

bool FxSlotBank::prepare(double sampleRate, int maxBlock)
{
    if (! emptySlot_->prepare(sampleRate, maxBlock))
        return false;
    for (auto& s : slots_)
        if (! s->prepare(sampleRate, maxBlock))
            return false;
    devicePool_.prepare(sampleRate, maxBlock, ::fx::allocationModeOf(instances_));
    const auto f = ::fx::flagsFor(mode_);
    for (int bus = 0; bus < kSendBuses; ++bus)
        for (int u = 0; u < kSendUnits; ++u)
            physicalSlot(sparseSendBusSlot(bus, u)).setDisabled(f.sendDisabled);
    for (int u = 0; u < kMasterUnits; ++u)
        physicalSlot(sparseMasterSlot(u)).setDisabled(f.masterDisabled);
    for (auto& row : fxMap_)
        row.fill(-1);
    ++mapGeneration_;
    for (auto& row : pendingChainRelease_)
        row.fill(false);
    for (auto& chainRow : trackLockState_)
        chainRow.fill({});
    allocatedChainsMask_.fill(0);
    sidechainDirty_ = false;
    midiMask_ = 0;
    midiMasks_.fill(0);
    rackDuckMasks_.fill(0);
    for (auto& row : rackTriggerOffsets_)
        row.fill(-1);
    rackTriggerFlash_.fill(0);
    triggerFlash_ = 0;
    if (metered_ >= 0)
        physicalSlot(metered_).setMetered(true);
    rebuildActiveMask();
    recomputeOnDemandBytes(); // SSOT-02: a re-prepare may re-size the held instances' buffers
    return true;
}
} // namespace engine::fxbank
