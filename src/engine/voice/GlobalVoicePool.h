// Shared polyphonic voice pool (ADR-TWL-03, ADR-TWL-05, TWL-02.1, MR-02.4): 64 pre-allocated stereo TrackVoices
// with integrated AmpEnvelopeLanes<64> shared across all 16 Racks x 16 Tracks, pooled StretcherBank(32) leases,
// deterministic 4-tier stealing, 2 ms click-free cut fades, lock-free deferred reap for ForkJoin, and zero RT allocs.
#pragma once

#include "base/Limits.h"
#include "engine/Block.h"
#include "engine/mod/AmpEnvelopeBank.h"
#include "engine/notes/NoteEvent.h"
#include "engine/voice/TrackVoice.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace engine::voice::stretch
{
class StretcherBank;
}

namespace engine::voice
{
struct VoiceSlotMeta
{
    std::int8_t scene = -1;
    std::int8_t track = -1;
    std::uint8_t chokeGroup = 0;
    std::int8_t slice = -1;
    std::int32_t noteId = -1;
    std::uint64_t triggerSeq = 0;
    float peakEnv = 0.0f;
    bool inReleaseTail = false;
    bool occupied = false;
};

class GlobalVoicePool
{
public:
    static_assert(base::kGlobalVoices > 0 && base::kGlobalVoices <= 64,
                  "GlobalVoicePool 64-bit masks support up to 64 voices");
    GlobalVoicePool() noexcept { stretchLane_.fill(-1); }
    ~GlobalVoicePool() = default;
    GlobalVoicePool(const GlobalVoicePool&) = delete;
    GlobalVoicePool& operator=(const GlobalVoicePool&) = delete;

    // Message thread setup: initializes all kGlobalVoices slots and envelope lanes with zero dynamic allocations.
    void prepare(double sampleRate, int maxBlock); // rt-ok: message thread setup
    bool setSampleRate(double sampleRate) noexcept;
    double sampleRate() const noexcept { return sampleRate_; }
    void attachStretchBank(stretch::StretcherBank* bank) noexcept { stretchBank_ = bank; }

    // Audio thread: per-block deterministic tempo, priming and scratch setup in (rack, track, slot) order.
    void prepareBlock(double projectBpm, stretch::StretcherBank& stretch, int focusedRack, bool scratchMode,
                      float scratchPos, bool scratchContact, bool scratchHold, bool scratchDirect,
                      std::uint16_t scratchTargets) noexcept;

    // ForkJoin thread-safety: when true, renderTrack() defers slot frees/lane releases to reapFinished() after join.
    void setDeferredReap(bool on) noexcept { deferredReap_ = on; }
    bool deferredReap() const noexcept { return deferredReap_; }
    void reapFinished() noexcept;

    // Audio thread: legacy 9-arg voice trigger on (scene, track), returning slot index [0, kGlobalVoices) or -1.
    int trigger(int scene, int track, int chokeGroup, const SampleBuffer* sample, const PlaybackParams& params,
                float modCents, int frame, float tailGain, float envPeak = 1.0f) noexcept;

    // Audio thread: multi-rack envelope-integrated voice trigger on (ev.rack, ev.track).
    int trigger(const notes::NoteEvent& ev, int chokeGroup, const SampleBuffer* buf, const PlaybackParams& params,
                const mod::AmpEnvParams& env, float modCents, bool gate) noexcept;

    // Deterministic slot allocation & stealing entry point (usable with or without audio buffers).
    int allocateSlot(int scene, int track, int chokeGroup, float peakEnv, bool inReleaseTail) noexcept;

    TrackVoice* slotVoice(int slot) noexcept;
    const TrackVoice* slotVoice(int slot) const noexcept;
    const VoiceSlotMeta& slotMeta(int slot) const noexcept;
    void setSlotSlice(int slot, int slice) noexcept;

    void setGatedRacksMask(std::uint16_t mask) noexcept { gatedRacksMask_ = mask; }
    std::uint16_t gatedRacksMask() const noexcept { return gatedRacksMask_; }
    int voicesForRack(int rack) const noexcept;

    void hardStop() noexcept;
    void stopPlayback(bool loopsOnly) noexcept;
    void releaseTrack(int scene, int track, int frame) noexcept;
    void cullTrack(int rack, int track) noexcept;
    void releaseRack(int rack, int frame) noexcept;
    void fadeOutRack(int rack, int frame) noexcept;
    void noteOff(int rack, int track, std::int32_t noteId, int frame) noexcept;
    void chokeGroup(int scene, int group, int frame) noexcept;
    void clearTrackSample(int rack, int track) noexcept;
    void updateTrackPlayback(int rack, int track, const PlaybackParams& params) noexcept;
    void setTrackModCents(int rack, int track, int source, float cents) noexcept;
    void setTrackEnvModulation(int rack, int track, mod::AmpEnvField field, const mod::ModValue* v) noexcept;
    void setEnvParams(int rack, int track, const mod::AmpEnvParams& params, double bpm) noexcept;
    const mod::AmpEnvParams& envParams(int rack, int track) const noexcept;
    void setTempo(double bpm) noexcept;
    void setSoftVoiceCap(int cap) noexcept;
    int softVoiceCap() const noexcept { return softVoiceCap_; }

    mod::AmpEnvelopeLanes<base::kGlobalVoices>& envelopes() noexcept { return envelopes_; }
    const mod::AmpEnvelopeLanes<base::kGlobalVoices>& envelopes() const noexcept { return envelopes_; }

    int activeCount() const noexcept { return activeCount_; }
    bool hasActiveStealTails() const noexcept { return activeStealTailsMask_ != 0; }
    std::uint16_t activeScenesMask() const noexcept { return activeScenesMask_; }
    std::uint16_t activeTracksMask(int scene) const noexcept
    {
        return validScene(scene) ? activeTracksMask_[static_cast<std::size_t>(scene)] : 0;
    }

    int latestSlotFor(int rack, int track) const noexcept;
    bool stretching(int rack, int track) const noexcept;
    float playPosition(int rack, int track) const noexcept;
    std::int64_t position(int rack, int track) const noexcept;
    int playingSlice(int rack, int track) const noexcept;
    void fillPlayPositions(int rack, float* out16) const noexcept;

    // Mixes all active slots belonging to (scene, track) into dstL/dstR (adding when multiple slots match).
    // Safe across ForkJoin workers on disjoint (scene, track) pairs. Returns true if at least one slot rendered.
    bool renderTrack(int scene, int track, float* dstL, float* dstR) noexcept;

    // Telemetry (RT-readable; relaxed atomics where the audio thread writes and the message thread reads).
    std::uint64_t masterTempoSlotsMask() const noexcept { return masterTempoSlotsMask_; }
    std::uint64_t stretchLaneFallbacks() const noexcept
    {
        return stretchLaneFallbacks_.load(std::memory_order_relaxed);
    }
    std::uint64_t droppedEvents() const noexcept { return droppedVoiceEvents(); }
    std::uint64_t droppedVoiceEvents() const noexcept
    {
        std::uint64_t total = 0;
        for (const auto& v : voices_)
            total += v.droppedEvents();
        return total;
    }

private:
    static constexpr double kDefaultBpm = 120.0;
    static constexpr int kModSources = static_cast<int>(ModSource::Count);
    static constexpr int kEnvModFields = mod::kAmpEnvModSlots; // Velocity, Attack, Hold, Release, Decay, Sustain
    static constexpr int kMaxStealTails = 16;
    static constexpr int kMaxStealTailFrames = 5 * kBlockFrames; // 320 frames (>= 63 + 2 ms @ 96 kHz)

    struct StealTail
    {
        std::int8_t scene = -1;
        std::int8_t track = -1;
        int len = 0;
        int pos = 0;
        alignas(16) float buf[2][kMaxStealTailFrames]{};
    };

    static bool validScene(int scene) noexcept { return scene >= 0 && scene < base::kScenes; }
    static bool validTrack(int track) noexcept { return track >= 0 && track < base::kTracks; }
    static bool validSlot(int slot) noexcept { return slot >= 0 && slot < base::kGlobalVoices; }
    static std::uint8_t clampChokeGroup(int group) noexcept;
    static int clampFrame(int frame) noexcept;
    static float sanitizePeak(float peak) noexcept;
    bool isRackGated(int rack) const noexcept { return validScene(rack) && ((gatedRacksMask_ >> rack) & 1u) != 0; }

    void ensureStretchLane(int slot, StretchMode mode) noexcept;
    void releaseStretchLane(int slot) noexcept;
    void applyTrackModsToSlot(int slot, int rack, int track) noexcept;
    void applyTrackEnvModToSlot(int slot, int rack, int track) noexcept;
    void captureCrossTrackStealTail(int slot, int victimScene, int victimTrack, int stealFrame) noexcept;
    int findStealTail(int scene, int track) const noexcept;
    void clearStealTail(int tailIdx) noexcept;
    void clearStealTailsForRack(int rack) noexcept;
    void clearStealTailForTrack(int rack, int track) noexcept;
    void clearAllStealTails() noexcept;
    int acquireSlot(int scene, int track, std::uint8_t cg, int stealFrame) noexcept;
    int selectStealVictim(int scene, int track, std::uint8_t cg) const noexcept;
    void freeSlot(int slot) noexcept;
    void rebuildActiveMasks() noexcept;

    double sampleRate_ = base::kEngineRate;
    double bpm_ = kDefaultBpm;
    int maxBlock_ = kBlockFrames;
    std::uint64_t nextSeq_ = 0;
    int activeCount_ = 0;
    int softVoiceCap_ = base::kGlobalVoices;
    std::uint16_t activeScenesMask_ = 0;
    std::uint16_t gatedRacksMask_ = 0;
    std::array<std::uint16_t, base::kScenes> activeTracksMask_{};
    std::uint64_t occupiedMask_ = 0;
    std::uint64_t masterTempoSlotsMask_ = 0;
    std::atomic<std::uint64_t> stretchLaneFallbacks_{0};
    std::array<std::array<std::uint64_t, base::kTracks>, base::kScenes> trackSlotMask_{};
    stretch::StretcherBank* stretchBank_ = nullptr;
    std::array<std::int8_t, base::kGlobalVoices> stretchLane_{};

    bool prepareDirty_ = true;
    bool wasScratchMode_ = false;
    double lastPrepareBpm_ = 0.0;
    std::uint32_t lastTempoVersion_ = 0;
    std::uint32_t lastStretchGen_ = 0;

    bool deferredReap_ = false;
    std::array<std::uint8_t, base::kGlobalVoices> slotReapAction_{};
    std::array<std::uint8_t, kMaxStealTails> stealTailReap_{};
    std::atomic<bool> hasPendingReap_{false};
    std::uint16_t activeStealTailsMask_ = 0;
    std::array<StealTail, kMaxStealTails> stealTails_{};

    mod::AmpEnvelopeLanes<base::kGlobalVoices> envelopes_{};
    std::array<std::array<mod::AmpEnvParams, base::kTracks>, base::kScenes> envParams_{};
    std::array<std::array<std::array<float, kModSources>, base::kTracks>, base::kScenes> trackModCents_{};
    std::array<std::array<std::array<mod::ModValue, kEnvModFields>, base::kTracks>, base::kScenes> trackEnvMod_{};
    std::array<std::array<std::uint8_t, base::kTracks>, base::kScenes> trackEnvModMask_{};
    std::array<TrackVoice, base::kGlobalVoices> voices_{};
    std::array<VoiceSlotMeta, base::kGlobalVoices> meta_{};
    std::array<bool, base::kGlobalVoices> slotUsesEnv_{};
};
} // namespace engine::voice
