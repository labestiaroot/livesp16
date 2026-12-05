#include "engine/voice/GlobalVoicePool.h"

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

float GlobalVoicePool::sanitizePeak(float peak) noexcept
{
    return (std::isfinite(peak) && peak > 0.0f) ? peak : 0.0f;
}

void GlobalVoicePool::prepare(double sampleRate, int maxBlock) // rt-ok: message thread setup
{
    maxBlock_ = maxBlock > 0 ? maxBlock : kBlockFrames;
    const bool valid = std::isfinite(sampleRate) && sampleRate > 0.0;
    sampleRate_ = valid ? sampleRate : 0.0;
    const double voiceRate = valid ? sampleRate : base::kEngineRate;
    nextSeq_ = 0;
    softVoiceCap_ = base::kGlobalVoices;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        voices_[idx].prepare(voiceRate, maxBlock_);
        voices_[idx].setSample(nullptr);
        meta_[idx] = {};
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
    for (auto& v : voices_)
        v.prepare(sampleRate_, maxBlock_);
    return true;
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

int GlobalVoicePool::selectStealVictim(int scene, int track, std::uint8_t cg) const noexcept
{
    int releaseVictim = -1;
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

        const bool sameTrack = (m.scene == scene && m.track == track);
        const bool sameChoke = (cg != 0 && m.scene == scene && m.chokeGroup == cg);
        if (sameTrack || sameChoke)
        {
            if (groupVictim < 0 || m.triggerSeq < meta_[static_cast<std::size_t>(groupVictim)].triggerSeq)
                groupVictim = i;
        }

        if (globalVictim < 0)
        {
            globalVictim = i;
        }
        else
        {
            const auto& gBest = meta_[static_cast<std::size_t>(globalVictim)];
            if (m.peakEnv < gBest.peakEnv || (m.peakEnv == gBest.peakEnv && m.triggerSeq < gBest.triggerSeq))
                globalVictim = i;
        }
    }

    if (releaseVictim >= 0)
        return releaseVictim;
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
    voices_[static_cast<std::size_t>(victim)].stop(stealFrame, TrackVoice::kFadeMs);
    return victim;
}

int GlobalVoicePool::allocateSlot(int scene, int track, int chokeGroup, float peakEnv, bool inReleaseTail) noexcept
{
    if (! validScene(scene) || ! validTrack(track) || ! std::isfinite(sampleRate_) || sampleRate_ <= 0.0)
        return -1;
    const std::uint8_t cg = clampChokeGroup(chokeGroup);
    const int slot = acquireSlot(scene, track, cg, 0);
    auto& m = meta_[static_cast<std::size_t>(slot)];
    m.scene = static_cast<std::int8_t>(scene);
    m.track = static_cast<std::int8_t>(track);
    m.chokeGroup = cg;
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
        ! std::isfinite(sampleRate_) || sampleRate_ <= 0.0)
        return -1;
    const std::uint8_t cg = clampChokeGroup(chokeGroup);
    const int slot = acquireSlot(scene, track, cg, frame);
    auto& voice = voices_[static_cast<std::size_t>(slot)];
    voice.setSample(sample);
    voice.start(params, modCents, frame, tailGain);

    auto& m = meta_[static_cast<std::size_t>(slot)];
    m.scene = static_cast<std::int8_t>(scene);
    m.track = static_cast<std::int8_t>(track);
    m.chokeGroup = cg;
    m.triggerSeq = ++nextSeq_;
    m.peakEnv = sanitizePeak(envPeak);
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

void GlobalVoicePool::hardStop() noexcept
{
    const double rate = (std::isfinite(sampleRate_) && sampleRate_ > 0.0) ? sampleRate_ : base::kEngineRate;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        voices_[idx].prepare(rate, maxBlock_);
        voices_[idx].setSample(nullptr);
        meta_[idx] = {};
    }
    rebuildActiveMasks();
}

void GlobalVoicePool::releaseTrack(int scene, int track, int frame) noexcept
{
    if (! validScene(scene) || ! validTrack(track))
        return;
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        if (m.occupied && m.scene == scene && m.track == track)
        {
            voices_[idx].stop(frame, TrackVoice::kFadeMs);
            m.inReleaseTail = true;
        }
    }
}

void GlobalVoicePool::chokeGroup(int scene, int group, int frame) noexcept
{
    if (! validScene(scene) || group <= 0)
        return;
    const std::uint8_t cg = clampChokeGroup(group);
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        auto& m = meta_[idx];
        if (m.occupied && m.scene == scene && m.chokeGroup == cg)
        {
            voices_[idx].stop(frame, TrackVoice::kFadeMs);
            m.inReleaseTail = true;
        }
    }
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

        if (! renderedAny)
        {
            std::memset(dstL, 0, sizeof(float) * kBlockFrames);
            std::memset(dstR, 0, sizeof(float) * kBlockFrames);
            renderedAny = true;
        }

        float peak = 0.0f;
        for (int f = 0; f < kBlockFrames; ++f)
        {
            const float l = sanitizeSample(scratchMainL_[f] + scratchTailL_[f]);
            const float r = sanitizeSample(scratchMainR_[f] + scratchTailR_[f]);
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
        m.inReleaseTail = ! v.mainActive() && v.active();
        if (! v.active() && ! v.deferred())
        {
            m = {};
            occupancyChanged = true;
        }
    }
    if (occupancyChanged)
        rebuildActiveMasks();
    return renderedAny;
}
} // namespace engine::voice
