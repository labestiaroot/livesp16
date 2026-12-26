#include "engine/sources/SourceBank.h"

#include "dsp/BlockOps.h"
#include "engine/voice/GlobalVoicePool.h"

#include <algorithm>
#include <bit>

namespace engine::sources
{
SourceBank::SourceBank() noexcept
{
    for (auto& row : heldSlice_)
        row.fill(-1);
    for (auto& row : liveSlice_)
        row.fill(-1);
}

SourceBank::~SourceBank() = default;

void SourceBank::prepare(double sampleRate, int maxBlock)
{
    envelopes_.prepare(sampleRate);
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& s = sample_[idx(t)];
        s.attach(&envelopes_, t);
        s.prepare(sampleRate, maxBlock);
    }
    for (int r = 0; r < base::kScenes; ++r)
    {
        const auto ri = rackIdx(r);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto ti = idx(t);
            thru_[ri][ti].setActive(types_[ri][ti] == notes::TrackType::Thru);
            thru_[ri][ti].prepare(sampleRate);
            playbackLocks_[ri][ti].reset();
            heldSlice_[ri][ti] = -1;
            liveSlice_[ri][ti] = -1;
            basePitch_[ri][ti] = 0.0f;
        }
    }
    glidingTracksMask_.fill(0);
    glidingRacksMask_ = 0;
    rebuildMasks();
}

void SourceBank::setFocusedRack(int rack) noexcept
{
    if (! validRack(rack))
        return;
    markMultiRack();
    focusedRack_ = rack;
    envelopes_.setFocusedRack(rack);
}

void SourceBank::setSample(int rack, int track, const voice::SampleBuffer* buffer) noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return;
    markMultiRack();
    samples_[rackIdx(rack)][idx(track)] = buffer;
    if (rack == focusedRack_)
        sample_[idx(track)].setSample(buffer);
    if (buffer == nullptr && voicePool_ != nullptr)
        voicePool_->clearTrackSample(rack, track);
}

void SourceBank::setPlayback(int rack, int track, const voice::PlaybackParams& params) noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return;
    markMultiRack();
    const auto ri = rackIdx(rack);
    const auto ti = idx(track);
    playback_[ri][ti] = params;
    if (rack == focusedRack_)
        sample_[ti].setPlayback(params);
    playbackLocks_[ri][ti].clearGlides();
    glidingTracksMask_[ri] = static_cast<std::uint16_t>(glidingTracksMask_[ri] & ~(1u << ti));
    if (glidingTracksMask_[ri] == 0)
        glidingRacksMask_ = static_cast<std::uint16_t>(glidingRacksMask_ & ~(1u << ri));
    voice::PlaybackParams resolved = playbackLocks_[ri][ti].applyHeld(params);
    basePitch_[ri][ti] = resolved.pitchCents;
    if (voicePool_ != nullptr)
    {
        const int activeSlice = voicePool_->playingSlice(rack, track);
        if (activeSlice >= 0)
        {
            const voice::SampleBuffer* buf = samples_[ri][ti] != nullptr
                                                 ? samples_[ri][ti]
                                                 : (rack == focusedRack_ ? sample_[ti].voice().sample() : nullptr);
            const voice::SliceMap* sliceMap =
                (sliceMaps_[ri][ti] != nullptr || rack != focusedRack_) ? sliceMaps_[ri][ti] : sample_[ti].sliceMap();
            SampleInstrument::applySliceToParams(sliceMap, buf != nullptr ? buf->frames : 0, resolved, activeSlice);
        }
        voicePool_->updateTrackPlayback(rack, track, resolved);
    }
}

void SourceBank::setSliceMap(int rack, int track, const voice::SliceMap* map) noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return;
    markMultiRack();
    sliceMaps_[rackIdx(rack)][idx(track)] = map;
    if (rack == focusedRack_)
        sample_[idx(track)].setSliceMap(map);
}

void SourceBank::setChokeGroup(int rack, int track, int group) noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return;
    markMultiRack();
    const int clamped = group < 0 ? 0 : (group > 255 ? 255 : group);
    chokeGroups_[rackIdx(rack)][idx(track)] = static_cast<std::uint8_t>(clamped);
}

void SourceBank::updateTrackMasks(int rack, int track) noexcept
{
    const auto ri = rackIdx(rack);
    const auto ti = idx(track);
    const auto bit = static_cast<std::uint16_t>(1u << ti);

    if (types_[ri][ti] == notes::TrackType::Thru)
        thruTracksMask_[ri] = static_cast<std::uint16_t>(thruTracksMask_[ri] | bit);
    else
        thruTracksMask_[ri] = static_cast<std::uint16_t>(thruTracksMask_[ri] & ~bit);

    const bool pluginPresent = instruments_[ri][ti] != nullptr || fadingInstruments(rack, track) > 0;
    if (pluginPresent)
        pluginTracksMask_[ri] = static_cast<std::uint16_t>(pluginTracksMask_[ri] | bit);
    else
        pluginTracksMask_[ri] = static_cast<std::uint16_t>(pluginTracksMask_[ri] & ~bit);

    const auto rackBit = static_cast<std::uint16_t>(1u << ri);
    if (thruTracksMask_[ri] != 0)
        thruRacksMask_ = static_cast<std::uint16_t>(thruRacksMask_ | rackBit);
    else
        thruRacksMask_ = static_cast<std::uint16_t>(thruRacksMask_ & ~rackBit);

    if (pluginTracksMask_[ri] != 0)
        pluginRacksMask_ = static_cast<std::uint16_t>(pluginRacksMask_ | rackBit);
    else
        pluginRacksMask_ = static_cast<std::uint16_t>(pluginRacksMask_ & ~rackBit);
}

void SourceBank::rebuildMasks() noexcept
{
    thruRacksMask_ = 0;
    pluginRacksMask_ = 0;
    for (int r = 0; r < base::kScenes; ++r)
    {
        const auto ri = rackIdx(r);
        std::uint16_t tm = 0;
        std::uint16_t pm = 0;
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto ti = idx(t);
            const auto bit = static_cast<std::uint16_t>(1u << ti);
            if (types_[ri][ti] == notes::TrackType::Thru)
                tm = static_cast<std::uint16_t>(tm | bit);
            if (instruments_[ri][ti] != nullptr || fadingInstruments(r, t) > 0)
                pm = static_cast<std::uint16_t>(pm | bit);
        }
        thruTracksMask_[ri] = tm;
        pluginTracksMask_[ri] = pm;
        fadeClearedTracks_[ri].store(0u, std::memory_order_relaxed);
        if (tm != 0)
            thruRacksMask_ = static_cast<std::uint16_t>(thruRacksMask_ | (1u << ri));
        if (pm != 0)
            pluginRacksMask_ = static_cast<std::uint16_t>(pluginRacksMask_ | (1u << ri));
    }
}

void SourceBank::reconcileFadeMasks() noexcept
{
    for (int r = 0; r < base::kScenes; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        // Fast path: relaxed load emits a plain load on ARMv7 with zero exclusive ops or barriers when no fade ended.
        // ForkJoin::run() already provides release/acquire sync; exchange uses acquire to also pair directly with
        // renderImpl()'s release fetch_or under ARMv7 weak memory ordering.
        if (fadeClearedTracks_[ri].load(std::memory_order_relaxed) == 0u)
            continue;
        std::uint16_t cleared = fadeClearedTracks_[ri].exchange(0u, std::memory_order_acquire);
        while (cleared != 0u)
        {
            const int t = std::countr_zero(cleared);
            cleared = static_cast<std::uint16_t>(cleared & static_cast<std::uint16_t>(cleared - 1u));
            if (t >= base::kTracks)
                break;
            const auto ti = static_cast<std::size_t>(t);
            const auto bit = static_cast<std::uint16_t>(1u << ti);
            const bool pluginPresent = instruments_[ri][ti] != nullptr || fadingInstruments(r, t) > 0;
            if (pluginPresent)
                pluginTracksMask_[ri] = static_cast<std::uint16_t>(pluginTracksMask_[ri] | bit);
            else
                pluginTracksMask_[ri] = static_cast<std::uint16_t>(pluginTracksMask_[ri] & ~bit);
        }
        const auto rackBit = static_cast<std::uint16_t>(1u << ri);
        if (pluginTracksMask_[ri] != 0u)
            pluginRacksMask_ = static_cast<std::uint16_t>(pluginRacksMask_ | rackBit);
        else
            pluginRacksMask_ = static_cast<std::uint16_t>(pluginRacksMask_ & ~rackBit);
    }
}

void SourceBank::pushToVoicePool(int rack, int track, const notes::NoteEvent& e) noexcept
{
    const auto ri = rackIdx(rack);
    const auto ti = idx(track);
    const voice::SampleBuffer* buf = samples_[ri][ti] != nullptr
                                         ? samples_[ri][ti]
                                         : (rack == focusedRack_ ? sample_[ti].voice().sample() : nullptr);
    const voice::PlaybackParams& baseParams =
        (samples_[ri][ti] == nullptr && rack == focusedRack_) ? sample_[ti].playback() : playback_[ri][ti];
    const voice::SliceMap* sliceMap =
        (sliceMaps_[ri][ti] != nullptr || rack != focusedRack_) ? sliceMaps_[ri][ti] : sample_[ti].sliceMap();

    const std::uint64_t mask = e.locks != nullptr ? e.locks->mask : 0;
    const float* values = e.locks != nullptr ? e.locks->values : nullptr;
    const std::uint8_t* change = e.locks != nullptr ? e.locks->change : nullptr;
    voice::PlaybackParams resolved = playbackLocks_[ri][ti].resolve(baseParams, mask, values, change);
    const bool gliding = playbackLocks_[ri][ti].hasActiveGlide();
    if (gliding)
    {
        playbackLocks_[ri][ti].advanceGlide(resolved, 0);
        glidingTracksMask_[ri] = static_cast<std::uint16_t>(glidingTracksMask_[ri] | (1u << ti));
        glidingRacksMask_ = static_cast<std::uint16_t>(glidingRacksMask_ | (1u << ri));
    }
    else
    {
        glidingTracksMask_[ri] = static_cast<std::uint16_t>(glidingTracksMask_[ri] & ~(1u << ti));
        if (glidingTracksMask_[ri] == 0)
            glidingRacksMask_ = static_cast<std::uint16_t>(glidingRacksMask_ & ~(1u << ri));
    }

    int resolvedSlice = -1;
    if (e.kind == notes::NoteKind::On)
    {
        basePitch_[ri][ti] = resolved.pitchCents;
        constexpr std::uint64_t sliceBit = std::uint64_t{1} << voice::kLockSlotSlice;
        int slice = heldSlice_[ri][ti];
        if (values != nullptr && (mask & sliceBit) != 0)
        {
            const float v = values[voice::kLockSlotSlice];
            slice = v < 0.0f ? -1 : static_cast<int>(v + 0.5f);
            const bool hold = change != nullptr && change[voice::kLockSlotSlice] != 0;
            heldSlice_[ri][ti] = static_cast<std::int8_t>(hold ? slice : -1);
        }
        if (e.source == notes::NoteSource::Pad)
            liveSlice_[ri][ti] = static_cast<std::int8_t>((mask & sliceBit) != 0 ? slice : -1);
        else if (e.source == notes::NoteSource::Repeat && (mask & sliceBit) == 0)
            slice = liveSlice_[ri][ti];

        if (! SampleInstrument::applySliceToParams(sliceMap, buf != nullptr ? buf->frames : 0, resolved, slice))
            return;
        resolvedSlice = slice;
    }
    else if ((e.kind == notes::NoteKind::Half || e.kind == notes::NoteKind::LockOnly) && (mask != 0 || gliding))
    {
        basePitch_[ri][ti] = resolved.pitchCents;
        const int activeSlice = voicePool_->playingSlice(rack, track);
        if (activeSlice >= 0)
            SampleInstrument::applySliceToParams(sliceMap, buf != nullptr ? buf->frames : 0, resolved, activeSlice);
    }

    const float modCents = static_cast<float>(e.semitones) * voice::kPitchCentsPerUnit;
    const mod::AmpEnvParams& env = voicePool_->envParams(rack, track);
    const int slot = voicePool_->trigger(e, chokeGroups_[ri][ti], buf, resolved, env, modCents, e.gate);
    if (e.kind == notes::NoteKind::On && slot >= 0)
        voicePool_->setSlotSlice(slot, resolvedSlice);
}

void SourceBank::push(const notes::NoteEvent& e) noexcept
{
    const int r = static_cast<int>(e.rack);
    const int t = static_cast<int>(e.track);
    if (! validRack(r) || ! validTrack(t))
        return;
    const auto ri = rackIdx(r);
    const auto ti = idx(t);
    switch (types_[ri][ti])
    {
    case notes::TrackType::Sample:
        if (voicePool_ != nullptr)
            pushToVoicePool(r, t, e);
        else if (r == focusedRack_)
            sample_[ti].push(e);
        return;
    case notes::TrackType::Thru:
        return; // no notes: the input plays
    case notes::TrackType::Midi:
    case notes::TrackType::As1:
    case notes::TrackType::Plugin:
        if (auto* inst = instruments_[ri][ti]; inst != nullptr)
        {
            inst->push(e);
            return;
        }
        if (auto* sink = noteSinks_[ri][ti]; sink != nullptr)
        {
            sink->push(e);
            return;
        }
        if (! isMultiRack() && r != focusedRack_)
        {
            const auto fi = rackIdx(focusedRack_);
            if (auto* inst = instruments_[fi][ti]; inst != nullptr)
            {
                inst->push(e);
                return;
            }
            if (auto* sink = noteSinks_[fi][ti]; sink != nullptr)
                sink->push(e);
        }
        return;
    }
}

void SourceBank::setType(int track, notes::TrackType type) noexcept
{
    setRackType(focusedRack_, track, type);
}

void SourceBank::setInput(int track, int inputCode) noexcept
{
    setRackInput(focusedRack_, track, inputCode);
}

void SourceBank::setRackType(int rack, int track, notes::TrackType type) noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return;
    const auto ri = rackIdx(rack);
    const auto ti = idx(track);
    auto& current = types_[ri][ti];
    if (type != current)
    {
        if (current == notes::TrackType::Sample)
        {
            if (voicePool_ != nullptr)
                voicePool_->releaseTrack(rack, track, 0);
            if (rack == focusedRack_)
                sample_[ti].stop();
        }
        else if (current == notes::TrackType::Plugin && instruments_[ri][ti] != nullptr)
            instruments_[ri][ti]->allNotesOff(0); // its release tail still renders (render: sounding)
        else if (notes::isNoteTrack(current))
            if (auto* sink = noteSinks_[ri][ti]; sink != nullptr)
                sink->allNotesOff(0);
        current = type;
        thru_[ri][ti].setActive(type == notes::TrackType::Thru);
        updateTrackMasks(rack, track);
    }
    if (! isMultiRack() && rack != focusedRack_)
        setRackType(focusedRack_, track, type);
}

void SourceBank::setRackInput(int rack, int track, int inputCode) noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return;
    thru_[rackIdx(rack)][idx(track)].setInput(inputCode);
    if (! isMultiRack() && rack != focusedRack_)
        thru_[rackIdx(focusedRack_)][idx(track)].setInput(inputCode);
}

void SourceBank::setInstrumentImpl(int rack, int track, InstrumentSource* inst, bool fade) noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return;
    const auto ri = rackIdx(rack);
    const auto ti = idx(track);
    auto& cur = instruments_[ri][ti];
    if (cur == inst)
        return;
    forget(inst); // an instrument coming back while it fades takes over from where it is
    if (cur != nullptr && fade)
    {
        cur->allNotesOff(0);
        auto& f = fading_[ri][ti];
        auto& pk = fadingPeak_[ri][ti];
        int victim = -1;
        for (int i = kFading - 1; i >= 0; --i)
        {
            if (f[static_cast<std::size_t>(i)] == nullptr || ! f[static_cast<std::size_t>(i)]->sounding())
            {
                victim = i;
                break;
            }
        }
        if (victim < 0)
        {
            // All kFading slots occupied and sounding: evict the quietest fading tail (tie-break oldest).
            victim = kFading - 1;
            float lowest = pk[static_cast<std::size_t>(victim)];
            for (int i = kFading - 2; i >= 0; --i)
            {
                const float p = pk[static_cast<std::size_t>(i)];
                if (p < lowest)
                {
                    lowest = p;
                    victim = i;
                }
            }
            if (auto* dropped = f[static_cast<std::size_t>(victim)]; dropped != nullptr && ctx_ != nullptr)
                dropped->drop(*ctx_); // it is never rendered again: let go now, not at teardown
            ++fadeForcedDrops_;
        }
        for (int i = victim; i > 0; --i)
        {
            f[static_cast<std::size_t>(i)] = f[static_cast<std::size_t>(i - 1)];
            pk[static_cast<std::size_t>(i)] = pk[static_cast<std::size_t>(i - 1)];
        }
        f[0] = cur;
        pk[0] = 1.0f;
    }
    cur = inst;
    updateTrackMasks(rack, track);
}

void SourceBank::forget(const InstrumentSource* inst) noexcept
{
    if (inst == nullptr)
        return;
    for (int r = 0; r < base::kScenes; ++r)
    {
        const auto ri = rackIdx(r);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto ti = idx(t);
            bool cleared = false;
            for (int i = 0; i < kFading; ++i)
            {
                auto& p = fading_[ri][ti][static_cast<std::size_t>(i)];
                if (p == inst)
                {
                    p = nullptr;
                    fadingPeak_[ri][ti][static_cast<std::size_t>(i)] = 0.0f;
                    cleared = true;
                }
            }
            if (cleared)
                updateTrackMasks(r, t);
        }
    }
}

int SourceBank::fadingInstruments(int rack, int track) const noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return 0;
    int n = 0;
    for (const auto* p : fading_[rackIdx(rack)][idx(track)])
        n += p != nullptr ? 1 : 0;
    return n;
}

void SourceBank::stopPlayback(bool hardStop) noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto ti = idx(t);
        sample_[ti].stopPlayback(false);
        sample_[ti].allNotesOff(0);
        sample_[ti].resetLocks();
    }
    for (int r = 0; r < base::kScenes; ++r)
    {
        const auto ri = rackIdx(r);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto ti = idx(t);
            playbackLocks_[ri][ti].reset();
            heldSlice_[ri][ti] = -1;
            if (auto* inst = instruments_[ri][ti]; inst != nullptr)
                inst->allNotesOff(0);
            if (hardStop)
                fading_[ri][ti].fill(nullptr);
            if (auto* sink = noteSinks_[ri][ti]; sink != nullptr)
                sink->allNotesOff(0);
        }
    }
    glidingTracksMask_.fill(0);
    glidingRacksMask_ = 0;
    if (hardStop)
        rebuildMasks();
    if (voicePool_ != nullptr)
        voicePool_->stopPlayback(! hardStop);
}

void SourceBank::resetPlaybackLocksForRack(int rack) noexcept
{
    if (! validRack(rack))
        return;
    const auto ri = rackIdx(rack);
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto ti = idx(t);
        playbackLocks_[ri][ti].reset();
        heldSlice_[ri][ti] = -1;
        if (rack == focusedRack_)
            sample_[ti].resetLocks();
    }
    glidingTracksMask_[ri] = 0;
    glidingRacksMask_ = static_cast<std::uint16_t>(glidingRacksMask_ & ~(1u << ri));
}

void SourceBank::advancePlaybackGlides(int frames) noexcept
{
    if (glidingRacksMask_ == 0 || frames <= 0)
        return;
    std::uint16_t rm = glidingRacksMask_;
    while (rm != 0u)
    {
        const int r = std::countr_zero(rm);
        rm = static_cast<std::uint16_t>(rm & static_cast<std::uint16_t>(rm - 1u));
        if (r >= base::kScenes)
            break;
        const auto ri = static_cast<std::size_t>(r);
        std::uint16_t tm = glidingTracksMask_[ri];
        while (tm != 0u)
        {
            const int t = std::countr_zero(tm);
            tm = static_cast<std::uint16_t>(tm & static_cast<std::uint16_t>(tm - 1u));
            if (t >= base::kTracks)
                break;
            const auto ti = static_cast<std::size_t>(t);
            const voice::PlaybackParams& baseParams =
                (samples_[ri][ti] == nullptr && r == focusedRack_) ? sample_[ti].playback() : playback_[ri][ti];
            voice::PlaybackParams cur = playbackLocks_[ri][ti].applyHeld(baseParams);
            playbackLocks_[ri][ti].advanceGlide(cur, frames);
            basePitch_[ri][ti] = cur.pitchCents;
            if (voicePool_ != nullptr)
            {
                const int activeSlice = voicePool_->playingSlice(r, t);
                if (activeSlice >= 0)
                {
                    const voice::SampleBuffer* buf = samples_[ri][ti] != nullptr
                                                         ? samples_[ri][ti]
                                                         : (r == focusedRack_ ? sample_[ti].voice().sample() : nullptr);
                    const voice::SliceMap* sliceMap = (sliceMaps_[ri][ti] != nullptr || r != focusedRack_)
                                                          ? sliceMaps_[ri][ti]
                                                          : sample_[ti].sliceMap();
                    SampleInstrument::applySliceToParams(sliceMap, buf != nullptr ? buf->frames : 0, cur, activeSlice);
                }
                voicePool_->updateTrackPlayback(r, t, cur);
            }
            if (! playbackLocks_[ri][ti].hasActiveGlide())
                glidingTracksMask_[ri] = static_cast<std::uint16_t>(glidingTracksMask_[ri] & ~(1u << ti));
        }
        if (glidingTracksMask_[ri] == 0)
            glidingRacksMask_ = static_cast<std::uint16_t>(glidingRacksMask_ & ~(1u << ri));
    }
}

float SourceBank::playPosition(int rack, int track) const noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return -1.0f;
    if (voicePool_ != nullptr)
        return voicePool_->playPosition(rack, track);
    return (rack == focusedRack_) ? sample_[idx(track)].playPosition() : -1.0f;
}

void SourceBank::fillPlayPositions(int rack, float* out16) const noexcept
{
    if (out16 == nullptr)
        return;
    if (voicePool_ != nullptr)
    {
        voicePool_->fillPlayPositions(rack, out16);
        return;
    }
    std::fill_n(out16, base::kTracks, -1.0f);
    if (validRack(rack) && rack == focusedRack_)
    {
        for (int t = 0; t < base::kTracks; ++t)
            out16[t] = sample_[idx(t)].playPosition();
    }
}

std::int64_t SourceBank::position(int rack, int track) const noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return -1;
    if (voicePool_ != nullptr)
        return voicePool_->position(rack, track);
    return (rack == focusedRack_) ? sample_[idx(track)].voice().position() : -1;
}

bool SourceBank::stretching(int rack, int track) const noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return false;
    if (voicePool_ != nullptr)
        return voicePool_->stretching(rack, track);
    return (rack == focusedRack_) ? sample_[idx(track)].voice().stretching() : false;
}

int SourceBank::playingSlice(int rack, int track) const noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return -1;
    if (voicePool_ != nullptr)
        return voicePool_->playingSlice(rack, track);
    return (rack == focusedRack_) ? sample_[idx(track)].playingSlice() : -1;
}

float SourceBank::basePitchCents(int rack, int track) const noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return 0.0f;
    if (voicePool_ != nullptr)
        return basePitch_[rackIdx(rack)][idx(track)];
    return (rack == focusedRack_) ? sample_[idx(track)].basePitchCents() : basePitch_[rackIdx(rack)][idx(track)];
}

void SourceBank::setTrackModCents(int rack, int track, int modSource, float cents) noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return;
    if (voicePool_ != nullptr)
        voicePool_->setTrackModCents(rack, track, modSource, cents);
    if (voicePool_ == nullptr || rack == focusedRack_)
        sample_[idx(track)].voice().setModCents(modSource, cents);
}

void SourceBank::setTrackEnvModulation(int rack, int track, mod::AmpEnvField field, const mod::ModValue* v) noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return;
    if (voicePool_ != nullptr)
        voicePool_->setTrackEnvModulation(rack, track, field, v);
    if (voicePool_ == nullptr || rack == focusedRack_)
        envelopes_.setModulation(track, field, v);
}

bool SourceBank::sounding(int rack, int track) const noexcept
{
    if (! validRack(rack) || ! validTrack(track))
        return false;
    const auto ri = rackIdx(rack);
    const auto ti = idx(track);
    if (rack == focusedRack_ && sample_[ti].sounding())
        return true;
    if (voicePool_ != nullptr && ((voicePool_->activeTracksMask(rack) >> ti) & 1u) != 0)
        return true;
    if (thru_[ri][ti].sounding())
        return true;
    if (instruments_[ri][ti] != nullptr && instruments_[ri][ti]->sounding())
        return true;
    return fadingInstruments(rack, track) > 0;
}

namespace
{
// Renders `inst` and writes (wrote = false) or adds its block into l/r. True = something was written.
bool renderInstrument(InstrumentSource& inst, const BlockContext& ctx, float* l, float* r, bool wrote,
                      float* outPeak = nullptr) noexcept
{
    if (! wrote)
    {
        if (! inst.render(ctx, l, r))
        {
            if (outPeak != nullptr)
                *outPeak = 0.0f;
            return false;
        }
        if (outPeak != nullptr)
            *outPeak = std::max(dsp::peakAbs(l, kBlockFrames), dsp::peakAbs(r, kBlockFrames));
        return true;
    }
    alignas(16) float il[kBlockFrames];
    alignas(16) float ir[kBlockFrames];
    if (! inst.render(ctx, il, ir))
    {
        if (outPeak != nullptr)
            *outPeak = 0.0f;
        return false;
    }
    if (outPeak != nullptr)
        *outPeak = std::max(dsp::peakAbs(il, kBlockFrames), dsp::peakAbs(ir, kBlockFrames));
    for (int i = 0; i < kBlockFrames; ++i)
    {
        l[i] += il[i];
        r[i] += ir[i];
    }
    return true;
}
} // namespace

bool SourceBank::renderImpl(int rack, int track, const float* const* in, int numIn, float* l, float* r) noexcept
{
    if (! validRack(rack) || ! validTrack(track) || l == nullptr || r == nullptr)
        return false;
    const auto ri = rackIdx(rack);
    const auto ti = idx(track);
    bool wrote =
        (rack == focusedRack_) ? sample_[ti].render(l, r) : false; // SAMPLE note keeps fading after type change
    if (thru_[ri][ti].render(in, numIn, l, r, wrote))
        wrote = true;
    static const BlockContext kIdle{};
    const BlockContext& ctx = ctx_ != nullptr ? *ctx_ : kIdle;
    if (auto* inst = instruments_[ri][ti];
        inst != nullptr && (types_[ri][ti] == notes::TrackType::Plugin || inst->sounding()))
        wrote = renderInstrument(*inst, ctx, l, r, wrote) || wrote;
    bool fadeCleared = false;
    for (int i = 0; i < kFading; ++i)
    {
        auto& f = fading_[ri][ti][static_cast<std::size_t>(i)];
        if (f == nullptr)
            continue;
        float peak = 0.0f;
        wrote = renderInstrument(*f, ctx, l, r, wrote, &peak) || wrote;
        fadingPeak_[ri][ti][static_cast<std::size_t>(i)] = peak;
        if (! f->sounding())
        {
            f = nullptr;
            fadingPeak_[ri][ti][static_cast<std::size_t>(i)] = 0.0f;
            fadeCleared = true;
        }
    }
    if (fadeCleared)
        fadeClearedTracks_[ri].fetch_or(static_cast<std::uint16_t>(1u << ti), std::memory_order_release);
    return wrote;
}
} // namespace engine::sources
