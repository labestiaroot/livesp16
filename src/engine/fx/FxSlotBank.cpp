// FxSlotBank — see FxSlotBank.h.
#include "engine/fx/FxSlotBank.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace engine::fxbank
{
namespace
{
constexpr int kK = base::kKnobs;
constexpr float kGrScaleDb = 24.0f;

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f; // NaN -> 0 (FX-057)
}
} // namespace

FxSlotBank::FxSlotBank()
{
    for (auto& s : slots_)
        s = std::make_unique<::fx::FxProcessor>(); // rt-ok: message thread, construction
    emptySlot_ = std::make_unique<::fx::FxProcessor>(); // rt-ok: message thread, construction
    for (auto& row : fxMap_)
        row.fill(-1);
    for (auto& row : pendingChainRelease_)
        row.fill(false);

    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& h = hooks_[static_cast<std::size_t>(t)];
        h.bank = this;
        h.target = Hook::Target::Track;
        h.busIndex = t;
    }
    for (int r = 0; r < base::kRackBuses; ++r)
    {
        auto& h = hooks_[static_cast<std::size_t>(base::kTracks + r)];
        h.bank = this;
        h.target = Hook::Target::Rack;
        h.busIndex = r;
    }
    {
        for (int b = 0; b < kSendBuses; ++b)
        {
            auto& hs = hooks_[static_cast<std::size_t>(base::kTracks + base::kRackBuses + b)];
            hs.bank = this;
            hs.target = Hook::Target::Send;
            hs.busIndex = b;
        }
        auto& hm = hooks_[static_cast<std::size_t>(base::kTracks + base::kRackBuses + kSendBuses)];
        hm.bank = this;
        hm.target = Hook::Target::Master;
        hm.busIndex = 0;
    }
    ctx_.triggerOffset.fill(-1);
}

FxSlotBank::~FxSlotBank() = default;

void FxSlotBank::Hook::process(float* l, float* r) noexcept
{
    switch (target)
    {
    case Target::Track:
        bank->processTrackChain(busIndex, l, r);
        break;
    case Target::Rack:
        bank->processRackChain(busIndex, l, r);
        break;
    case Target::Send:
        if (! bank->processSendChain(busIndex, l, r)) // idle between fillHooks and now: keep the contract (silence)
        {
            std::memset(l, 0, sizeof(float) * base::kBlockFrames);
            std::memset(r, 0, sizeof(float) * base::kBlockFrames);
        }
        break;
    case Target::Master:
        bank->processMasterChain(l, r);
        break;
    }
}

void FxSlotBank::markReleaseCandidate(int p) noexcept
{
    if (! validSparseSlot(p))
        return;
    const auto w = static_cast<std::size_t>(p >> 6);
    releaseCandidateMask_[w] |= std::uint64_t {1} << (p & 63);
}

int FxSlotBank::allocateTrackChain(int rack, int track) noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks)
        return -1;
    auto& cell = fxMap_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
    if (cell >= 0)
        return cell;
    if (allocatedChainsMask_ == ~std::uint64_t {0})
    {
        chainAllocFailed_.fetch_add(1u, std::memory_order_relaxed);
        return -1; // M-MR-05: hard cap 64 chains, clean rejection without RT alloc or UB
    }
    const int chain = std::countr_one(allocatedChainsMask_);
    if (chain < 0 || chain >= kMaxTrackChains)
        return -1;
    allocatedChainsMask_ |= (std::uint64_t {1} << chain);
    cell = static_cast<std::int8_t>(chain);
    pendingChainRelease_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)] = false;
    const bool midiDisabled = ((midiMasks_[static_cast<std::size_t>(rack)] >> track) & 1u) != 0;
    for (int u = 0; u < kInsertUnits; ++u)
        slots_[static_cast<std::size_t>(sparseInsertSlot(chain, u))]->setDisabled(midiDisabled);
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
    pendingChainRelease_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)] = false;
    allocatedChainsMask_ &= ~(std::uint64_t {1} << chain);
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
    const std::uint64_t bit = std::uint64_t {1} << (p & 63);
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

void FxSlotBank::commitParallelSlotUpdates() noexcept
{
    const bool anySlots = hasParallelUpdates_.load(std::memory_order_acquire);
    const bool anyReleases = hasParallelChainReleases_.load(std::memory_order_acquire);
    if (! anySlots && ! anyReleases)
        return;
    if (anySlots)
        hasParallelUpdates_.store(false, std::memory_order_relaxed);
    if (anyReleases)
        hasParallelChainReleases_.store(false, std::memory_order_relaxed);
    if (anySlots)
    {
        for (int w = 0; w < kSparseMaskWords; ++w)
        {
            std::uint64_t m =
                parallelTouchedMask_[static_cast<std::size_t>(w)].exchange(0u, std::memory_order_acq_rel);
            while (m != 0u)
            {
                const int bit = std::countr_zero(m);
                const int p = (w << 6) + bit;
                m &= m - 1u;
                if (p < kSparseFxSlots)
                    updateActiveBitPhysicalNoProject(p);
            }
        }
        projectFocusedActiveMask();
    }
    if (anyReleases)
    {
        for (int r = 0; r < base::kRacks; ++r)
        {
            std::uint16_t rm =
                parallelChainReleaseMask_[static_cast<std::size_t>(r)].exchange(0u, std::memory_order_acq_rel);
            while (rm != 0u)
            {
                const int t = std::countr_zero(rm);
                rm = static_cast<std::uint16_t>(rm & static_cast<std::uint16_t>(rm - 1u));
                if (t >= base::kTracks)
                    break;
                const int chain = trackChainFor(r, t);
                if (chain >= 0 && rangeIdlePhysical(sparseInsertSlot(chain, 0), kInsertUnits))
                    releaseTrackChain(r, t);
            }
        }
    }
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
                activeSlotsMask_[static_cast<std::size_t>(ls >> 6)] |= (std::uint64_t {1} << (ls & 63));
            }
        }
    }
    // Physical words starting at kSparseRackSlotBase (384 = 6*64) project directly onto logical words 1..2 (96..173).
    constexpr int kBusWord0 = kSparseRackSlotBase >> 6;
    constexpr int kHalfWordBits = 32;
    const std::uint64_t w6 = sparseActiveSlotsMask_[static_cast<std::size_t>(kBusWord0)];
    const std::uint64_t w7 = sparseActiveSlotsMask_[static_cast<std::size_t>(kBusWord0 + 1)];
    activeSlotsMask_[1] |= (w6 << kHalfWordBits);
    activeSlotsMask_[2] |= (w6 >> kHalfWordBits) | (w7 << kHalfWordBits);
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
        const std::uint64_t bit = std::uint64_t {1} << (p & 63);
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

void FxSlotBank::fillHooks(mix::Hooks& h) noexcept
{
    if (! anyActive())
    {
        h.insert.fill(nullptr);
        h.rackFx.fill(nullptr);
        h.sendFx = nullptr;
        h.sendBFx = nullptr;
        h.masterFx = nullptr;
        return;
    }
    for (int t = 0; t < base::kTracks; ++t)
        h.insert[static_cast<std::size_t>(t)] =
            insertIdle(focusedRack_, t) ? nullptr : &hooks_[static_cast<std::size_t>(t)];
    for (int r = 0; r < base::kRackBuses; ++r)
        h.rackFx[static_cast<std::size_t>(r)] =
            rackIdle(r) ? nullptr : &hooks_[static_cast<std::size_t>(base::kTracks + r)];
    h.sendFx = sendAIdle() ? nullptr : &hooks_[static_cast<std::size_t>(base::kTracks + base::kRackBuses)];
    h.sendBFx = sendBIdle() ? nullptr : &hooks_[static_cast<std::size_t>(base::kTracks + base::kRackBuses + 1)];
    h.masterFx =
        masterIdle() ? nullptr : &hooks_[static_cast<std::size_t>(base::kTracks + base::kRackBuses + kSendBuses)];
}

std::uint32_t FxSlotBank::claimTailTracks(BlockBuffers& b) noexcept
{
    std::uint32_t claimed = 0;
    if (! anyActive())
        return 0;
    for (int t = 0; t < base::kTracks; ++t)
        if (((b.activeTracks >> t) & 1u) == 0 && ! insertIdle(focusedRack_, t))
        {
            b.track[static_cast<std::size_t>(t)].clear();
            claimed |= 1u << t;
        }
    return claimed;
}

std::uint16_t FxSlotBank::claimTailRacks(BlockBuffers& b) noexcept
{
    std::uint16_t claimed = 0;
    if (! anyActive())
        return 0;
    for (int r = 0; r < base::kRackBuses; ++r)
        if (((b.activeRacksMask >> r) & 1u) == 0 && ! rackSleeping(r))
        {
            b.rackBus[static_cast<std::size_t>(r)].clear();
            b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | (1u << r));
            claimed = static_cast<std::uint16_t>(claimed | (1u << r));
        }
    return claimed;
}

void FxSlotBank::build(const ::fx::EffectRegistry& registry, std::span<const std::string_view> enabledFlags,
                       ::fx::Instances instances)
{
    instances_ = instances;
    for (auto& row : fxMap_)
        row.fill(-1);
    for (auto& row : pendingChainRelease_)
        row.fill(false);
    allocatedChainsMask_ = 0;
    focusedRack_ = 0;
    sidechainDirty_ = false;
    midiMask_ = 0;
    midiMasks_.fill(0);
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
        const ::fx::Instances slotMode =
            (instances == ::fx::Instances::AllTypes && baselineLogicalSlot)
                ? ::fx::Instances::AllTypes
                : ::fx::Instances::OnDemand;
        physicalSlot(p).build(kind, list, slotMode);
        auto& st = state_[static_cast<std::size_t>(p)];
        st = SlotParams {};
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
    return t < 0 ? nullptr : static_cast<::fx::effects::Plugin*>(physicalSlot(p).effect(t)); // isPluginEffect: its class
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
        onDemandBytes_.fetch_add(e->footprintBytes(), std::memory_order_relaxed); // SSOT-02: counted from offer to retire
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
            const std::uint64_t bitMask = std::uint64_t {1} << bit;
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
            const std::uint64_t bitMask = std::uint64_t {1} << bit;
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
                    (void) proc.takeReleasedWithDescriptor();
                    continue;
                }
                if (! devicePool_.retire(rel.instance, rel.descriptor, blockIndex, proc.sampleRate(),
                                         base::kBlockFrames))
                    return; // ring full: never pop or drop the pointer
                if (proc.instances() == ::fx::Instances::OnDemand)
                    onDemandBytes_.fetch_sub(rel.instance->footprintBytes(),
                                             std::memory_order_relaxed); // SSOT-02: pool-resident from here
                (void) proc.takeReleasedWithDescriptor();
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
    for (auto& row : pendingChainRelease_)
        row.fill(false);
    allocatedChainsMask_ = 0;
    sidechainDirty_ = false;
    midiMask_ = 0;
    midiMasks_.fill(0);
    if (metered_ >= 0)
        physicalSlot(metered_).setMetered(true);
    rebuildActiveMask();
    recomputeOnDemandBytes(); // SSOT-02: a re-prepare may re-size the held instances' buffers
    return true;
}

::fx::FxProcessor& FxSlotBank::slot(int s) noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s, true);
    return p >= 0 ? *slots_[static_cast<std::size_t>(p)] : *emptySlot_;
}

const ::fx::FxProcessor& FxSlotBank::slot(int s) const noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s);
    return p >= 0 ? *slots_[static_cast<std::size_t>(p)] : *emptySlot_;
}

float FxSlotBank::stored(int s, int type, int k) const noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s);
    if (p < 0 || type < 0 || k < 0 || k >= kK)
        return 0.0f;
    const auto& st = state_[static_cast<std::size_t>(p)];
    const auto i = static_cast<std::size_t>(type * kK + k);
    return i < st.stored.size() ? st.stored[i] : 0.0f;
}

float FxSlotBank::storedTrack(int rack, int track, int unit, int type, int k) const noexcept
{
    const int p = insertSlotForRack(rack, track, unit);
    if (p < 0 || type < 0 || k < 0 || k >= kK)
        return 0.0f;
    const auto& st = state_[static_cast<std::size_t>(p)];
    const auto i = static_cast<std::size_t>(type * kK + k);
    return i < st.stored.size() ? st.stored[i] : 0.0f;
}

float FxSlotBank::effective(int s, int k) const noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s);
    return (p >= 0 && k >= 0 && k < kK) ? state_[static_cast<std::size_t>(p)].effective[k] : 0.0f;
}

std::uint8_t FxSlotBank::lockMask(int s) const noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s);
    return p >= 0 ? state_[static_cast<std::size_t>(p)].lockMask : 0;
}

model::SidechainSource FxSlotBank::sidechain(int s) const noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s);
    return p >= 0 ? sidechain_[static_cast<std::size_t>(p)] : model::SidechainSource {};
}

void FxSlotBank::pushPhysical(int p, int type, int k) noexcept
{
    const auto& st = state_[static_cast<std::size_t>(p)];
    float v = st.effective[k];
    if (((st.modMask >> k) & 1u) != 0 && st.modType == type)
        v = clamp01(v + st.amount[k]); // FX-084
    physicalSlot(p).setParam(type, k, v);
}

void FxSlotBank::retypePhysical(int p, int type) noexcept
{
    auto& st = state_[static_cast<std::size_t>(p)];
    st.lockMask = 0;
    if (type < 0)
        return;
    for (int k = 0; k < kK; ++k)
    {
        st.effective[k] = st.stored[static_cast<std::size_t>(type * kK + k)];
        pushPhysical(p, type, k);
    }
}

void FxSlotBank::setTypePhysical(int p, int type) noexcept
{
    if (! validSparseSlot(p))
        return;
    auto& proc = physicalSlot(p);
    const int before = proc.pending();
    proc.requestType(type);
    if (proc.pending() != before)
        retypePhysical(p, proc.pending());
    updateActiveBitPhysical(p);
}

void FxSlotBank::setBypassPhysical(int p, bool on) noexcept
{
    if (! validSparseSlot(p))
        return;
    physicalSlot(p).setBypass(on);
    updateActiveBitPhysical(p);
}

void FxSlotBank::setKnobPhysical(int p, int type, int k, float v01) noexcept
{
    if (! validSparseSlot(p) || type < 0 || type >= physicalSlot(p).typeCount() || k < 0 || k >= kK)
        return;
    auto& proc = physicalSlot(p);
    auto& st = state_[static_cast<std::size_t>(p)];
    const float v = clamp01(v01);
    st.stored[static_cast<std::size_t>(type * kK + k)] = v;
    if (type != proc.pending())
        proc.setParam(type, k, v);           // the type's own instance keeps its last value (FX-006)
    else if (((st.lockMask >> k) & 1u) == 0) // FX-081: an edit during a lock changes only the stored value
    {
        st.effective[k] = v;
        pushPhysical(p, type, k);
    }
    updateActiveBitPhysical(p);
}

void FxSlotBank::setOptionPhysical(int p, int type, int which, int v) noexcept
{
    if (! validSparseSlot(p))
        return;
    physicalSlot(p).setOption(type, which, v);
    updateActiveBitPhysical(p);
}

void FxSlotBank::setSidechainPhysical(int p, model::SidechainSource src) noexcept
{
    if (! validSparseSlot(p))
        return;
    sidechain_[static_cast<std::size_t>(p)] = src.clamped();
    if (sidechainGraph_ != nullptr)
        sidechainDirty_ = true;
}

void FxSlotBank::flushSidechainGraph() noexcept
{
    if (! sidechainDirty_ || sidechainGraph_ == nullptr)
        return;
    sidechainGraph_->compileSparse(sidechain_, fxMap_, focusedRack_);
    sidechainDirty_ = false;
}

void FxSlotBank::setSlotModulationPhysical(int p, int type, int k, float amount) noexcept
{
    if (! validSparseSlot(p) || k < 0 || k >= kK)
        return;
    auto& st = state_[static_cast<std::size_t>(p)];
    if (st.modType != type) // the destination moved to another type: the old one's values return unmodulated
    {
        const std::uint8_t old = st.modMask;
        const int oldType = st.modType;
        st.modMask = 0;
        st.modType = static_cast<std::int8_t>(type);
        if (oldType >= 0 && oldType == physicalSlot(p).pending())
            for (int j = 0; j < kK; ++j)
                if (((old >> j) & 1u) != 0)
                    pushPhysical(p, oldType, j);
    }
    const auto bit = static_cast<std::uint8_t>(1u << k);
    const bool was = (st.modMask & bit) != 0;
    if (amount == 0.0f)
        st.modMask = static_cast<std::uint8_t>(st.modMask & ~bit);
    else
        st.modMask = static_cast<std::uint8_t>(st.modMask | bit);
    st.amount[k] = amount;
    if (type == physicalSlot(p).pending() && (was || amount != 0.0f))
    {
        pushPhysical(p, type, k); // FX-085: another type's destination does nothing
        updateActiveBitPhysical(p);
    }
}

void FxSlotBank::applyTrackStepLocksToChain(int chain, const FxStepLocks& locks) noexcept
{
    if (chain < 0 || chain >= kMaxTrackChains)
        return;
    for (int u = 0; u < base::kInsertsPerTrack; ++u)
    {
        const int p = sparseInsertSlot(chain, u);
        const int t = physicalSlot(p).pending();
        auto& st = state_[static_cast<std::size_t>(p)];
        if (t < 0)
        {
            st.lockMask = 0;
            continue;
        }
        const std::uint8_t mask = locks.type[u] == t ? locks.mask[u] : 0; // FX-080
        for (int k = 0; k < kK; ++k)
        {
            const bool locked = ((mask >> k) & 1u) != 0;
            const float v = locked ? clamp01(locks.value[u][k]) : st.stored[static_cast<std::size_t>(t * kK + k)];
            if (v != st.effective[k])
            {
                st.effective[k] = v;
                pushPhysical(p, t, k);
            }
        }
        st.lockMask = mask;
        updateActiveBitPhysical(p);
    }
}

bool FxSlotBank::setTrackType(int rack, int track, int unit, int type) noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks || unit < 0 || unit >= kInsertUnits)
        return false;
    const int chain = (type >= 0) ? allocateTrackChain(rack, track) : trackChainFor(rack, track);
    if (type >= 0 && chain < 0)
        return false; // M-MR-05: 64/64 pool exhausted
    if (chain < 0)
        return true; // already Off and unallocated

    const int p = sparseInsertSlot(chain, unit);
    if (type >= 0)
    {
        pendingChainRelease_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)] = false;
        setTypePhysical(p, type);
        return true;
    }

    setTypePhysical(p, -1);
    bool allPendingOff = true;
    bool anyRunning = false;
    for (int u = 0; u < kInsertUnits; ++u)
    {
        const int pu = sparseInsertSlot(chain, u);
        const auto& proc = physicalSlot(pu);
        if (proc.pending() >= 0 || sidechain_[static_cast<std::size_t>(pu)].isActive() ||
            plugins_[static_cast<std::size_t>(pu)] != nullptr)
        {
            allPendingOff = false;
            break;
        }
        if (const int cur = proc.current(); cur >= 0)
        {
            const auto* sh = proc.shell(cur);
            if (sh != nullptr && sh->running())
                anyRunning = true;
        }
    }
    if (allPendingOff)
    {
        if (! anyRunning)
            releaseTrackChain(rack, track);
        else
        {
            pendingChainRelease_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)] = true;
            hasPendingChainRelease_ = true;
        }
    }
    return true;
}

bool FxSlotBank::setTrackBypass(int rack, int track, int unit, bool on) noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks || unit < 0 || unit >= kInsertUnits)
        return false;
    const int chain = trackChainFor(rack, track);
    if (chain < 0)
        return false;
    setBypassPhysical(sparseInsertSlot(chain, unit), on);
    return true;
}

bool FxSlotBank::setTrackKnob(int rack, int track, int unit, int type, int k, float v01) noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks || unit < 0 || unit >= kInsertUnits)
        return false;
    const int chain = trackChainFor(rack, track);
    if (chain < 0)
        return false;
    setKnobPhysical(sparseInsertSlot(chain, unit), type, k, v01);
    return true;
}

bool FxSlotBank::setTrackOption(int rack, int track, int unit, int type, int which, int v) noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks || unit < 0 || unit >= kInsertUnits)
        return false;
    const int chain = trackChainFor(rack, track);
    if (chain < 0)
        return false;
    setOptionPhysical(sparseInsertSlot(chain, unit), type, which, v);
    return true;
}

bool FxSlotBank::setTrackSidechain(int rack, int track, int unit, model::SidechainSource src) noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks || unit < 0 || unit >= kInsertUnits)
        return false;
    const int chain = src.isActive() ? allocateTrackChain(rack, track) : trackChainFor(rack, track);
    if (src.isActive() && chain < 0)
        return false;
    if (chain < 0)
        return true;
    setSidechainPhysical(sparseInsertSlot(chain, unit), src);
    return true;
}

void FxSlotBank::applyTrackStepLocks(int rack, int track, const FxStepLocks& locks) noexcept
{
    const int chain = trackChainFor(rack, track);
    if (chain >= 0)
        applyTrackStepLocksToChain(chain, locks);
}

void FxSlotBank::setTrackModulation(int rack, int track, int unit, int type, int k, float amount) noexcept
{
    if (unit < 0 || unit >= kInsertUnits)
        return;
    const int chain = trackChainFor(rack, track);
    if (chain < 0)
        return;
    setSlotModulationPhysical(sparseInsertSlot(chain, unit), type, k, amount);
}

bool FxSlotBank::insertIdle(int rack, int track) const noexcept
{
    const int chain = trackChainFor(rack, track);
    return chain < 0 || rangeIdlePhysical(sparseInsertSlot(chain, 0), kInsertUnits);
}

bool FxSlotBank::rackTracksIdle(int rack) const noexcept
{
    if (rack < 0 || rack >= base::kRacks)
        return true;
    const auto& row = fxMap_[static_cast<std::size_t>(rack)];
    for (int t = 0; t < base::kTracks; ++t)
    {
        const int chain = row[static_cast<std::size_t>(t)];
        if (chain >= 0 && ! rangeIdlePhysical(sparseInsertSlot(chain, 0), kInsertUnits))
            return false;
    }
    return true;
}

void FxSlotBank::setType(int s, int type) noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s, type >= 0);
    if (p >= 0)
        setTypePhysical(p, type);
}

void FxSlotBank::setBypass(int s, bool on) noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s, true);
    if (p >= 0)
        setBypassPhysical(p, on);
}

void FxSlotBank::setKnob(int s, int type, int k, float v01) noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s, true);
    if (p >= 0)
        setKnobPhysical(p, type, k, v01);
}

void FxSlotBank::setOption(int s, int type, int which, int v) noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s, true);
    if (p >= 0)
        setOptionPhysical(p, type, which, v);
}

void FxSlotBank::setSidechain(int s, model::SidechainSource src) noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, s, src.isActive());
    if (p >= 0)
        setSidechainPhysical(p, src);
}

void FxSlotBank::applyScene(const FxSlotState& scene) noexcept
{
    const auto applyOne = [this](int p, const FxSlotSettings& in) noexcept
    {
        auto& proc = physicalSlot(p);
        auto& st = state_[static_cast<std::size_t>(p)];
        sidechain_[static_cast<std::size_t>(p)] = in.sidechain.clamped();
        proc.requestType(in.type);
        proc.setBypass(in.bypass != 0);
        const int t = proc.pending();
        if (t < 0)
        {
            st.lockMask = 0;
            return;
        }
        for (int k = 0; k < kK; ++k)
            st.stored[static_cast<std::size_t>(t * kK + k)] = clamp01(in.params[k]);
        for (int i = 0; i < kSlotOptions; ++i)
            if (((in.optionMask >> i) & 1u) != 0)
                proc.setOption(t, i, in.options[i]);
        retypePhysical(p, t);
    };

    for (int t = 0; t < base::kTracks; ++t)
    {
        const int existing = trackChainFor(focusedRack_, t);
        bool needed = false;
        for (int u = 0; u < kInsertUnits; ++u)
        {
            const auto& in = scene.slot[static_cast<std::size_t>(insertSlot(t, u))];
            if (in.type >= 0 || in.sidechain.isActive())
            {
                needed = true;
                break;
            }
        }
        if (! needed && existing < 0)
            continue;
        const int chain = allocateTrackChain(focusedRack_, t);
        if (chain < 0)
            continue;
        pendingChainRelease_[static_cast<std::size_t>(focusedRack_)][static_cast<std::size_t>(t)] = false;
        for (int u = 0; u < kInsertUnits; ++u)
            applyOne(sparseInsertSlot(chain, u), scene.slot[static_cast<std::size_t>(insertSlot(t, u))]);
    }
    for (int r = 0; r < base::kRackBuses; ++r)
        for (int u = 0; u < kRackUnits; ++u)
            applyOne(sparseRackSlot(r, u), scene.slot[static_cast<std::size_t>(rackSlot(r, u))]);
    for (int bus = 0; bus < kSendBuses; ++bus)
        for (int u = 0; u < kSendUnits; ++u)
            applyOne(sparseSendBusSlot(bus, u), scene.slot[static_cast<std::size_t>(sendBusSlot(bus, u))]);
    for (int u = 0; u < kMasterUnits; ++u)
        applyOne(sparseMasterSlot(u), scene.slot[static_cast<std::size_t>(masterSlot(u))]);

    if (sidechainGraph_ != nullptr)
        sidechainDirty_ = true;
    setFxMode(::fx::fxModeFromValue(scene.fxMode));
    setQuirkProfile(scene.quirkMask);
    rebuildActiveMask();
}

void FxSlotBank::applyStepLocks(int track, const FxStepLocks& locks) noexcept
{
    applyTrackStepLocks(focusedRack_, track, locks);
}

void FxSlotBank::setModulation(int track, int unit, int type, int k, float amount) noexcept
{
    setTrackModulation(focusedRack_, track, unit, type, k, amount);
}

void FxSlotBank::setFxMode(::fx::FxMode m) noexcept
{
    mode_ = m;
    const auto f = ::fx::flagsFor(mode_);
    for (int bus = 0; bus < kSendBuses; ++bus)
        for (int u = 0; u < kSendUnits; ++u)
        {
            const int p = sparseSendBusSlot(bus, u);
            physicalSlot(p).setDisabled(f.sendDisabled);
            updateActiveBitPhysical(p);
        }
    for (int u = 0; u < kMasterUnits; ++u)
    {
        const int p = sparseMasterSlot(u);
        physicalSlot(p).setDisabled(f.masterDisabled);
        updateActiveBitPhysical(p);
    }
}

void FxSlotBank::setQuirkProfile(std::uint32_t mask) noexcept
{
    for (auto& s : slots_)
        s->setQuirkProfile(mask);
    rebuildActiveMask();
}

void FxSlotBank::setMeteredSlot(int s) noexcept
{
    setMeteredSlotForRack(focusedRack_, s);
}

void FxSlotBank::setMeteredSlotForRack(int rack, int s) noexcept
{
    if (! validSlot(s))
    {
        setMeteredPhysicalSlot(-1, -1, -1);
        return;
    }
    int r = rack & (base::kRacks - 1);
    if (s >= kSendASlotBase)
        r = 0;
    else if (s >= kRackSlotBase)
        r = (s - kRackSlotBase) / kRackUnits;
    const bool isTrackSlot = s < kRackSlotBase;
    const int p = mapLogicalToPhysical(r, s, ! isTrackSlot || r == focusedRack_);
    setMeteredPhysicalSlot(p, s, r);
}

void FxSlotBank::setMeteredPhysicalSlot(int p, int logicalAlias, int rack) noexcept
{
    const int next = validSparseSlot(p) ? p : -1;
    const int nextLogical = (next >= 0 || logicalAlias >= 0) ? logicalAlias : -1;
    const int nextRack = (nextLogical >= 0) ? rack : -1;
    if (next == metered_ && nextLogical == meteredLogical_ && nextRack == meteredRack_)
        return;
    if (metered_ >= 0)
        physicalSlot(metered_).setMetered(false);
    metered_ = next;
    meteredLogical_ = nextLogical;
    meteredRack_ = nextRack;
    if (metered_ >= 0)
        physicalSlot(metered_).setMetered(true);
    spectrumTap_.bumpEpoch();
}

void FxSlotBank::onTransportStart() noexcept
{
    if (! restartLfos_ || ! anyActive())
        return;
    for (int w = 0; w < kSparseMaskWords; ++w)
    {
        std::uint64_t m = sparseActiveSlotsMask_[static_cast<std::size_t>(w)];
        while (m != 0)
        {
            const int bit = std::countr_zero(m);
            const int p = (w << 6) + bit;
            if (p < kSparseFxSlots)
                physicalSlot(p).retrigger();
            m &= m - 1;
        }
    }
}

void FxSlotBank::silenceAndClear() noexcept
{
    for (int w = 0; w < kSparseMaskWords; ++w)
    {
        std::uint64_t m =
            sparseOccupiedMask_[static_cast<std::size_t>(w)] | sparseActiveSlotsMask_[static_cast<std::size_t>(w)];
        while (m != 0)
        {
            const int bit = std::countr_zero(m);
            const int p = (w << 6) + bit;
            if (p < kSparseFxSlots)
            {
                physicalSlot(p).silenceAndClear();
                updateActiveBitPhysical(p);
            }
            m &= m - 1;
        }
    }
}

void FxSlotBank::silenceAndClearRack(int rack) noexcept
{
    if (rack < 0 || rack >= base::kRacks)
        return;
    for (int u = 0; u < kRackUnits; ++u)
    {
        const int p = sparseRackSlot(rack, u);
        physicalSlot(p).silenceAndClear();
        updateActiveBitPhysical(p);
    }
    const auto& row = fxMap_[static_cast<std::size_t>(rack)];
    for (int t = 0; t < base::kTracks; ++t)
    {
        const int chain = row[static_cast<std::size_t>(t)];
        if (chain < 0)
            continue;
        for (int u = 0; u < kInsertUnits; ++u)
        {
            const int p = sparseInsertSlot(chain, u);
            physicalSlot(p).silenceAndClear();
            updateActiveBitPhysical(p);
        }
    }
}

void FxSlotBank::clearMutedRack(int rack) noexcept
{
    if (rack < 0 || rack >= base::kRacks)
        return;
    for (int u = 0; u < kRackUnits; ++u)
    {
        const int p = sparseRackSlot(rack, u);
        physicalSlot(p).clearBehindMute();
        updateActiveBitPhysical(p);
    }
    const auto& row = fxMap_[static_cast<std::size_t>(rack)];
    for (int t = 0; t < base::kTracks; ++t)
    {
        const int chain = row[static_cast<std::size_t>(t)];
        if (chain < 0)
            continue;
        for (int u = 0; u < kInsertUnits; ++u)
        {
            const int p = sparseInsertSlot(chain, u);
            physicalSlot(p).clearBehindMute();
            updateActiveBitPhysical(p);
        }
    }
}

bool FxSlotBank::insertSleeping(int rack, int track) const noexcept
{
    if (insertIdle(rack, track))
        return true;
    const int chain = trackChainFor(rack, track);
    if (chain < 0)
        return true;
    for (int u = 0; u < kInsertUnits; ++u)
    {
        const auto& proc = physicalSlot(sparseInsertSlot(chain, u));
        if (! proc.idle() && ! proc.tailSleeping())
            return false;
    }
    return true;
}

bool FxSlotBank::rackSleeping(int rack) const noexcept
{
    if (rackIdle(rack))
        return true;
    for (int u = 0; u < kRackUnits; ++u)
    {
        const auto& proc = physicalSlot(sparseRackSlot(rack, u));
        if (! proc.idle() && ! proc.tailSleeping())
            return false;
    }
    return true;
}

bool FxSlotBank::rackTracksSleeping(int rack) const noexcept
{
    if (rackTracksIdle(rack))
        return true;
    if (rack < 0 || rack >= base::kRacks)
        return true;
    const auto& row = fxMap_[static_cast<std::size_t>(rack)];
    for (int t = 0; t < base::kTracks; ++t)
        if (row[static_cast<std::size_t>(t)] >= 0 && ! insertSleeping(rack, t))
            return false;
    return true;
}

bool FxSlotBank::anyAwake() const noexcept
{
    for (int w = 0; w < kSparseMaskWords; ++w)
    {
        std::uint64_t m = sparseActiveSlotsMask_[static_cast<std::size_t>(w)];
        while (m != 0u)
        {
            const int bit = std::countr_zero(m);
            m &= m - 1u;
            const int p = (w << 6) + bit;
            if (p < kSparseFxSlots)
            {
                const auto& proc = physicalSlot(p);
                if (! proc.idle() && ! proc.tailSleeping())
                    return true;
            }
        }
    }
    return false;
}

float FxSlotBank::rackGrDb(int rack) const noexcept
{
    if (rack < 0 || rack >= base::kRacks || rackIdle(rack))
        return 0.0f;
    float maxDb = 0.0f;
    for (int u = 0; u < kRackUnits; ++u)
    {
        const auto& proc = physicalSlot(sparseRackSlot(rack, u));
        if (proc.idle() || proc.current() < 0)
            continue;
        const auto* d = proc.descriptor(proc.current());
        if (d == nullptr)
            continue;
        if (d->id == "compressor" || d->id == "studioComp" || d->id == "masterLimiter")
        {
            const float norm = proc.telemetry(0);
            const float db = norm > 0.0f ? norm * kGrScaleDb : 0.0f;
            if (db > maxDb)
                maxDb = db;
        }
    }
    return maxDb;
}

const ::fx::ProcessContext& FxSlotBank::beginBlock(const ::fx::ProcessContext& ctx, bool startedThisBlock) noexcept
{
    ++blockIndex_;
    if (hasPendingChainRelease_)
    {
        bool anyRemaining = false;
        for (int r = 0; r < base::kRacks; ++r)
            for (int t = 0; t < base::kTracks; ++t)
            {
                if (! pendingChainRelease_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)])
                    continue;
                const int chain = trackChainFor(r, t);
                if (chain >= 0 && rangeIdlePhysical(sparseInsertSlot(chain, 0), kInsertUnits))
                    releaseTrackChain(r, t);
                else if (chain >= 0)
                    anyRemaining = true;
                else
                    pendingChainRelease_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)] = false;
            }
        hasPendingChainRelease_ = anyRemaining;
    }
    flushSidechainGraph();
    triggerFlash_ = ctx.triggerMask;
    if (startedThisBlock)
        onTransportStart();
    if (ctx.midiTrackMask != midiMask_) // FX-002: inserts of a MIDI track are disabled
    {
        const auto changed = static_cast<std::uint16_t>(ctx.midiTrackMask ^ midiMask_);
        for (int t = 0; t < base::kTracks; ++t)
            if (((changed >> t) & 1u) != 0)
            {
                const bool midi = ((ctx.midiTrackMask >> t) & 1u) != 0;
                const int chain = trackChainFor(focusedRack_, t);
                if (chain >= 0)
                    for (int u = 0; u < kInsertUnits; ++u)
                    {
                        const int p = sparseInsertSlot(chain, u);
                        physicalSlot(p).setDisabled(midi);
                        updateActiveBitPhysical(p);
                    }
            }
        midiMask_ = ctx.midiTrackMask;
        midiMasks_[static_cast<std::size_t>(focusedRack_)] = ctx.midiTrackMask;
    }
    ctx_ = ctx;
    return ctx_;
}

void FxSlotBank::processSlotUnit(int p, float* l, float* r, bool isSend) noexcept
{
    auto& proc = physicalSlot(p);
    if (proc.idle())
        return;
    const auto& sc = sidechain_[static_cast<std::size_t>(p)];
    bool ran = false;
    if (sidechainGraph_ != nullptr && sc.isActive())
    {
        ::fx::ProcessContext local = ctx_;
        sidechainGraph_->resolveKeySparse(p, local.sidechainL, local.sidechainR);
        ran = proc.process(l, r, local);
    }
    else
    {
        ran = proc.process(l, r, ctx_);
    }
    if (ran && p == metered_)
        spectrumTap_.pushStereoBlock(l, r);
    (void) isSend;
    if (parallelProcessing_)
    {
        const auto w = static_cast<std::size_t>(p >> 6);
        const std::uint64_t bit = std::uint64_t {1} << (p & 63);
        parallelTouchedMask_[w].fetch_or(bit, std::memory_order_release);
        hasParallelUpdates_.store(true, std::memory_order_release);
    }
    else
    {
        updateActiveBitPhysical(p);
    }
}

void FxSlotBank::processTrackChain(int rack, int track, float* l, float* r) noexcept
{
    const int chain = trackChainFor(rack, track);
    if (chain < 0)
        return;
    const int physBase = sparseInsertSlot(chain, 0);
    if (rangeIdlePhysical(physBase, kInsertUnits))
        return;
    for (int u = 0; u < kInsertUnits; ++u)
        processSlotUnit(physBase + u, l, r, false);
    if (sidechainGraph_ == nullptr &&
        pendingChainRelease_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)])
    {
        if (parallelProcessing_)
        {
            const auto trackBit = static_cast<std::uint16_t>(1u << track);
            parallelChainReleaseMask_[static_cast<std::size_t>(rack)].fetch_or(trackBit, std::memory_order_release);
            hasParallelChainReleases_.store(true, std::memory_order_release);
        }
        else if (rangeIdlePhysical(physBase, kInsertUnits))
        {
            releaseTrackChain(rack, track);
        }
    }
}

void FxSlotBank::processRackChain(int rack, float* l, float* r) noexcept
{
    if (rack < 0 || rack >= base::kRackBuses || rackIdle(rack))
        return;
    const int physBase = sparseRackSlot(rack, 0);
    for (int u = 0; u < kRackUnits; ++u)
        processSlotUnit(physBase + u, l, r, false);
}

bool FxSlotBank::processSendChain(int bus, float* l, float* r) noexcept
{
    if (bus < 0 || bus >= kSendBuses || sendIdle(bus))
        return false;
    bool active = false;
    for (int u = 0; u < kSendUnits; ++u)
    {
        const int p = sparseSendBusSlot(bus, u);
        auto& proc = physicalSlot(p);
        if (proc.idle())
            continue;
        const auto& sc = sidechain_[static_cast<std::size_t>(p)];
        bool ran = false;
        if (sidechainGraph_ != nullptr && sc.isActive())
        {
            ::fx::ProcessContext local = ctx_;
            sidechainGraph_->resolveKeySparse(p, local.sidechainL, local.sidechainR);
            ran = proc.process(l, r, local);
        }
        else
        {
            ran = proc.process(l, r, ctx_);
        }
        if (ran && p == metered_)
            spectrumTap_.pushStereoBlock(l, r);
        updateActiveBitPhysical(p);
        active = active || ran;
    }
    return active;
}

void FxSlotBank::processMasterChain(float* l, float* r) noexcept
{
    if (masterIdle())
        return;
    for (int u = 0; u < kMasterUnits; ++u)
        processSlotUnit(sparseMasterSlot(u), l, r, false);
}

void FxSlotBank::publish(FxMeterFeed& f) const noexcept
{
    f.blockIndex = blockIndex_;
    f.meteredSlot = static_cast<std::int16_t>(meteredLogical_);
    f.meteredPhysical = static_cast<std::int16_t>(metered_);
    f.meteredRack = static_cast<std::int16_t>(meteredRack_);
    f.triggerFlash = triggerFlash_;
    f.runningMask = activeSlotsMask_;
    f.current.fill(-1);

    const auto& row = fxMap_[static_cast<std::size_t>(focusedRack_)];
    for (int t = 0; t < base::kTracks; ++t)
    {
        const int chain = row[static_cast<std::size_t>(t)];
        if (chain < 0)
            continue;
        for (int u = 0; u < kInsertUnits; ++u)
        {
            const int p = sparseInsertSlot(chain, u);
            const auto w = static_cast<std::size_t>(p >> 6);
            const std::uint64_t bit = std::uint64_t {1} << (p & 63);
            if (((sparseOccupiedMask_[w] | sparseActiveSlotsMask_[w]) & bit) != 0)
                f.current[static_cast<std::size_t>(insertSlot(t, u))] =
                    static_cast<std::int8_t>(physicalSlot(p).current());
        }
    }
    constexpr int kBusWord0 = kSparseRackSlotBase >> 6;
    for (int w = kBusWord0; w < kSparseMaskWords; ++w)
    {
        std::uint64_t m =
            sparseOccupiedMask_[static_cast<std::size_t>(w)] | sparseActiveSlotsMask_[static_cast<std::size_t>(w)];
        while (m != 0)
        {
            const int bit = std::countr_zero(m);
            const int p = (w << 6) + bit;
            m &= m - 1;
            if (p >= kSparseRackSlotBase && p < kSparseFxSlots)
            {
                const int logical = kRackSlotBase + (p - kSparseRackSlotBase);
                if (logical < kFxSlots)
                    f.current[static_cast<std::size_t>(logical)] =
                        static_cast<std::int8_t>(physicalSlot(p).current());
            }
        }
    }
    for (int r = 0; r < base::kRacks; ++r)
        f.rackGrDb[static_cast<std::size_t>(r)] = rackGrDb(r);

    if (metered_ >= 0)
    {
        const auto& proc = physicalSlot(metered_);
        f.inPeak = proc.inPeak();
        f.outPeak = proc.outPeak();
        f.telemetry[0] = proc.telemetry(0);
        f.telemetry[1] = proc.telemetry(1);
    }
    else
        f.inPeak = f.outPeak = f.telemetry[0] = f.telemetry[1] = 0.0f;
}
} // namespace engine::fxbank
