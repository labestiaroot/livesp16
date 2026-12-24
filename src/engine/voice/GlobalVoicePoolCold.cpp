#include "engine/voice/GlobalVoicePool.h"

#include "engine/voice/stretch/StretcherBank.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace engine::voice
{
std::uint8_t GlobalVoicePool::clampChokeGroup(int group) noexcept
{
    if (group <= 0)
        return 0;
    return group > 255 ? std::uint8_t{255} : static_cast<std::uint8_t>(group);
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
    masterTempoSlotsMask_ &= ~(std::uint64_t{1} << static_cast<unsigned>(slot));
    voices_[idx].attachStretch(nullptr, -1);
}

void GlobalVoicePool::ensureStretchLane(int slot, StretchMode mode) noexcept
{
    if (! validSlot(slot))
        return;
    const auto idx = static_cast<std::size_t>(slot);
    const std::uint64_t slotBit = std::uint64_t{1} << static_cast<unsigned>(slot);
    if (mode == StretchMode::MasterTempo)
    {
        if (stretchBank_ != nullptr)
        {
            if (stretchLane_[idx] < 0)
            {
                const int lane = stretchBank_->acquireLane();
                if (lane >= 0)
                {
                    voices_[idx].attachStretch(stretchBank_, lane);
                    stretchLane_[idx] = static_cast<std::int8_t>(lane);
                    masterTempoSlotsMask_ |= slotBit;
                }
                else
                {
                    masterTempoSlotsMask_ &= ~slotBit;
                    voices_[idx].attachStretch(nullptr, -1);
                    stretchLaneFallbacks_.fetch_add(1, std::memory_order_relaxed);
                }
            }
            else
            {
                masterTempoSlotsMask_ |= slotBit;
                voices_[idx].attachStretch(stretchBank_, stretchLane_[idx]);
            }
        }
        else
        {
            masterTempoSlotsMask_ &= ~slotBit;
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
        const mod::ModValue* mv = ((mask >> static_cast<unsigned>(f)) & 1u) != 0
                                      ? &trackEnvMod_[ri][ti][static_cast<std::size_t>(f)]
                                      : nullptr;
        envelopes_.setModulation(slot, mod::ampEnvFieldFromModSlot(f), mv);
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
        row.fill(mod::AmpEnvParams{});
    for (auto& rackMods : trackModCents_)
        for (auto& trkMods : rackMods)
            trkMods.fill(0.0f);
    for (auto& rackEnv : trackEnvMod_)
        for (auto& trkEnv : rackEnv)
            trkEnv.fill(mod::ModValue{});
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
    static const mod::AmpEnvParams kDefault{};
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
    static const VoiceSlotMeta kEmpty{};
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
        ensureStretchLane(i, params.stretch);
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

void GlobalVoicePool::setTrackEnvModulation(int rack, int track, mod::AmpEnvField field,
                                            const mod::ModValue* v) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    const int f = mod::ampEnvModSlot(field);
    if (f < 0 || f >= kEnvModFields)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const auto bit = static_cast<std::uint8_t>(1u << static_cast<unsigned>(f));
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
} // namespace engine::voice
