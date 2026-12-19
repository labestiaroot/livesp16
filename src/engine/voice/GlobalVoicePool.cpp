#include "engine/voice/GlobalVoicePool.h"
#include "engine/voice/GlobalVoicePoolInternal.h"

#include "dsp/BlockOps.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::voice
{
using detail::sanitizeAndPeak;
using detail::sanitizeChannel;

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
