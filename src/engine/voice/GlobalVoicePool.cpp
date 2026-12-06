#include "engine/voice/GlobalVoicePool.h"

#include "engine/voice/stretch/StretcherBank.h"

#include <cmath>
#include <cstring>

namespace engine::voice
{
namespace
{
float sanitizeSample(float x) noexcept
{
    if (! std::isfinite(x) || (x != 0.0f && x > -base::kDenormalThreshold && x < base::kDenormalThreshold))
        return 0.0f;
    return x;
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
    const auto idx = static_cast<std::size_t>(slot);
    if (stretchLane_[idx] >= 0 && stretchBank_ != nullptr)
        stretchBank_->releaseLane(stretchLane_[idx]);
    stretchLane_[idx] = -1;
    voices_[idx].attachStretch(nullptr, -1);
}

void GlobalVoicePool::ensureStretchLane(int slot, StretchMode mode) noexcept
{
    const auto idx = static_cast<std::size_t>(slot);
    if (mode == StretchMode::MasterTempo && stretchBank_ != nullptr)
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
        return;
    }
    if (stretchLane_[idx] >= 0 && ! voices_[idx].stretching())
        releaseStretchLane(slot);
    else if (stretchLane_[idx] < 0)
        voices_[idx].attachStretch(nullptr, -1);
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
    for (std::uint32_t rm = activeScenesMask_; rm != 0; rm &= rm - 1)
    {
        const int r = __builtin_ctz(rm);
        for (std::uint32_t tm = activeTracksMask_[static_cast<std::size_t>(r)]; tm != 0; tm &= tm - 1)
        {
            const int t = __builtin_ctz(tm);
            const float sampleBpm = stretch.sampleTempo(r, t);
            const bool scratch = scratchMode && (r == focusedRack) && ((scratchTargets & (1u << t)) != 0);
            for (int slot = 0; slot < base::kGlobalVoices; ++slot)
            {
                const auto idx = static_cast<std::size_t>(slot);
                const auto& m = meta_[idx];
                if (! m.occupied || m.scene != r || m.track != t)
                    continue;
                auto& v = voices_[idx];
                v.setTempo(projectBpm, sampleBpm);
                v.grantPrimes(stretch.grantPrimes(v.masterTempoStarts()));
                v.setScratch(scratch, scratchPos, scratchContact, scratchHold, scratchDirect);
            }
        }
    }
}

void GlobalVoicePool::setTempo(double bpm) noexcept
{
    if (! std::isfinite(bpm) || bpm <= 0.0)
        return;
    bpm_ = bpm;
    envelopes_.setTempo(bpm_);
}

void GlobalVoicePool::setEnvParams(int rack, int track, const mod::AmpEnvParams& params, double bpm) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    envParams_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)] = params;
    if (std::isfinite(bpm) && bpm > 0.0)
        bpm_ = bpm;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        const auto& m = meta_[idx];
        if (m.occupied && m.scene == rack && m.track == track && slotUsesEnv_[idx])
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
    int count = 0;
    for (const auto& m : meta_)
    {
        if (m.occupied && m.scene == rack)
            ++count;
    }
    return count;
}

int GlobalVoicePool::selectStealVictim(int scene, int track, std::uint8_t cg) const noexcept
{
    int releaseVictim = -1;
    int gatedVictim = -1;
    int groupVictim = -1;
    int globalVictim = -1;

    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto& m = meta_[static_cast<std::size_t>(i)];
        if (! m.occupied)
        {
            if (activeCount_ < softVoiceCap_)
                return i;
            continue;
        }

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
        for (int i = 0; i < base::kGlobalVoices; ++i)
        {
            if (! meta_[static_cast<std::size_t>(i)].occupied)
                return i;
        }
    }
    const int victim = selectStealVictim(scene, track, cg);
    const auto idx = static_cast<std::size_t>(victim);
    if (meta_[idx].occupied)
        voices_[idx].stop(clampFrame(stealFrame), TrackVoice::kFadeMs);
    return victim;
}

void GlobalVoicePool::freeSlot(int slot) noexcept
{
    const auto idx = static_cast<std::size_t>(slot);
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

int GlobalVoicePool::allocateSlot(int scene, int track, int chokeGroup, float peakEnv, bool inReleaseTail) noexcept
{
    if (! validScene(scene) || ! validTrack(track) || ! std::isfinite(sampleRate_) || sampleRate_ <= 0.0 ||
        isRackGated(scene))
        return -1;
    const std::uint8_t cg = clampChokeGroup(chokeGroup);
    const int slot = acquireSlot(scene, track, cg, 0);
    const auto idx = static_cast<std::size_t>(slot);
    releaseStretchLane(slot);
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
    const float safeTail = std::isfinite(tailGain) ? tailGain : 0.0f;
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
            for (int i = 0; i < base::kGlobalVoices; ++i)
            {
                const auto idx = static_cast<std::size_t>(i);
                const auto& m = meta_[idx];
                if (! m.occupied || m.scene != rack || m.track != track)
                    continue;
                voices_[idx].update(params);
                if (slotUsesEnv_[idx])
                {
                    notes::NoteEvent envEv = ev;
                    envEv.track = static_cast<std::uint8_t>(i);
                    envEv.frame = static_cast<std::uint8_t>(frame);
                    envelopes_.trigger(envEv, ev.kind == notes::NoteKind::Half ? gate : false);
                }
            }
            return -1;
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
    const int slot = acquireSlot(rack, track, cg, frame);
    const auto idx = static_cast<std::size_t>(slot);
    const float tailGain = slotUsesEnv_[idx] ? envelopes_.currentGain(slot) : 1.0f;

    envelopes_.reset(slot);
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
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        releaseStretchLane(i);
        voices_[idx].prepare(rate, maxBlock_);
        voices_[idx].setSample(nullptr);
        envelopes_.reset(i);
        slotUsesEnv_[idx] = false;
        meta_[idx] = {};
    }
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
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        if (! meta_[idx].occupied)
            continue;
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
    bool changed = false;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        if (! m.occupied || m.scene != scene || m.track != track)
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
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::releaseRack(int rack, int frame) noexcept
{
    if (! validScene(rack))
        return;
    const int f = clampFrame(frame);
    bool changed = false;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        if (! m.occupied || m.scene != rack)
            continue;
        voices_[idx].stop(f, TrackVoice::kFadeMs);
        freeSlot(i);
        changed = true;
    }
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::noteOff(int rack, int track, std::int32_t noteId, int frame) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    const int f = clampFrame(frame);
    bool changed = false;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        if (! m.occupied || m.scene != rack || m.track != track)
            continue;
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
    bool changed = false;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        if (! m.occupied || m.scene != scene || m.chokeGroup != cg)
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
    if (changed)
        rebuildActiveMasks();
}

void GlobalVoicePool::clearTrackSample(int rack, int track) noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return;
    bool changed = false;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        const auto& m = meta_[idx];
        if (! m.occupied || m.scene != rack || m.track != track)
            continue;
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
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        const auto& m = meta_[idx];
        if (m.occupied && m.scene == rack && m.track == track)
            voices_[idx].update(params);
    }
}

void GlobalVoicePool::setTrackModCents(int rack, int track, int source, float cents) noexcept
{
    if (! validScene(rack) || ! validTrack(track) || source < 0 || source >= kModSources)
        return;
    const float safeCents = std::isfinite(cents) ? cents : 0.0f;
    trackModCents_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)][static_cast<std::size_t>(source)] =
        safeCents;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        const auto& m = meta_[idx];
        if (m.occupied && m.scene == rack && m.track == track)
            voices_[idx].setModCents(source, safeCents);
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
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        const auto& m = meta_[idx];
        if (m.occupied && m.scene == rack && m.track == track && slotUsesEnv_[idx])
            envelopes_.setModulation(i, field, v);
    }
}

int GlobalVoicePool::latestSlotFor(int rack, int track) const noexcept
{
    if (! validScene(rack) || ! validTrack(track))
        return -1;
    int bestSlot = -1;
    std::uint64_t bestSeq = 0;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto& m = meta_[static_cast<std::size_t>(i)];
        if (m.occupied && m.scene == rack && m.track == track && (bestSlot < 0 || m.triggerSeq > bestSeq))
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

void GlobalVoicePool::rebuildActiveMasks() noexcept
{
    int count = 0;
    std::uint16_t scenes = 0;
    activeTracksMask_.fill(0);
    for (const auto& m : meta_)
    {
        if (! m.occupied)
            continue;
        ++count;
        if (validScene(m.scene))
        {
            const auto si = static_cast<std::size_t>(m.scene);
            scenes = static_cast<std::uint16_t>(scenes | (1u << m.scene));
            if (validTrack(m.track))
                activeTracksMask_[si] = static_cast<std::uint16_t>(activeTracksMask_[si] | (1u << m.track));
        }
    }
    activeCount_ = count;
    activeScenesMask_ = scenes;
}

bool GlobalVoicePool::renderTrack(int scene, int track, float* dstL, float* dstR) noexcept
{
    if (! validScene(scene) || ! validTrack(track) || dstL == nullptr || dstR == nullptr)
        return false;

    bool renderedAny = false;
    bool occupancyChanged = false;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        if (! m.occupied || m.scene != scene || m.track != track)
            continue;

        auto& v = voices_[idx];
        std::memset(scratchTailL_, 0, sizeof(scratchTailL_));
        std::memset(scratchTailR_, 0, sizeof(scratchTailR_));
        v.render(scratchMainL_, scratchMainR_, scratchTailL_, scratchTailR_);
        if (slotUsesEnv_[idx])
            envelopes_.process(i, scratchMainL_, scratchMainR_);

        if (! renderedAny)
        {
            std::memset(dstL, 0, sizeof(float) * kBlockFrames);
            std::memset(dstR, 0, sizeof(float) * kBlockFrames);
            renderedAny = true;
        }

        float peak = 0.0f;
        float tailPeak = 0.0f;
        for (int f = 0; f < kBlockFrames; ++f)
        {
            const float tl = sanitizeSample(scratchTailL_[f]);
            const float tr = sanitizeSample(scratchTailR_[f]);
            const float atl = tl < 0.0f ? -tl : tl;
            const float atr = tr < 0.0f ? -tr : tr;
            if (atl > tailPeak)
                tailPeak = atl;
            if (atr > tailPeak)
                tailPeak = atr;

            const float l = sanitizeSample(scratchMainL_[f] + tl);
            const float r = sanitizeSample(scratchMainR_[f] + tr);
            dstL[f] += l;
            dstR[f] += r;
            const float al = l < 0.0f ? -l : l;
            const float ar = r < 0.0f ? -r : r;
            if (al > peak)
                peak = al;
            if (ar > peak)
                peak = ar;
        }

        m.peakEnv = peak;
        const bool envDone = slotUsesEnv_[idx] && envelopes_.finished(i);
        if (! v.deferred() && ((! v.active()) || (envDone && tailPeak == 0.0f)))
        {
            freeSlot(i);
            occupancyChanged = true;
        }
        else if (! v.deferred() && envDone)
        {
            if (v.mainActive())
                v.stop(0, 0.1f);
            m.inReleaseTail = true;
        }
        else
        {
            if (stretchLane_[idx] >= 0 && ! v.stretching() && ! v.deferred() && v.masterTempoStarts() == 0)
                releaseStretchLane(i);
            const auto st = envelopes_.stage(i);
            const bool envReleasing =
                slotUsesEnv_[idx] &&
                (st == mod::AmpEnvStage::Release || st == mod::AmpEnvStage::Kill || st == mod::AmpEnvStage::BypassOut);
            m.inReleaseTail = m.inReleaseTail || (! v.mainActive() && v.active()) || envReleasing;
        }
    }
    if (occupancyChanged)
        rebuildActiveMasks();
    return renderedAny;
}
} // namespace engine::voice
