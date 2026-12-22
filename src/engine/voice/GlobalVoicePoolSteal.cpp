#include "engine/voice/GlobalVoicePool.h"
#include "engine/voice/GlobalVoicePoolInternal.h"

#include "dsp/BlockOps.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace engine::voice
{
using detail::sanitizeChannel;

namespace
{
constexpr std::uint64_t allVoiceSlotsMask() noexcept
{
    if constexpr (base::kGlobalVoices >= 64)
        return ~std::uint64_t{0};
    else
        return (std::uint64_t{1} << static_cast<unsigned>(base::kGlobalVoices)) - 1u;
}
} // namespace

int GlobalVoicePool::selectStealVictim(int scene, int track, std::uint8_t cg) const noexcept
{
    if (activeCount_ < softVoiceCap_)
    {
        const std::uint64_t freeMask = (~occupiedMask_) & allVoiceSlotsMask();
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
        const std::uint64_t freeMask = (~occupiedMask_) & allVoiceSlotsMask();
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
        activeStealTailsMask_ =
            static_cast<std::uint16_t>(activeStealTailsMask_ | (1u << static_cast<unsigned>(tailIdx)));
    else
        clearStealTail(tailIdx);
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
    // Click-free 2 ms fade-out (aligned with fadeOutRack / releaseTrack / noteOff): never hard-cut active voices.
    fadeOutRack(rack, frame);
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
            notes::NoteEvent off{};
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
} // namespace engine::voice
