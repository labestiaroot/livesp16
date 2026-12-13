#include "engine/voice/GlobalVoicePool.h"

#include "base/simd/F32x4.h"
#include "dsp/BlockOps.h"
#include "engine/voice/stretch/StretcherBank.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace engine::voice
{
namespace
{
void sanitizeChannel(float* x) noexcept
{
    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    for (int f = 0; f < kBlockFrames; f += 4)
    {
        const F32x4 v = F32x4::load(x + f);
        const F32x4 a = abs(v);
        const M32x4 ok = greaterEqual(a, lo) & lessEqual(a, hi);
        select(ok, v, zero).store(x + f);
    }
}

float sanitizeAndPeak(float* l, float* r) noexcept
{
    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    F32x4 p = zero;
    for (int f = 0; f < kBlockFrames; f += 4)
    {
        const F32x4 vl = F32x4::load(l + f);
        const F32x4 vr = F32x4::load(r + f);
        const F32x4 al = abs(vl);
        const F32x4 ar = abs(vr);
        const M32x4 okL = greaterEqual(al, lo) & lessEqual(al, hi);
        const M32x4 okR = greaterEqual(ar, lo) & lessEqual(ar, hi);
        const F32x4 sl = select(okL, vl, zero);
        const F32x4 sr = select(okR, vr, zero);
        sl.store(l + f);
        sr.store(r + f);
        p = max(p, max(abs(sl), abs(sr)));
    }
    return base::simd::horizontalMax(p);
}
} // namespace

std::uint8_t GlobalVoicePool::clampChokeGroup(int group) noexcept
{
    if (group <= 0)
        return 0;
    return group > 255 ? std::uint8_t {255} : static_cast<std::uint8_t>(group);
}

int GlobalVoicePool::clampFrame(int frame) noexcept
{
    if (frame < 0)
        return 0;
    return frame >= kBlockFrames ? kBlockFrames - 1 : frame;
}

float GlobalVoicePool::sanitizePeak(float peak) noexcept
{
    return (std::isfinite(peak) && peak > 0.0f) ? peak : 0.0f;
}

void GlobalVoicePool::releaseStretchLane(int slot) noexcept
{
    if (! validSlot(slot))
        return;
    const auto idx = static_cast<std::size_t>(slot);
    if (stretchLane_[idx] >= 0 && stretchBank_ != nullptr)
        stretchBank_->releaseLane(stretchLane_[idx]);
    stretchLane_[idx] = -1;
    masterTempoSlotsMask_ &= ~(std::uint64_t {1} << static_cast<unsigned>(slot));
    voices_[idx].attachStretch(nullptr, -1);
}

void GlobalVoicePool::ensureStretchLane(int slot, StretchMode mode) noexcept
{
    if (! validSlot(slot))
        return;
    const auto idx = static_cast<std::size_t>(slot);
    const std::uint64_t slotBit = std::uint64_t {1} << static_cast<unsigned>(slot);
    if (mode == StretchMode::MasterTempo)
    {
        masterTempoSlotsMask_ |= slotBit;
        if (stretchBank_ != nullptr)
        {
            if (stretchLane_[idx] < 0)
            {
                const int lane = stretchBank_->acquireLane();
                if (lane >= 0)
                {
                    voices_[idx].attachStretch(stretchBank_, lane);
                    stretchLane_[idx] = static_cast<std::int8_t>(lane);
                }
                else
                {
                    voices_[idx].attachStretch(nullptr, -1);
                }
            }
            else
            {
                voices_[idx].attachStretch(stretchBank_, stretchLane_[idx]);
            }
        }
        else
        {
            voices_[idx].attachStretch(nullptr, -1);
        }
        return;
    }
    if (stretchLane_[idx] >= 0 && ! voices_[idx].stretching())
        releaseStretchLane(slot);
    else if (stretchLane_[idx] < 0)
    {
        masterTempoSlotsMask_ &= ~slotBit;
        voices_[idx].attachStretch(nullptr, -1);
    }
    else
    {
        masterTempoSlotsMask_ |= slotBit;
    }
}

void GlobalVoicePool::applyTrackModsToSlot(int slot, int rack, int track) noexcept
{
    const auto& mods = trackModCents_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
    auto& v = voices_[static_cast<std::size_t>(slot)];
    for (int s = 0; s < kModSources; ++s)
        v.setModCents(s, mods[static_cast<std::size_t>(s)]);
}

void GlobalVoicePool::applyTrackEnvModToSlot(int slot, int rack, int track) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const std::uint8_t mask = trackEnvModMask_[ri][ti];
    for (int f = 0; f < kEnvModFields; ++f)
    {
        const mod::ModValue* mv = ((mask >> f) & 1u) != 0 ? &trackEnvMod_[ri][ti][static_cast<std::size_t>(f)] : nullptr;
        envelopes_.setModulation(slot, static_cast<mod::AmpEnvField>(f), mv);
    }
}

void GlobalVoicePool::prepare(double sampleRate, int maxBlock) // rt-ok: message thread setup
{
    maxBlock_ = maxBlock > 0 ? maxBlock : kBlockFrames;
    const bool valid = std::isfinite(sampleRate) && sampleRate > 0.0;
    sampleRate_ = valid ? sampleRate : 0.0;
    const double voiceRate = valid ? sampleRate : base::kEngineRate;
    bpm_ = kDefaultBpm;
    nextSeq_ = 0;
    softVoiceCap_ = base::kGlobalVoices;
    gatedRacksMask_ = 0;
    masterTempoSlotsMask_ = 0;
    prepareDirty_ = true;
    wasScratchMode_ = false;
    lastPrepareBpm_ = 0.0;
    lastTempoVersion_ = 0;
    lastStretchGen_ = 0;
    slotReapAction_.fill(0);
    stealTailReap_.fill(0);
    hasPendingReap_.store(false, std::memory_order_relaxed);
    clearAllStealTails();
    envelopes_.prepare(voiceRate);
    envelopes_.setTempo(bpm_);
    for (auto& row : envParams_)
        row.fill(mod::AmpEnvParams {});
    for (auto& rackMods : trackModCents_)
        for (auto& trkMods : rackMods)
            trkMods.fill(0.0f);
    for (auto& rackEnv : trackEnvMod_)
        for (auto& trkEnv : rackEnv)
            trkEnv.fill(mod::ModValue {});
    for (auto& row : trackEnvModMask_)
        row.fill(0);
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        releaseStretchLane(i);
        voices_[idx].prepare(voiceRate, maxBlock_);
        voices_[idx].setSample(nullptr);
        meta_[idx] = {};
        slotUsesEnv_[idx] = false;
    }
    rebuildActiveMasks();
}

bool GlobalVoicePool::setSampleRate(double sampleRate) noexcept
{
    if (! std::isfinite(sampleRate) || sampleRate <= 0.0)
    {
        sampleRate_ = sampleRate;
        return false;
    }
    sampleRate_ = sampleRate;
    prepareDirty_ = true;
    clearAllStealTails();
    envelopes_.prepare(sampleRate_);
    envelopes_.setTempo(bpm_);
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        releaseStretchLane(i);
        voices_[idx].prepare(sampleRate_, maxBlock_);
        slotUsesEnv_[idx] = false;
    }
    return true;
}

void GlobalVoicePool::prepareBlock(double projectBpm, stretch::StretcherBank& stretch, int focusedRack,
                                   bool scratchMode, float scratchPos, bool scratchContact, bool scratchHold,
                                   bool scratchDirect, std::uint16_t scratchTargets) noexcept
{
    if (activeCount_ == 0)
        return;

    const std::uint32_t tempoVer = stretch.tempoVersion();
    const std::uint32_t stretchGen = stretch.generation();
    if (! prepareDirty_ && ! scratchMode && ! wasScratchMode_ && masterTempoSlotsMask_ == 0 &&
        projectBpm == lastPrepareBpm_ && tempoVer == lastTempoVersion_ && stretchGen == lastStretchGen_)
        return;

    for (std::uint32_t rm = activeScenesMask_; rm != 0; rm &= rm - 1)
    {
        const int r = __builtin_ctz(rm);
        const auto ri = static_cast<std::size_t>(r);
        for (std::uint32_t tm = activeTracksMask_[ri]; tm != 0; tm &= tm - 1)
        {
            const int t = __builtin_ctz(tm);
            const auto ti = static_cast<std::size_t>(t);
            const float sampleBpm = stretch.sampleTempo(r, t);
            const bool scratch = scratchMode && (r == focusedRack) && ((scratchTargets & (1u << t)) != 0);
            for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
            {
                const int slot = __builtin_ctzll(sm);
                auto& v = voices_[static_cast<std::size_t>(slot)];
                v.setTempo(projectBpm, sampleBpm);
                v.grantPrimes(stretch.grantPrimes(v.masterTempoStarts()));
                v.setScratch(scratch, scratchPos, scratchContact, scratchHold, scratchDirect);
            }
        }
    }

    lastPrepareBpm_ = projectBpm;
    lastTempoVersion_ = tempoVer;
    lastStretchGen_ = stretchGen;
    wasScratchMode_ = scratchMode;
    prepareDirty_ = false;
}

void GlobalVoicePool::reapFinished() noexcept
{
    if (! hasPendingReap_.exchange(false, std::memory_order_acq_rel))
        return;
    bool freed = false;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        const std::uint8_t action = slotReapAction_[idx];
        if (action == 0)
            continue;
        slotReapAction_[idx] = 0;
        if (action == 1)
        {
            freeSlot(i);
            freed = true;
        }
        else if (action == 2)
        {
            releaseStretchLane(i);
        }
    }
    for (int k = 0; k < kMaxStealTails; ++k)
    {
        const auto ki = static_cast<std::size_t>(k);
        if (stealTailReap_[ki] == 0)
            continue;
        stealTailReap_[ki] = 0;
        clearStealTail(k);
        freed = true;
    }
    if (freed)
        rebuildActiveMasks();
}

void GlobalVoicePool::setTempo(double bpm) noexcept
{
    if (! std::isfinite(bpm) || bpm <= 0.0 || bpm == bpm_)
        return;
    bpm_ = bpm;
    envelopes_.setTempo(bpm_);
}

void GlobalVoicePool::setEnvParams(int rack, int track, const mod::AmpEnvParams& params, double bpm) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    envParams_[ri][ti] = params;
    if (std::isfinite(bpm) && bpm > 0.0)
        bpm_ = bpm;
    for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
    {
        const int i = __builtin_ctzll(sm);
        if (slotUsesEnv_[static_cast<std::size_t>(i)])
            envelopes_.setParams(i, params, bpm_);
    }
}

const mod::AmpEnvParams& GlobalVoicePool::envParams(int rack, int track) const noexcept
{
    static const mod::AmpEnvParams kDefault {};
    if (! validScene(rack) || ! validTrack(track))
        return kDefault;
    return envParams_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
}

void GlobalVoicePool::setSoftVoiceCap(int cap) noexcept
{
    if (cap < 1)
        softVoiceCap_ = 1;
    else if (cap > base::kGlobalVoices)
        softVoiceCap_ = base::kGlobalVoices;
    else
        softVoiceCap_ = cap;
}

int GlobalVoicePool::voicesForRack(int rack) const noexcept
{
    if (! validScene(rack))
        return 0;
    const auto ri = static_cast<std::size_t>(rack);
    int count = 0;
    for (std::uint32_t tm = activeTracksMask_[ri]; tm != 0; tm &= tm - 1)
    {
        const int t = __builtin_ctz(tm);
        count += std::popcount(trackSlotMask_[ri][static_cast<std::size_t>(t)]);
    }
    return count;
}

int GlobalVoicePool::selectStealVictim(int scene, int track, std::uint8_t cg) const noexcept
{
    if (activeCount_ < softVoiceCap_)
    {
        const std::uint64_t allSlotsMask = (std::uint64_t {1} << base::kGlobalVoices) - 1;
        const std::uint64_t freeMask = (~occupiedMask_) & allSlotsMask;
        if (freeMask != 0)
            return __builtin_ctzll(freeMask);
    }

    int releaseVictim = -1;
    int gatedVictim = -1;
    int groupVictim = -1;
    int globalVictim = -1;

    for (std::uint64_t om = occupiedMask_; om != 0; om &= om - 1)
    {
        const int i = __builtin_ctzll(om);
        const auto& m = meta_[static_cast<std::size_t>(i)];

        // Tier 1: slots in release tail with lowest peakEnv (oldest triggerSeq on tie).
        if (m.inReleaseTail)
        {
            if (releaseVictim < 0)
            {
                releaseVictim = i;
            }
            else
            {
                const auto& best = meta_[static_cast<std::size_t>(releaseVictim)];
                if (m.peakEnv < best.peakEnv || (m.peakEnv == best.peakEnv && m.triggerSeq < best.triggerSeq))
                    releaseVictim = i;
            }
        }

        // Tier 2: slots belonging to gated/muted Racks with lowest peakEnv (oldest triggerSeq on tie).
        if (validScene(m.scene) && ((gatedRacksMask_ >> m.scene) & 1u) != 0)
        {
            if (gatedVictim < 0)
            {
                gatedVictim = i;
            }
            else
            {
                const auto& gBest = meta_[static_cast<std::size_t>(gatedVictim)];
                if (m.peakEnv < gBest.peakEnv || (m.peakEnv == gBest.peakEnv && m.triggerSeq < gBest.triggerSeq))
                    gatedVictim = i;
            }
        }

        // Tier 3: slots in same (rack, track) or same (rack, chokeGroup) — strictly rack-scoped.
        const bool sameTrack = (m.scene == scene && m.track == track);
        const bool sameChoke = (cg != 0 && m.scene == scene && m.chokeGroup == cg);
        if (sameTrack || sameChoke)
        {
            if (groupVictim < 0 || m.triggerSeq < meta_[static_cast<std::size_t>(groupVictim)].triggerSeq)
                groupVictim = i;
        }

        // Tier 4: any active slot globally with lowest peakEnv (oldest triggerSeq on tie).
        if (globalVictim < 0)
        {
            globalVictim = i;
        }
        else
        {
            const auto& aBest = meta_[static_cast<std::size_t>(globalVictim)];
            if (m.peakEnv < aBest.peakEnv || (m.peakEnv == aBest.peakEnv && m.triggerSeq < aBest.triggerSeq))
                globalVictim = i;
        }
    }

    if (releaseVictim >= 0)
        return releaseVictim;
    if (gatedVictim >= 0)
        return gatedVictim;
    if (groupVictim >= 0)
        return groupVictim;
    return globalVictim >= 0 ? globalVictim : 0;
}

int GlobalVoicePool::acquireSlot(int scene, int track, std::uint8_t cg, int stealFrame) noexcept
{
    if (activeCount_ < softVoiceCap_)
    {
        const std::uint64_t allSlotsMask = (std::uint64_t {1} << base::kGlobalVoices) - 1;
        const std::uint64_t freeMask = (~occupiedMask_) & allSlotsMask;
        if (freeMask != 0)
            return __builtin_ctzll(freeMask);
    }
    const int victim = selectStealVictim(scene, track, cg);
    const auto idx = static_cast<std::size_t>(victim);
    if (meta_[idx].occupied && meta_[idx].scene == scene && meta_[idx].track == track)
        voices_[idx].stop(clampFrame(stealFrame), TrackVoice::kFadeMs);
    return victim;
}

void GlobalVoicePool::freeSlot(int slot) noexcept
{
    const auto idx = static_cast<std::size_t>(slot);
    slotReapAction_[idx] = 0;
    releaseStretchLane(slot);
    const double rate = (std::isfinite(sampleRate_) && sampleRate_ > 0.0) ? sampleRate_ : base::kEngineRate;
    voices_[idx].prepare(rate, maxBlock_);
    voices_[idx].setSample(nullptr);
    if (slotUsesEnv_[idx])
    {
        envelopes_.reset(slot);
        slotUsesEnv_[idx] = false;
    }
    if (meta_[idx].occupied)
        --activeCount_;
    meta_[idx] = {};
}

int GlobalVoicePool::findStealTail(int scene, int track) const noexcept
{
    for (std::uint32_t m = activeStealTailsMask_; m != 0u; m &= m - 1u)
    {
        const int k = __builtin_ctz(m);
        const auto& st = stealTails_[static_cast<std::size_t>(k)];
        if (st.scene == scene && st.track == track && st.pos < st.len)
            return k;
    }
    return -1;
}

void GlobalVoicePool::clearStealTail(int tailIdx) noexcept
{
    if (tailIdx < 0 || tailIdx >= kMaxStealTails)
        return;
    auto& st = stealTails_[static_cast<std::size_t>(tailIdx)];
    st.scene = -1;
    st.track = -1;
    st.len = 0;
    st.pos = 0;
    stealTailReap_[static_cast<std::size_t>(tailIdx)] = 0;
    activeStealTailsMask_ = static_cast<std::uint16_t>(activeStealTailsMask_ & ~(1u << static_cast<unsigned>(tailIdx)));
}

void GlobalVoicePool::clearStealTailsForRack(int rack) noexcept
{
    for (std::uint32_t m = activeStealTailsMask_; m != 0u; m &= m - 1u)
    {
        const int k = __builtin_ctz(m);
        if (stealTails_[static_cast<std::size_t>(k)].scene == rack)
            clearStealTail(k);
    }
}

void GlobalVoicePool::clearStealTailForTrack(int rack, int track) noexcept
{
    const int k = findStealTail(rack, track);
    if (k >= 0)
        clearStealTail(k);
}

void GlobalVoicePool::clearAllStealTails() noexcept
{
    for (int k = 0; k < kMaxStealTails; ++k)
    {
        auto& st = stealTails_[static_cast<std::size_t>(k)];
        st.scene = -1;
        st.track = -1;
        st.len = 0;
        st.pos = 0;
    }
    stealTailReap_.fill(0);
    activeStealTailsMask_ = 0;
}

void GlobalVoicePool::captureCrossTrackStealTail(int slot, int victimScene, int victimTrack, int stealFrame) noexcept
{
    if (! validSlot(slot) || ! validScene(victimScene) || ! validTrack(victimTrack))
        return;
    const auto idx = static_cast<std::size_t>(slot);
    auto& v = voices_[idx];
    if (! v.active())
        return;

    const int f = clampFrame(stealFrame);
    const int fade = std::max(1, v.fadeFrames());
    const int totalFrames = std::min(kMaxStealTailFrames, f + fade);
    if (totalFrames <= 0)
        return;

    // Locate an existing StealTail for (victimScene, victimTrack), a free entry, or the shortest remaining entry.
    int tailIdx = findStealTail(victimScene, victimTrack);
    bool reusingSame = (tailIdx >= 0);
    if (! reusingSame)
    {
        const std::uint16_t allMask = static_cast<std::uint16_t>((1u << kMaxStealTails) - 1u);
        const std::uint16_t freeMask = static_cast<std::uint16_t>((~activeStealTailsMask_) & allMask);
        if (freeMask != 0u)
        {
            tailIdx = std::countr_zero(freeMask);
        }
        else
        {
            int bestIdx = 0;
            int bestRem = kMaxStealTailFrames + 1;
            for (int k = 0; k < kMaxStealTails; ++k)
            {
                const auto& cand = stealTails_[static_cast<std::size_t>(k)];
                const int rem = cand.len - cand.pos;
                if (rem < bestRem)
                {
                    bestRem = rem;
                    bestIdx = k;
                }
            }
            tailIdx = bestIdx;
        }
    }

    auto& st = stealTails_[static_cast<std::size_t>(tailIdx)];
    stealTailReap_[static_cast<std::size_t>(tailIdx)] = 0;
    if (reusingSame)
    {
        const int rem = st.len - st.pos;
        if (rem > 0 && st.pos > 0)
        {
            std::memmove(st.buf[0], st.buf[0] + st.pos, static_cast<std::size_t>(rem) * sizeof(float));
            std::memmove(st.buf[1], st.buf[1] + st.pos, static_cast<std::size_t>(rem) * sizeof(float));
        }
        st.pos = 0;
        st.len = rem > 0 ? rem : 0;
        if (totalFrames > st.len)
        {
            std::memset(st.buf[0] + st.len, 0, static_cast<std::size_t>(totalFrames - st.len) * sizeof(float));
            std::memset(st.buf[1] + st.len, 0, static_cast<std::size_t>(totalFrames - st.len) * sizeof(float));
        }
    }
    else
    {
        st.scene = static_cast<std::int8_t>(victimScene);
        st.track = static_cast<std::int8_t>(victimTrack);
        st.pos = 0;
        st.len = 0;
        std::memset(st.buf[0], 0, static_cast<std::size_t>(totalFrames) * sizeof(float));
        std::memset(st.buf[1], 0, static_cast<std::size_t>(totalFrames) * sizeof(float));
    }

    // Queue a 2 ms click-free linear fade-out on the victim and pre-render strictly into its own (scene, track) tail.
    v.stop(f, TrackVoice::kFadeMs);
    alignas(16) float tmpL[kBlockFrames];
    alignas(16) float tmpR[kBlockFrames];
    alignas(16) float tailL[kBlockFrames];
    alignas(16) float tailR[kBlockFrames];
    int rendered = 0;
    while (rendered < totalFrames && v.active())
    {
        const bool hasTail = v.hasTailOrEvents();
        if (hasTail)
        {
            std::memset(tailL, 0, sizeof(tailL));
            std::memset(tailR, 0, sizeof(tailR));
        }
        v.render(tmpL, tmpR, tailL, tailR);
        if (slotUsesEnv_[idx] && ! v.deferred())
            envelopes_.process(slot, tmpL, tmpR);
        if (hasTail)
        {
            dsp::add(tmpL, tailL, kBlockFrames);
            dsp::add(tmpR, tailR, kBlockFrames);
        }
        sanitizeChannel(tmpL);
        sanitizeChannel(tmpR);
        const int n = std::min(kBlockFrames, totalFrames - rendered);
        for (int j = 0; j < n; ++j)
        {
            st.buf[0][rendered + j] += tmpL[j];
            st.buf[1][rendered + j] += tmpR[j];
        }
        rendered += n;
    }

    st.len = std::max(st.len, rendered);
    if (st.len > 0)
        activeStealTailsMask_ = static_cast<std::uint16_t>(activeStealTailsMask_ | (1u << static_cast<unsigned>(tailIdx)));
    else
        clearStealTail(tailIdx);
}

int GlobalVoicePool::allocateSlot(int scene, int track, int chokeGroup, float peakEnv, bool inReleaseTail) noexcept
{
    if (! validScene(scene) || ! validTrack(track) || ! std::isfinite(sampleRate_) || sampleRate_ <= 0.0 ||
        isRackGated(scene))
        return -1;
    const std::uint8_t cg = clampChokeGroup(chokeGroup);
    const int slot = acquireSlot(scene, track, cg, 0);
    const auto idx = static_cast<std::size_t>(slot);
    const bool crossTrackSteal = meta_[idx].occupied && (meta_[idx].scene != scene || meta_[idx].track != track);
    slotReapAction_[idx] = 0;
    if (crossTrackSteal)
    {
        captureCrossTrackStealTail(slot, meta_[idx].scene, meta_[idx].track, 0);
        const double rate = (std::isfinite(sampleRate_) && sampleRate_ > 0.0) ? sampleRate_ : base::kEngineRate;
        releaseStretchLane(slot);
        voices_[idx].prepare(rate, maxBlock_);
        voices_[idx].setSample(nullptr);
    }
    else
    {
        releaseStretchLane(slot);
    }
    if (slotUsesEnv_[idx])
    {
        envelopes_.reset(slot);
        slotUsesEnv_[idx] = false;
    }
    auto& m = meta_[idx];
    m.scene = static_cast<std::int8_t>(scene);
    m.track = static_cast<std::int8_t>(track);
    m.chokeGroup = cg;
    m.slice = -1;
    m.noteId = -1;
    m.triggerSeq = ++nextSeq_;
    m.peakEnv = sanitizePeak(peakEnv);
    m.inReleaseTail = inReleaseTail;
    m.occupied = true;
    prepareDirty_ = true;
    rebuildActiveMasks();
    return slot;
}

int GlobalVoicePool::trigger(int scene, int track, int chokeGroup, const SampleBuffer* sample,
                             const PlaybackParams& params, float modCents, int frame, float tailGain,
                             float envPeak) noexcept
{
    if (sample == nullptr || ! validScene(scene) || ! validTrack(track) ||
        ! std::isfinite(sampleRate_) || sampleRate_ <= 0.0 || isRackGated(scene))
        return -1;
    const std::uint8_t cg = clampChokeGroup(chokeGroup);
    const int f = clampFrame(frame);
    const int slot = acquireSlot(scene, track, cg, f);
    const auto idx = static_cast<std::size_t>(slot);
    const bool crossTrackSteal = meta_[idx].occupied && (meta_[idx].scene != scene || meta_[idx].track != track);
    slotReapAction_[idx] = 0;
    if (crossTrackSteal)
    {
        captureCrossTrackStealTail(slot, meta_[idx].scene, meta_[idx].track, f);
        const double rate = (std::isfinite(sampleRate_) && sampleRate_ > 0.0) ? sampleRate_ : base::kEngineRate;
        releaseStretchLane(slot);
        voices_[idx].prepare(rate, maxBlock_);
        voices_[idx].setSample(nullptr);
    }
    if (slotUsesEnv_[idx])
    {
        envelopes_.reset(slot);
        slotUsesEnv_[idx] = false;
    }
    ensureStretchLane(slot, params.stretch);
    applyTrackModsToSlot(slot, scene, track);

    auto& voice = voices_[idx];
    voice.setSample(sample);
    const float safeMod = std::isfinite(modCents) ? modCents : 0.0f;
    const float safeTail = (! crossTrackSteal && std::isfinite(tailGain)) ? tailGain : 0.0f;
    voice.start(params, safeMod, f, safeTail);

    auto& m = meta_[idx];
    m.scene = static_cast<std::int8_t>(scene);
    m.track = static_cast<std::int8_t>(track);
    m.chokeGroup = cg;
    m.slice = -1;
    m.noteId = -1;
    m.triggerSeq = ++nextSeq_;
    m.peakEnv = sanitizePeak(envPeak);
    m.inReleaseTail = false;
    m.occupied = true;
    prepareDirty_ = true;
    rebuildActiveMasks();
    return slot;
}

int GlobalVoicePool::trigger(const notes::NoteEvent& ev, int chokeGroup, const SampleBuffer* buf,
                             const PlaybackParams& params, const mod::AmpEnvParams& env, float modCents,
                             bool gate) noexcept
{
    const int rack = static_cast<int>(ev.rack);
    const int track = static_cast<int>(ev.track);
    if (! validScene(rack) || ! validTrack(track) || ! std::isfinite(sampleRate_) || sampleRate_ <= 0.0)
        return -1;

    const int frame = clampFrame(ev.frame);
    switch (ev.kind)
    {
        case notes::NoteKind::Off:
            noteOff(rack, track, ev.noteId, frame);
            return -1;
        case notes::NoteKind::AllOff:
            noteOff(rack, track, notes::kNoNote, frame);
            return -1;
        case notes::NoteKind::Choke:
            releaseTrack(rack, track, frame);
            return -1;
        case notes::NoteKind::LockOnly:
        case notes::NoteKind::Half:
        {
            const auto ri = static_cast<std::size_t>(rack);
            const auto ti = static_cast<std::size_t>(track);
            for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
            {
                const int i = __builtin_ctzll(sm);
                const auto idx = static_cast<std::size_t>(i);
                voices_[idx].update(params);
                if (params.stretch == StretchMode::MasterTempo)
                    masterTempoSlotsMask_ |= (std::uint64_t {1} << i);
                if (slotUsesEnv_[idx])
                {
                    notes::NoteEvent envEv = ev;
                    envEv.track = static_cast<std::uint8_t>(i);
                    envEv.frame = static_cast<std::uint8_t>(frame);
                    envelopes_.trigger(envEv, ev.kind == notes::NoteKind::Half ? gate : false);
                }
            }
            prepareDirty_ = true;
            return -1;
        }
        case notes::NoteKind::Bend:
        case notes::NoteKind::Pressure:
        case notes::NoteKind::Cc:
        case notes::NoteKind::Expr:
            return -1;
        case notes::NoteKind::On:
            break;
    }

    if (isRackGated(rack) || buf == nullptr)
        return -1;

    const std::uint8_t cg = clampChokeGroup(chokeGroup);
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    int slot = -1;
    bool reusedSameTrack = false;
    if (trackSlotMask_[ri][ti] != 0)
    {
        slot = latestSlotFor(rack, track);
        reusedSameTrack = (slot >= 0);
    }
    if (! reusedSameTrack)
        slot = acquireSlot(rack, track, cg, frame);

    const auto idx = static_cast<std::size_t>(slot);
    const bool crossTrackSteal =
        ! reusedSameTrack && meta_[idx].occupied && (meta_[idx].scene != rack || meta_[idx].track != track);
    slotReapAction_[idx] = 0;

    float tailGain = 0.0f;
    if (reusedSameTrack)
    {
        tailGain = slotUsesEnv_[idx] ? envelopes_.currentGain(slot) : 1.0f;
    }
    else
    {
        if (crossTrackSteal)
        {
            captureCrossTrackStealTail(slot, meta_[idx].scene, meta_[idx].track, frame);
            const double rate = (std::isfinite(sampleRate_) && sampleRate_ > 0.0) ? sampleRate_ : base::kEngineRate;
            releaseStretchLane(slot);
            voices_[idx].prepare(rate, maxBlock_);
            voices_[idx].setSample(nullptr);
        }
        envelopes_.reset(slot);
        tailGain = 0.0f;
    }

    envelopes_.setParams(slot, env, bpm_);
    applyTrackEnvModToSlot(slot, rack, track);
    slotUsesEnv_[idx] = true;

    notes::NoteEvent envEv = ev;
    envEv.track = static_cast<std::uint8_t>(slot);
    envEv.frame = static_cast<std::uint8_t>(frame);
    envelopes_.trigger(envEv, gate);

    ensureStretchLane(slot, params.stretch);
    applyTrackModsToSlot(slot, rack, track);

    auto& voice = voices_[idx];
    voice.setSample(buf);
    const float safeMod = std::isfinite(modCents) ? modCents : 0.0f;
    voice.start(params, safeMod, frame, tailGain);

    const std::uint8_t vel = ev.velocity < 1 ? 1 : (ev.velocity > 127 ? 127 : ev.velocity);
    const float initPeak = env.velocitySensitive
                               ? (static_cast<float>(vel) / 127.0f) * (static_cast<float>(vel) / 127.0f)
                               : 1.0f;

    auto& m = meta_[idx];
    m.scene = static_cast<std::int8_t>(rack);
    m.track = static_cast<std::int8_t>(track);
    m.chokeGroup = cg;
    m.slice = -1;
    m.noteId = ev.noteId;
    m.triggerSeq = ++nextSeq_;
    m.peakEnv = sanitizePeak(initPeak);
    m.inReleaseTail = false;
    m.occupied = true;
    prepareDirty_ = true;
    rebuildActiveMasks();
    return slot;
}

TrackVoice* GlobalVoicePool::slotVoice(int slot) noexcept
{
    return validSlot(slot) ? &voices_[static_cast<std::size_t>(slot)] : nullptr;
}

const TrackVoice* GlobalVoicePool::slotVoice(int slot) const noexcept
{
    return validSlot(slot) ? &voices_[static_cast<std::size_t>(slot)] : nullptr;
}

const VoiceSlotMeta& GlobalVoicePool::slotMeta(int slot) const noexcept
{
    static const VoiceSlotMeta kEmpty {};
    return validSlot(slot) ? meta_[static_cast<std::size_t>(slot)] : kEmpty;
}

void GlobalVoicePool::setSlotSlice(int slot, int slice) noexcept
{
    if (! validSlot(slot))
        return;
    auto& m = meta_[static_cast<std::size_t>(slot)];
    if (! m.occupied)
        return;
    const int clamped = slice < -1 ? -1 : (slice > 127 ? 127 : slice);
    m.slice = static_cast<std::int8_t>(clamped);
}

void GlobalVoicePool::hardStop() noexcept
{
    const double rate = (std::isfinite(sampleRate_) && sampleRate_ > 0.0) ? sampleRate_ : base::kEngineRate;
    slotReapAction_.fill(0);
    stealTailReap_.fill(0);
    hasPendingReap_.store(false, std::memory_order_relaxed);
    clearAllStealTails();
    for (std::uint64_t om = occupiedMask_; om != 0; om &= om - 1)
    {
        const int i = __builtin_ctzll(om);
        const auto idx = static_cast<std::size_t>(i);
        releaseStretchLane(i);
        voices_[idx].prepare(rate, maxBlock_);
        voices_[idx].setSample(nullptr);
        envelopes_.reset(i);
        slotUsesEnv_[idx] = false;
        meta_[idx] = {};
    }
    masterTempoSlotsMask_ = 0;
    prepareDirty_ = true;
    rebuildActiveMasks();
}

void GlobalVoicePool::stopPlayback(bool loopsOnly) noexcept
{
    if (! loopsOnly)
    {
        hardStop();
        return;
    }
    bool changed = false;
    for (std::uint64_t om = occupiedMask_; om != 0; om &= om - 1)
    {
        const int i = __builtin_ctzll(om);
        const auto idx = static_cast<std::size_t>(i);
        auto& v = voices_[idx];
        const bool wasDeferred = v.deferred();
        v.stopPlayback(true);
        if (wasDeferred && ! v.active() && ! v.deferred())
        {
            freeSlot(i);
            changed = true;
        }
    }
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::releaseTrack(int scene, int track, int frame) noexcept
{
    if (! validScene(scene) || ! validTrack(track))
        return;
    const int f = clampFrame(frame);
    const auto ri = static_cast<std::size_t>(scene);
    const auto ti = static_cast<std::size_t>(track);
    bool changed = false;
    for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
    {
        const int i = __builtin_ctzll(sm);
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        if (voices_[idx].sample() != nullptr || voices_[idx].active() || voices_[idx].deferred())
        {
            voices_[idx].stop(f, TrackVoice::kFadeMs);
            if (slotUsesEnv_[idx])
                envelopes_.kill(i, f);
            m.inReleaseTail = true;
        }
        else
        {
            freeSlot(i);
            changed = true;
        }
    }
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::cullTrack(int rack, int track) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    bool changed = false;
    for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
    {
        freeSlot(__builtin_ctzll(sm));
        changed = true;
    }
    if (findStealTail(rack, track) >= 0)
    {
        clearStealTailForTrack(rack, track);
        changed = true;
    }
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::releaseRack(int rack, int frame) noexcept
{
    if (! validScene(rack))
        return;
    const int f = clampFrame(frame);
    const auto ri = static_cast<std::size_t>(rack);
    bool changed = false;
    for (std::uint32_t tm = activeTracksMask_[ri]; tm != 0; tm &= tm - 1)
    {
        const int t = __builtin_ctz(tm);
        for (std::uint64_t sm = trackSlotMask_[ri][static_cast<std::size_t>(t)]; sm != 0; sm &= sm - 1)
        {
            const int i = __builtin_ctzll(sm);
            voices_[static_cast<std::size_t>(i)].stop(f, TrackVoice::kFadeMs);
            freeSlot(i);
            changed = true;
        }
    }
    const std::uint16_t prevTails = activeStealTailsMask_;
    clearStealTailsForRack(rack);
    if (activeStealTailsMask_ != prevTails)
        changed = true;
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::fadeOutRack(int rack, int frame) noexcept
{
    if (! validScene(rack))
        return;
    const int f = clampFrame(frame);
    const auto ri = static_cast<std::size_t>(rack);
    bool changed = false;
    for (std::uint32_t tm = activeTracksMask_[ri]; tm != 0; tm &= tm - 1)
    {
        const int t = __builtin_ctz(tm);
        for (std::uint64_t sm = trackSlotMask_[ri][static_cast<std::size_t>(t)]; sm != 0; sm &= sm - 1)
        {
            const int i = __builtin_ctzll(sm);
            const auto idx = static_cast<std::size_t>(i);
            auto& m = meta_[idx];
            if (voices_[idx].sample() != nullptr || voices_[idx].active() || voices_[idx].deferred())
            {
                voices_[idx].stop(f, TrackVoice::kFadeMs);
                if (slotUsesEnv_[idx])
                    envelopes_.kill(i, f);
                m.inReleaseTail = true;
            }
            else
            {
                freeSlot(i);
                changed = true;
            }
        }
    }
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::noteOff(int rack, int track, std::int32_t noteId, int frame) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    const int f = clampFrame(frame);
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    bool changed = false;
    for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
    {
        const int i = __builtin_ctzll(sm);
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        if (noteId != notes::kNoNote && noteId >= 0 && m.noteId != noteId)
            continue;
        if (slotUsesEnv_[idx])
        {
            notes::NoteEvent off {};
            off.rack = static_cast<std::uint8_t>(rack);
            off.track = static_cast<std::uint8_t>(i);
            off.kind = (noteId == notes::kNoNote || noteId < 0) ? notes::NoteKind::AllOff : notes::NoteKind::Off;
            off.frame = static_cast<std::uint8_t>(f);
            off.noteId = (noteId == notes::kNoNote || noteId < 0) ? notes::kNoNote : noteId;
            envelopes_.trigger(off, false);
        }
        else if (voices_[idx].sample() != nullptr || voices_[idx].active() || voices_[idx].deferred())
        {
            voices_[idx].stop(f, TrackVoice::kFadeMs);
            m.inReleaseTail = true;
        }
        else
        {
            freeSlot(i);
            changed = true;
        }
    }
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::chokeGroup(int scene, int group, int frame) noexcept
{
    if (! validScene(scene) || group <= 0)
        return;
    const int f = clampFrame(frame);
    const std::uint8_t cg = clampChokeGroup(group);
    const auto ri = static_cast<std::size_t>(scene);
    bool changed = false;
    for (std::uint32_t tm = activeTracksMask_[ri]; tm != 0; tm &= tm - 1)
    {
        const int t = __builtin_ctz(tm);
        for (std::uint64_t sm = trackSlotMask_[ri][static_cast<std::size_t>(t)]; sm != 0; sm &= sm - 1)
        {
            const int i = __builtin_ctzll(sm);
            const auto idx = static_cast<std::size_t>(i);
            auto& m = meta_[idx];
            if (m.chokeGroup != cg)
                continue;
            if (voices_[idx].sample() != nullptr || voices_[idx].active() || voices_[idx].deferred())
            {
                voices_[idx].stop(f, TrackVoice::kFadeMs);
                if (slotUsesEnv_[idx])
                    envelopes_.kill(i, f);
                m.inReleaseTail = true;
            }
            else
            {
                freeSlot(i);
                changed = true;
            }
        }
    }
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::clearTrackSample(int rack, int track) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    bool changed = false;
    for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
    {
        const int i = __builtin_ctzll(sm);
        const auto idx = static_cast<std::size_t>(i);
        voices_[idx].setSample(nullptr);
        if (! voices_[idx].active() && ! voices_[idx].deferred())
        {
            freeSlot(i);
            changed = true;
        }
    }
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::updateTrackPlayback(int rack, int track, const PlaybackParams& params) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
    {
        const int i = __builtin_ctzll(sm);
        voices_[static_cast<std::size_t>(i)].update(params);
        if (params.stretch == StretchMode::MasterTempo)
            masterTempoSlotsMask_ |= (std::uint64_t {1} << i);
        prepareDirty_ = true;
    }
}

void GlobalVoicePool::setTrackModCents(int rack, int track, int source, float cents) noexcept
{
    if (! validScene(rack) || ! validTrack(track) || source < 0 || source >= kModSources)
        return;
    const float safeCents = std::isfinite(cents) ? cents : 0.0f;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    trackModCents_[ri][ti][static_cast<std::size_t>(source)] = safeCents;
    for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
    {
        const int i = __builtin_ctzll(sm);
        voices_[static_cast<std::size_t>(i)].setModCents(source, safeCents);
    }
}

void GlobalVoicePool::setTrackEnvModulation(int rack, int track, mod::AmpEnvField field, const mod::ModValue* v) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    const int f = static_cast<int>(field);
    if (f < 0 || f >= kEnvModFields)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const auto bit = static_cast<std::uint8_t>(1u << f);
    if (v == nullptr)
    {
        trackEnvModMask_[ri][ti] = static_cast<std::uint8_t>(trackEnvModMask_[ri][ti] & ~bit);
    }
    else
    {
        trackEnvMod_[ri][ti][static_cast<std::size_t>(f)] = *v;
        trackEnvModMask_[ri][ti] = static_cast<std::uint8_t>(trackEnvModMask_[ri][ti] | bit);
    }
    for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
    {
        const int i = __builtin_ctzll(sm);
        if (slotUsesEnv_[static_cast<std::size_t>(i)])
            envelopes_.setModulation(i, field, v);
    }
}

int GlobalVoicePool::latestSlotFor(int rack, int track) const noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return -1;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    int bestSlot = -1;
    std::uint64_t bestSeq = 0;
    for (std::uint64_t sm = trackSlotMask_[ri][ti]; sm != 0; sm &= sm - 1)
    {
        const int i = __builtin_ctzll(sm);
        const auto& m = meta_[static_cast<std::size_t>(i)];
        if (bestSlot < 0 || m.triggerSeq > bestSeq)
        {
            bestSlot = i;
            bestSeq = m.triggerSeq;
        }
    }
    return bestSlot;
}

bool GlobalVoicePool::stretching(int rack, int track) const noexcept
{
    const int slot = latestSlotFor(rack, track);
    return slot >= 0 ? voices_[static_cast<std::size_t>(slot)].stretching() : false;
}

float GlobalVoicePool::playPosition(int rack, int track) const noexcept
{
    const int slot = latestSlotFor(rack, track);
    return slot >= 0 ? voices_[static_cast<std::size_t>(slot)].playPosition() : -1.0f;
}

std::int64_t GlobalVoicePool::position(int rack, int track) const noexcept
{
    const int slot = latestSlotFor(rack, track);
    return slot >= 0 ? voices_[static_cast<std::size_t>(slot)].position() : -1;
}

int GlobalVoicePool::playingSlice(int rack, int track) const noexcept
{
    const int slot = latestSlotFor(rack, track);
    if (slot < 0)
        return -1;
    const auto idx = static_cast<std::size_t>(slot);
    return voices_[idx].mainActive() ? static_cast<int>(meta_[idx].slice) : -1;
}

void GlobalVoicePool::fillPlayPositions(int rack, float* out16) const noexcept
{
    if (out16 == nullptr)
        return;
    std::fill_n(out16, base::kTracks, -1.0f);
    if (! validScene(rack))
        return;
    const auto ri = static_cast<std::size_t>(rack);
    for (std::uint32_t tm = activeTracksMask_[ri]; tm != 0; tm &= tm - 1)
    {
        const int t = __builtin_ctz(tm);
        std::uint64_t sm = trackSlotMask_[ri][static_cast<std::size_t>(t)];
        int bestSlot = -1;
        if ((sm & (sm - 1)) == 0 && sm != 0) [[likely]]
        {
            bestSlot = __builtin_ctzll(sm);
        }
        else
        {
            std::uint64_t bestSeq = 0;
            for (; sm != 0; sm &= sm - 1)
            {
                const int i = __builtin_ctzll(sm);
                const auto seq = meta_[static_cast<std::size_t>(i)].triggerSeq;
                if (bestSlot < 0 || seq > bestSeq)
                {
                    bestSlot = i;
                    bestSeq = seq;
                }
            }
        }
        if (bestSlot >= 0)
            out16[t] = voices_[static_cast<std::size_t>(bestSlot)].playPosition();
    }
}

void GlobalVoicePool::rebuildActiveMasks() noexcept
{
    int count = 0;
    std::uint16_t scenes = 0;
    std::uint64_t occ = 0;
    activeTracksMask_.fill(0);
    for (auto& row : trackSlotMask_)
        row.fill(0);
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto& m = meta_[static_cast<std::size_t>(i)];
        if (! m.occupied)
            continue;
        ++count;
        const std::uint64_t slotBit = std::uint64_t {1} << i;
        occ |= slotBit;
        if (validScene(m.scene))
        {
            const auto si = static_cast<std::size_t>(m.scene);
            scenes = static_cast<std::uint16_t>(scenes | (1u << m.scene));
            if (validTrack(m.track))
            {
                const auto ti = static_cast<std::size_t>(m.track);
                activeTracksMask_[si] = static_cast<std::uint16_t>(activeTracksMask_[si] | (1u << m.track));
                trackSlotMask_[si][ti] |= slotBit;
            }
        }
    }
    for (std::uint32_t m = activeStealTailsMask_; m != 0u; m &= m - 1u)
    {
        const int k = __builtin_ctz(m);
        const auto& st = stealTails_[static_cast<std::size_t>(k)];
        if (st.pos < st.len && validScene(st.scene) && validTrack(st.track))
        {
            const auto si = static_cast<std::size_t>(st.scene);
            scenes = static_cast<std::uint16_t>(scenes | (1u << static_cast<unsigned>(st.scene)));
            activeTracksMask_[si] =
                static_cast<std::uint16_t>(activeTracksMask_[si] | (1u << static_cast<unsigned>(st.track)));
        }
    }
    activeCount_ = count;
    activeScenesMask_ = scenes;
    occupiedMask_ = occ;
    masterTempoSlotsMask_ &= occ;
}

bool GlobalVoicePool::renderTrack(int scene, int track, float* dstL, float* dstR) noexcept
{
    if (! validScene(scene) || ! validTrack(track) || dstL == nullptr || dstR == nullptr)
        return false;

    std::uint64_t sm = trackSlotMask_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
    const int tailIdx = activeStealTailsMask_ != 0u ? findStealTail(scene, track) : -1;
    if (sm == 0 && tailIdx < 0)
        return false;

    bool occupancyChanged = false;
    auto mixStealTail = [&](bool overwrite) noexcept
    {
        if (tailIdx < 0)
            return;
        auto& st = stealTails_[static_cast<std::size_t>(tailIdx)];
        const int rem = st.len - st.pos;
        const int n = rem < kBlockFrames ? (rem > 0 ? rem : 0) : kBlockFrames;
        if (overwrite)
        {
            if (n > 0)
            {
                std::memcpy(dstL, st.buf[0] + st.pos, static_cast<std::size_t>(n) * sizeof(float));
                std::memcpy(dstR, st.buf[1] + st.pos, static_cast<std::size_t>(n) * sizeof(float));
            }
            if (n < kBlockFrames)
            {
                std::memset(dstL + n, 0, static_cast<std::size_t>(kBlockFrames - n) * sizeof(float));
                std::memset(dstR + n, 0, static_cast<std::size_t>(kBlockFrames - n) * sizeof(float));
            }
        }
        else if (n > 0)
        {
            for (int j = 0; j < n; ++j)
            {
                dstL[j] += st.buf[0][st.pos + j];
                dstR[j] += st.buf[1][st.pos + j];
            }
        }
        st.pos += n;
        if (st.pos >= st.len)
        {
            if (deferredReap_)
            {
                stealTailReap_[static_cast<std::size_t>(tailIdx)] = 1;
                hasPendingReap_.store(true, std::memory_order_release);
            }
            else
            {
                clearStealTail(tailIdx);
                occupancyChanged = true;
            }
        }
    };

    if (sm == 0)
    {
        mixStealTail(true);
        sanitizeChannel(dstL);
        sanitizeChannel(dstR);
        if (occupancyChanged)
            rebuildActiveMasks();
        return true;
    }
    auto finalizeSlot = [&](int i, std::size_t idx, TrackVoice& v, VoiceSlotMeta& m, float* tailL, float* tailR,
                            bool hasTail) noexcept
    {
        const bool envDone = slotUsesEnv_[idx] && envelopes_.finished(i);
        bool releaseEmpty = false;
        if (! v.deferred() && envDone) [[unlikely]]
        {
            if (! hasTail)
            {
                releaseEmpty = true;
            }
            else
            {
                sanitizeChannel(tailL);
                sanitizeChannel(tailR);
                releaseEmpty = (dsp::peakAbs(tailL, kBlockFrames) == 0.0f && dsp::peakAbs(tailR, kBlockFrames) == 0.0f);
            }
        }
        if (! v.deferred() && ((! v.active()) || releaseEmpty))
        {
            if (deferredReap_)
            {
                slotReapAction_[idx] = 1;
                hasPendingReap_.store(true, std::memory_order_release);
            }
            else
            {
                freeSlot(i);
                occupancyChanged = true;
            }
        }
        else if (! v.deferred() && envDone) [[unlikely]]
        {
            if (v.mainActive())
                v.stop(0, 0.1f);
            m.inReleaseTail = true;
        }
        else
        {
            if (stretchLane_[idx] >= 0 && ! v.stretching() && ! v.deferred() && v.masterTempoStarts() == 0)
            {
                if (deferredReap_)
                {
                    slotReapAction_[idx] = 2;
                    hasPendingReap_.store(true, std::memory_order_release);
                }
                else
                {
                    releaseStretchLane(i);
                }
            }
            const auto st = envelopes_.stage(i);
            const bool envReleasing =
                slotUsesEnv_[idx] &&
                (st == mod::AmpEnvStage::Release || st == mod::AmpEnvStage::Kill || st == mod::AmpEnvStage::BypassOut);
            m.inReleaseTail = m.inReleaseTail || (! v.mainActive() && v.active()) || envReleasing;
        }
    };

    // Single-slot fast path: render directly into dstL/dstR with zero intermediate buffer copies.
    if ((sm & (sm - 1)) == 0) [[likely]]
    {
        const int i = __builtin_ctzll(sm);
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        auto& v = voices_[idx];

        alignas(16) float tailL[kBlockFrames];
        alignas(16) float tailR[kBlockFrames];
        const bool hasTail = v.hasTailOrEvents();
        if (hasTail) [[unlikely]]
        {
            std::memset(tailL, 0, sizeof(tailL));
            std::memset(tailR, 0, sizeof(tailR));
        }
        v.render(dstL, dstR, tailL, tailR);
        if (slotUsesEnv_[idx] && ! v.deferred())
            envelopes_.process(i, dstL, dstR);
        if (hasTail) [[unlikely]]
        {
            dsp::add(dstL, tailL, kBlockFrames);
            dsp::add(dstR, tailR, kBlockFrames);
        }

        const float audioPeak = sanitizeAndPeak(dstL, dstR);
        const float heldPeak = std::max(audioPeak, m.peakEnv * 0.992f);
        m.peakEnv = slotUsesEnv_[idx] ? std::max(heldPeak, envelopes_.currentGain(i) * 0.25f) : heldPeak;
        finalizeSlot(i, idx, v, m, tailL, tailR, hasTail);
        if (tailIdx >= 0) [[unlikely]]
            mixStealTail(false);
        if (occupancyChanged)
            rebuildActiveMasks();
        return true;
    }

    // Multi-slot path: render first slot directly into dstL/dstR, accumulate remaining slots via stack scratch.
    bool first = true;
    alignas(16) float tailL[kBlockFrames];
    alignas(16) float tailR[kBlockFrames];
    alignas(16) float localL[kBlockFrames];
    alignas(16) float localR[kBlockFrames];
    for (; sm != 0; sm &= sm - 1)
    {
        const int i = __builtin_ctzll(sm);
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        auto& v = voices_[idx];

        const bool hasTail = v.hasTailOrEvents();
        if (hasTail)
        {
            std::memset(tailL, 0, sizeof(tailL));
            std::memset(tailR, 0, sizeof(tailR));
        }
        float* const outL = first ? dstL : localL;
        float* const outR = first ? dstR : localR;
        v.render(outL, outR, tailL, tailR);
        if (slotUsesEnv_[idx] && ! v.deferred())
            envelopes_.process(i, outL, outR);
        if (hasTail)
        {
            dsp::add(outL, tailL, kBlockFrames);
            dsp::add(outR, tailR, kBlockFrames);
        }

        const float audioPeak = sanitizeAndPeak(outL, outR);
        const float heldPeak = std::max(audioPeak, m.peakEnv * 0.992f);
        m.peakEnv = slotUsesEnv_[idx] ? std::max(heldPeak, envelopes_.currentGain(i) * 0.25f) : heldPeak;
        if (! first)
        {
            dsp::add(dstL, localL, kBlockFrames);
            dsp::add(dstR, localR, kBlockFrames);
        }
        first = false;
        finalizeSlot(i, idx, v, m, tailL, tailR, hasTail);
    }
    if (tailIdx >= 0) [[unlikely]]
        mixStealTail(false);
    if (occupancyChanged)
        rebuildActiveMasks();
    return true;
}
} // namespace engine::voice
