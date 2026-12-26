// The 16 x 16 Racks x Tracks audio sources and the note sinks the NoteRouter drives (ADR-TWL-05 §4.2):
// per (rack, track) a ThruSource, track type, note sink, and plugin instrument (plus 2 fading instruments),
// delegating Sample tracks to GlobalVoicePool(48) when connected (or the 16-track SampleInstrument fallback
// on focusedRack_ during Wave 2B-1).
#pragma once

#include "base/Limits.h"
#include "engine/Block.h"
#include "engine/BlockContext.h"
#include "engine/mod/AmpEnvelopeBank.h"
#include "engine/notes/NoteRouter.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SampleInstrument.h"
#include "engine/sources/ThruSource.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace engine::voice
{
class GlobalVoicePool;
}

namespace engine::sources
{
class SourceBank final : public notes::TrackSinks
{
public:
    SourceBank() noexcept;
    ~SourceBank() override;
    SourceBank(const SourceBank&) = delete;
    SourceBank& operator=(const SourceBank&) = delete;

    // ---- message thread ----
    void prepare(double sampleRate, int maxBlock);
    void setContext(const BlockContext* ctx) noexcept { ctx_ = ctx; } // the engine's block context (render reads it)
    void setFocusedRack(int rack) noexcept;
    int focusedRack() const noexcept { return focusedRack_; }
    void setVoicePool(voice::GlobalVoicePool* pool) noexcept
    {
        voicePool_ = pool;
        if (pool != nullptr)
            markMultiRack();
    }
    voice::GlobalVoicePool* voicePool() const noexcept { return voicePool_; }

    // ---- audio thread ----
    void push(const notes::NoteEvent&) noexcept override;
    void setType(int track, notes::TrackType) noexcept override;
    void setInput(int track, int inputCode) noexcept override;
    void setRackType(int rack, int track, notes::TrackType) noexcept override;
    void setRackInput(int rack, int track, int inputCode) noexcept override;
    using notes::TrackSinks::setInput;
    using notes::TrackSinks::setType;

    void setNoteSink(int track, notes::NoteSink* sink) noexcept { setNoteSinkImpl(focusedRack_, track, sink); }
    void setNoteSink(int rack, int track, notes::NoteSink* sink) noexcept
    {
        markMultiRack();
        setNoteSinkImpl(rack, track, sink);
    }

    // Per-(rack, track) sample state for GlobalVoicePool delegation.
    void setSample(int rack, int track, const voice::SampleBuffer* buffer) noexcept;
    void setPlayback(int rack, int track, const voice::PlaybackParams& params) noexcept;
    void setSliceMap(int rack, int track, const voice::SliceMap* map) noexcept;
    void setChokeGroup(int rack, int track, int group) noexcept;

    // The PLUGIN track's instrument (null = none). fade: the old one fades out; else it is dropped at once.
    void setInstrument(int track, InstrumentSource* inst, bool fade) noexcept
    {
        setInstrumentImpl(focusedRack_, track, inst, fade);
    }
    void setInstrument(int rack, int track, InstrumentSource* inst, bool fade) noexcept
    {
        markMultiRack();
        setInstrumentImpl(rack, track, inst, fade);
    }
    void forget(const InstrumentSource* inst) noexcept;
    InstrumentSource* instrument(int track) const noexcept { return instrument(focusedRack_, track); }
    InstrumentSource* instrument(int rack, int track) const noexcept
    {
        return validRack(rack) && validTrack(track) ? instruments_[rackIdx(rack)][idx(track)] : nullptr;
    }
    int fadingInstruments(int track) const noexcept { return fadingInstruments(focusedRack_, track); }
    int fadingInstruments(int rack, int track) const noexcept;
    void stopPlayback(bool hardStop) noexcept;
    void resetPlaybackLocksForRack(int rack) noexcept;
    void advancePlaybackGlides(int frames) noexcept;

    // One block of (rack, track) or focused track into l/r (overwritten); in[0 … numIn) engine inputs. false = silent.
    bool render(int track, const float* const* in, int numIn, float* l, float* r) noexcept
    {
        return renderImpl(focusedRack_, track, in, numIn, l, r);
    }
    bool render(int rack, int track, const float* const* in, int numIn, float* l, float* r) noexcept
    {
        markMultiRack();
        return renderImpl(rack, track, in, numIn, l, r);
    }

    notes::TrackType type(int track) const noexcept { return type(focusedRack_, track); }
    notes::TrackType type(int rack, int track) const noexcept
    {
        return validRack(rack) && validTrack(track) ? types_[rackIdx(rack)][idx(track)] : notes::TrackType::Sample;
    }
    bool sounding(int track) const noexcept { return sounding(focusedRack_, track); }
    bool sounding(int rack, int track) const noexcept;
    bool hasNonPoolSource(int rack, int track) const noexcept
    {
        if (! validRack(rack) || ! validTrack(track))
            return false;
        const auto ri = rackIdx(rack);
        const auto ti = idx(track);
        const std::uint16_t mask = static_cast<std::uint16_t>(thruTracksMask_[ri] | pluginTracksMask_[ri]);
        if (((mask >> ti) & 1u) != 0)
            return true;
        return voicePool_ == nullptr && rack == focusedRack_ && sample_[ti].sounding();
    }
    float playPosition(int track) const noexcept { return playPosition(focusedRack_, track); }
    float playPosition(int rack, int track) const noexcept;
    void fillPlayPositions(int rack, float* out16) const noexcept;
    std::int64_t position(int track) const noexcept { return position(focusedRack_, track); }
    std::int64_t position(int rack, int track) const noexcept;
    bool stretching(int track) const noexcept { return stretching(focusedRack_, track); }
    bool stretching(int rack, int track) const noexcept;
    int playingSlice(int track) const noexcept { return playingSlice(focusedRack_, track); }
    int playingSlice(int rack, int track) const noexcept;
    float basePitchCents(int track) const noexcept { return basePitchCents(focusedRack_, track); }
    float basePitchCents(int rack, int track) const noexcept;
    void setTrackModCents(int rack, int track, int modSource, float cents) noexcept;
    void setTrackEnvModulation(int rack, int track, mod::AmpEnvField field, const mod::ModValue* v) noexcept;
    SampleInstrument& sample(int track) noexcept { return sample_[idx(track)]; }
    const SampleInstrument& sample(int track) const noexcept { return sample_[idx(track)]; }
    ThruSource& thru(int track) noexcept { return thru(focusedRack_, track); }
    const ThruSource& thru(int track) const noexcept { return thru(focusedRack_, track); }
    ThruSource& thru(int rack, int track) noexcept { return thru_[rackIdx(rack)][idx(track)]; }
    const ThruSource& thru(int rack, int track) const noexcept { return thru_[rackIdx(rack)][idx(track)]; }
    mod::AmpEnvelopeBank& envelopes() noexcept { return envelopes_; }

    std::uint16_t thruTracksMask(int rack) const noexcept
    {
        return validRack(rack) ? thruTracksMask_[rackIdx(rack)] : 0;
    }
    std::uint16_t pluginTracksMask(int rack) const noexcept
    {
        return validRack(rack) ? pluginTracksMask_[rackIdx(rack)] : 0;
    }
    std::uint16_t thruRacksMask() const noexcept { return thruRacksMask_; }
    std::uint16_t pluginRacksMask() const noexcept { return pluginRacksMask_; }
    // Core 1 post-ForkJoin reconciliation of pluginTracksMask_ / pluginRacksMask_ for fading tails ended in
    // renderImpl().
    void reconcileFadeMasks() noexcept;

    static constexpr int kFading = 4; // instruments fading out per (rack, track) (matches PreviewVoice kMaxFadingHeads)
    std::uint64_t fadeForcedDrops() const noexcept { return fadeForcedDrops_; }

private:
    static bool validRack(int rack) noexcept { return rack >= 0 && rack < base::kScenes; }
    static bool validTrack(int track) noexcept { return track >= 0 && track < base::kTracks; }
    static std::size_t rackIdx(int rack) noexcept { return static_cast<std::size_t>(rack & (base::kScenes - 1)); }
    static std::size_t idx(int track) noexcept { return static_cast<std::size_t>(track & (base::kTracks - 1)); }

    void markMultiRack() noexcept
    {
        if (! multiRack_.load(std::memory_order_relaxed))
            multiRack_.store(true, std::memory_order_relaxed);
    }
    bool isMultiRack() const noexcept { return multiRack_.load(std::memory_order_relaxed); }

    void updateTrackMasks(int rack, int track) noexcept;
    void rebuildMasks() noexcept;
    void pushToVoicePool(int rack, int track, const notes::NoteEvent& e) noexcept;
    void setNoteSinkImpl(int rack, int track, notes::NoteSink* sink) noexcept
    {
        if (validRack(rack) && validTrack(track))
            noteSinks_[rackIdx(rack)][idx(track)] = sink;
    }
    void setInstrumentImpl(int rack, int track, InstrumentSource* inst, bool fade) noexcept;
    bool renderImpl(int rack, int track, const float* const* in, int numIn, float* l, float* r) noexcept;

    mod::AmpEnvelopeBank envelopes_;
    std::array<SampleInstrument, base::kTracks> sample_;
    std::array<std::array<ThruSource, base::kTracks>, base::kScenes> thru_{};
    std::array<std::array<notes::TrackType, base::kTracks>, base::kScenes> types_{};
    std::array<std::array<notes::NoteSink*, base::kTracks>, base::kScenes> noteSinks_{};
    std::array<std::array<InstrumentSource*, base::kTracks>, base::kScenes> instruments_{};
    std::array<std::array<std::array<InstrumentSource*, kFading>, base::kTracks>, base::kScenes> fading_{};
    std::array<std::array<std::array<float, kFading>, base::kTracks>, base::kScenes> fadingPeak_{};
    std::uint64_t fadeForcedDrops_ = 0;

    std::array<std::array<const voice::SampleBuffer*, base::kTracks>, base::kScenes> samples_{};
    std::array<std::array<const voice::SliceMap*, base::kTracks>, base::kScenes> sliceMaps_{};
    std::array<std::array<voice::PlaybackParams, base::kTracks>, base::kScenes> playback_{};
    std::array<std::array<voice::PlaybackLocks, base::kTracks>, base::kScenes> playbackLocks_{};
    std::array<std::array<std::uint8_t, base::kTracks>, base::kScenes> chokeGroups_{};
    std::array<std::array<std::int8_t, base::kTracks>, base::kScenes> heldSlice_{};
    std::array<std::array<std::int8_t, base::kTracks>, base::kScenes> liveSlice_{};
    std::array<std::array<float, base::kTracks>, base::kScenes> basePitch_{};

    std::array<std::uint16_t, base::kScenes> thruTracksMask_{};
    std::array<std::uint16_t, base::kScenes> pluginTracksMask_{};
    std::array<std::atomic<std::uint16_t>, base::kScenes> fadeClearedTracks_{};
    static_assert(std::atomic<std::uint16_t>::is_always_lock_free);
    std::array<std::uint16_t, base::kScenes> glidingTracksMask_{};
    std::uint16_t thruRacksMask_ = 0;
    std::uint16_t pluginRacksMask_ = 0;
    std::uint16_t glidingRacksMask_ = 0;
    int focusedRack_{0};
    std::atomic<bool> multiRack_{false};
    static_assert(std::atomic<bool>::is_always_lock_free);
    voice::GlobalVoicePool* voicePool_{nullptr};
    const BlockContext* ctx_ = nullptr;
};
} // namespace engine::sources
