// FxSlotBank — RT hot sample loops, block lifecycle, sleep/meter queries & publish (see FxSlotBank.h).
#include "engine/fx/FxSlotBank.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace engine::fxbank
{
namespace
{
constexpr float kGrScaleDb = 24.0f;
} // namespace

FxSlotBank::FxSlotBank()
{
    for (auto& s : slots_)
        s = std::make_unique<::fx::FxProcessor>();      // rt-ok: message thread, construction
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
    for (auto& row : rackTriggerOffsets_)
        row.fill(-1);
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
            std::uint64_t m = parallelTouchedMask_[static_cast<std::size_t>(w)].exchange(0u, std::memory_order_acq_rel);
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
    clearStepLocks();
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
    clearRackStepLocks(rack);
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
    clearRackStepLocks(rack);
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
        const auto& ls = trackLockState_[static_cast<std::size_t>(chain)][static_cast<std::size_t>(u)];
        if (ls.ringActive || ls.glideMask != 0)
            return false;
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
                if (p < kSparseInsertSlots)
                {
                    const auto& ls = trackLockState_[static_cast<std::size_t>(p / kInsertUnits)]
                                                    [static_cast<std::size_t>(p % kInsertUnits)];
                    if (ls.ringActive || ls.glideMask != 0)
                        return true;
                }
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
    const auto fr = static_cast<std::size_t>(focusedRack_);
    rackDuckMasks_[fr] = static_cast<std::uint16_t>(ctx.triggerMask);
    rackTriggerOffsets_[fr] = ctx.triggerOffset;
    rackTriggerFlash_[fr] = ctx.triggerMask;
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

const ::fx::ProcessContext& FxSlotBank::beginBlock(const ::fx::ProcessContext& ctx, const RackBlockMasks& rackMasks,
                                                   bool startedThisBlock) noexcept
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
    if (startedThisBlock)
        onTransportStart();
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        rackDuckMasks_[ri] = rackMasks.duckMask[ri];
        rackTriggerOffsets_[ri] = rackMasks.triggerOffset[ri];
        rackTriggerFlash_[ri] = rackMasks.duckMask[ri];
        const std::uint16_t nextMidi = rackMasks.midiTrackMask[ri];
        if (nextMidi != midiMasks_[ri])
        {
            const auto changed = static_cast<std::uint16_t>(nextMidi ^ midiMasks_[ri]);
            for (int t = 0; t < base::kTracks; ++t)
                if (((changed >> t) & 1u) != 0)
                {
                    const bool midi = ((nextMidi >> t) & 1u) != 0;
                    const int chain = trackChainFor(r, t);
                    if (chain >= 0)
                        for (int u = 0; u < kInsertUnits; ++u)
                        {
                            const int p = sparseInsertSlot(chain, u);
                            physicalSlot(p).setDisabled(midi);
                            updateActiveBitPhysical(p);
                        }
                }
            midiMasks_[ri] = nextMidi;
        }
    }
    const auto fr = static_cast<std::size_t>(focusedRack_);
    midiMask_ = midiMasks_[fr];
    triggerFlash_ = rackTriggerFlash_[fr];
    ctx_ = ctx;
    ctx_.triggerMask = rackDuckMasks_[fr];
    ctx_.triggerOffset = rackTriggerOffsets_[fr];
    ctx_.midiTrackMask = midiMasks_[fr];
    return ctx_;
}

void FxSlotBank::captureMeteredPre(const float* l, const float* r, std::array<float, base::kBlockFrames>& preL,
                                   std::array<float, base::kBlockFrames>& preR) noexcept
{
    const std::uint64_t curEpoch = spectrumTap_.currentEpoch();
    if (curEpoch != meteredEpoch_ || metered_ != meteredPhysicalSeen_)
    {
        meteredInPeak_ = {};
        meteredOutPeak_ = {};
        meteredCorrelation_ = 1.0f;
        meteredTelemetrySeq_ = 0;
        meteredEpoch_ = curEpoch;
        meteredPhysicalSeen_ = metered_;
    }
    float pkL = 0.0f;
    float pkR = 0.0f;
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        const float xl = l[i];
        const float xr = r[i];
        const auto idx = static_cast<std::size_t>(i);
        preL[idx] = xl;
        preR[idx] = xr;
        if (std::isfinite(xl))
        {
            const float al = xl < 0.0f ? -xl : xl;
            if (al > pkL)
                pkL = al;
        }
        if (std::isfinite(xr))
        {
            const float ar = xr < 0.0f ? -xr : xr;
            if (ar > pkR)
                pkR = ar;
        }
    }
    meteredInPeak_[0] = pkL;
    meteredInPeak_[1] = pkR;
}

void FxSlotBank::captureMeteredPost(const std::array<float, base::kBlockFrames>& preL,
                                    const std::array<float, base::kBlockFrames>& preR, const float* l,
                                    const float* r) noexcept
{
    float pkL = 0.0f;
    float pkR = 0.0f;
    float dot = 0.0f;
    float eL = 0.0f;
    float eR = 0.0f;
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        const float xl = std::isfinite(l[i]) ? l[i] : 0.0f;
        const float xr = std::isfinite(r[i]) ? r[i] : 0.0f;
        const float al = xl < 0.0f ? -xl : xl;
        const float ar = xr < 0.0f ? -xr : xr;
        if (al > pkL)
            pkL = al;
        if (ar > pkR)
            pkR = ar;
        dot += xl * xr;
        eL += xl * xl;
        eR += xr * xr;
    }
    meteredOutPeak_[0] = pkL;
    meteredOutPeak_[1] = pkR;
    spectrumTap_.pushStereoPrePost(preL.data(), preR.data(), l, r);
    const float denomSq = eL * eR;
    const float corr =
        (std::isfinite(denomSq) && denomSq > 1e-24f) ? std::clamp(dot / std::sqrt(denomSq), -1.0f, 1.0f) : 1.0f;
    meteredCorrelation_ = std::clamp(0.85f * meteredCorrelation_ + 0.15f * corr, -1.0f, 1.0f);
    ++meteredTelemetrySeq_;
}

void FxSlotBank::processSlotUnit(int p, float* l, float* r, bool isSend, int rack) noexcept
{
    const bool isTrackInsert = (p >= 0 && p < kSparseInsertSlots);
    const int chain = isTrackInsert ? (p / kInsertUnits) : -1;
    const int unit = isTrackInsert ? (p % kInsertUnits) : -1;
    auto& proc = physicalSlot(p);
    if (proc.idle())
    {
        if (isTrackInsert)
            clearChainUnitLockState(chain, unit, false);
        return;
    }
    if (isTrackInsert)
    {
        auto& ls = trackLockState_[static_cast<std::size_t>(chain)][static_cast<std::size_t>(unit)];
        if (ls.glideMask != 0)
            advanceTrackUnitGlide(p, ls, base::kBlockFrames);
    }
    std::array<float, base::kBlockFrames> preL{};
    std::array<float, base::kBlockFrames> preR{};
    const bool isMetered = (p == metered_);
    if (isMetered)
        captureMeteredPre(l, r, preL, preR);
    const auto& sc = sidechain_[static_cast<std::size_t>(p)];
    const bool useRackCtx = (rack >= 0 && rack < base::kRacks && rack != focusedRack_);
    const bool useSidechain = (sidechainGraph_ != nullptr && sc.isActive());
    bool ran = false;
    if (useRackCtx || useSidechain)
    {
        ::fx::ProcessContext local = ctx_;
        if (useRackCtx)
        {
            const auto ri = static_cast<std::size_t>(rack);
            local.triggerMask = rackDuckMasks_[ri];
            local.triggerOffset = rackTriggerOffsets_[ri];
            local.midiTrackMask = midiMasks_[ri];
        }
        if (useSidechain)
            sidechainGraph_->resolveKeySparse(p, local.sidechainL, local.sidechainR);
        ran = proc.process(l, r, local);
    }
    else
    {
        ran = proc.process(l, r, ctx_);
    }
    if (ran && isMetered)
        captureMeteredPost(preL, preR, l, r);
    if (isTrackInsert)
    {
        auto& ls = trackLockState_[static_cast<std::size_t>(chain)][static_cast<std::size_t>(unit)];
        if (ls.ringActive)
        {
            float blockPeak = 0.0f;
            for (int i = 0; i < base::kBlockFrames; ++i)
            {
                const float xl = l[i];
                const float xr = r[i];
                const float al = xl < 0.0f ? -xl : xl;
                const float ar = xr < 0.0f ? -xr : xr;
                if (al > blockPeak)
                    blockPeak = al;
                if (ar > blockPeak)
                    blockPeak = ar;
            }
            if (blockPeak <= kRingTailSilencePeak)
            {
                ls.silentFrames += base::kBlockFrames;
                if (ls.silentFrames >= kRingTailSilenceHoldFrames)
                    releaseRingTailUnit(p, ls);
            }
            else
            {
                ls.silentFrames = 0;
            }
        }
    }
    (void)isSend;
    if (parallelProcessing_)
    {
        const auto w = static_cast<std::size_t>(p >> 6);
        const std::uint64_t bit = std::uint64_t{1} << (p & 63);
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
        processSlotUnit(physBase + u, l, r, false, rack);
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
        processSlotUnit(physBase + u, l, r, false, rack);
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
        std::array<float, base::kBlockFrames> preL{};
        std::array<float, base::kBlockFrames> preR{};
        const bool isMetered = (p == metered_);
        if (isMetered)
            captureMeteredPre(l, r, preL, preR);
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
        if (ran && isMetered)
            captureMeteredPost(preL, preR, l, r);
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
            const std::uint64_t bit = std::uint64_t{1} << (p & 63);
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
                    f.current[static_cast<std::size_t>(logical)] = static_cast<std::int8_t>(physicalSlot(p).current());
            }
        }
    }
    for (int r = 0; r < base::kRacks; ++r)
        f.rackGrDb[static_cast<std::size_t>(r)] = rackGrDb(r);

    if (metered_ >= 0 && validSparseSlot(metered_))
    {
        const auto& proc = physicalSlot(metered_);
        f.inPeak = proc.inPeak();
        f.outPeak = proc.outPeak();
        f.telemetry[0] = proc.telemetry(0);
        f.telemetry[1] = proc.telemetry(1);

        ::fx::EffectTelemetry tel{};
        slots_[static_cast<std::size_t>(metered_)]->fillTelemetry(tel);

        const bool fresh = (spectrumTap_.currentEpoch() == meteredEpoch_ && metered_ == meteredPhysicalSeen_);
        f.inPeakStereo = fresh ? meteredInPeak_ : std::array<float, 2>{};
        f.outPeakStereo = fresh ? meteredOutPeak_ : std::array<float, 2>{};
        f.grDb = tel.grDb;
        f.scDb = tel.scDb;
        f.lfoPhase01 = tel.lfoPhase01;
        f.envFollow01 = tel.envFollow01;
        f.correlation = fresh ? meteredCorrelation_ : 1.0f;
        f.delayTapLevels = tel.tapLevels;
        f.telemetrySeq = fresh ? meteredTelemetrySeq_ : 0u;
    }
    else
    {
        f.inPeak = f.outPeak = f.telemetry[0] = f.telemetry[1] = 0.0f;
        f.inPeakStereo = {};
        f.outPeakStereo = {};
        f.grDb = 0.0f;
        f.scDb = -96.0f;
        f.lfoPhase01 = 0.0f;
        f.envFollow01 = 0.0f;
        f.correlation = 1.0f;
        f.delayTapLevels = {};
        f.telemetrySeq = 0u;
    }
}
} // namespace engine::fxbank
