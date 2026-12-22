// FxSlotBank — cold slot/track/scene param commands, tail claims & metering config (see FxSlotBank.h).
#include "engine/fx/FxSlotBank.h"

namespace engine::fxbank
{
namespace
{
constexpr int kK = base::kKnobs;

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f; // NaN -> 0 (FX-057)
}
} // namespace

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
    return p >= 0 ? sidechain_[static_cast<std::size_t>(p)] : model::SidechainSource{};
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
        return false; // M-MR-05: sparse track chain pool exhausted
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

void FxSlotBank::setSlotModulation(int logicalSlot, int type, int k, float amount) noexcept
{
    const int p = mapLogicalToPhysical(focusedRack_, logicalSlot);
    if (p < 0)
        return;
    setSlotModulationPhysical(p, type, k, amount);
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
} // namespace engine::fxbank
