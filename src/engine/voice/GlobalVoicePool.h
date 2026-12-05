// Shared polyphonic voice pool (ADR-TWL-03, TWL-02.1): 48 pre-allocated stereo TrackVoices shared across all
// 16 scenes and 16 tracks with deterministic stealing, 2 ms click-free cut fades, and zero RT allocations.
#pragma once

#include "base/Limits.h"
#include "engine/Block.h"
#include "engine/voice/TrackVoice.h"

#include <array>
#include <cstdint>

namespace engine::voice
{
struct VoiceSlotMeta
{
    std::int8_t scene = -1;
    std::int8_t track = -1;
    std::uint8_t chokeGroup = 0;
    std::uint64_t triggerSeq = 0;
    float peakEnv = 0.0f;
    bool inReleaseTail = false;
    bool occupied = false;
};

class GlobalVoicePool
{
public:
    GlobalVoicePool() noexcept = default;
    ~GlobalVoicePool() = default;
    GlobalVoicePool(const GlobalVoicePool&) = delete;
    GlobalVoicePool& operator= (const GlobalVoicePool&) = delete;

    // Message thread setup: initializes all kGlobalVoices slots with zero dynamic allocations.
    void prepare(double sampleRate, int maxBlock); // rt-ok: message thread setup
    bool setSampleRate(double sampleRate) noexcept;
    double sampleRate() const noexcept { return sampleRate_; }

    // Audio thread: triggers a voice on (scene, track), returning slot index [0, kGlobalVoices) or -1 on invalid input.
    int trigger(int scene, int track, int chokeGroup, const SampleBuffer* sample, const PlaybackParams& params,
                float modCents, int frame, float tailGain, float envPeak = 1.0f) noexcept;

    // Deterministic slot allocation & stealing entry point (usable with or without audio buffers).
    int allocateSlot(int scene, int track, int chokeGroup, float peakEnv, bool inReleaseTail) noexcept;

    TrackVoice* slotVoice(int slot) noexcept;
    const TrackVoice* slotVoice(int slot) const noexcept;
    const VoiceSlotMeta& slotMeta(int slot) const noexcept;

    void hardStop() noexcept;
    void releaseTrack(int scene, int track, int frame) noexcept;
    void chokeGroup(int scene, int group, int frame) noexcept;
    void setSoftVoiceCap(int cap) noexcept;
    int softVoiceCap() const noexcept { return softVoiceCap_; }

    int activeCount() const noexcept { return activeCount_; }
    std::uint16_t activeScenesMask() const noexcept { return activeScenesMask_; }
    std::uint16_t activeTracksMask(int scene) const noexcept
    {
        return validScene(scene) ? activeTracksMask_[static_cast<std::size_t>(scene)] : 0;
    }

    // Mixes all active slots belonging to (scene, track) into dstL/dstR (adding when multiple slots match).
    // Returns true if at least one slot rendered audio.
    bool renderTrack(int scene, int track, float* dstL, float* dstR) noexcept;

private:
    static bool validScene(int scene) noexcept { return scene >= 0 && scene < base::kScenes; }
    static bool validTrack(int track) noexcept { return track >= 0 && track < base::kTracks; }
    static bool validSlot(int slot) noexcept { return slot >= 0 && slot < base::kGlobalVoices; }
    static std::uint8_t clampChokeGroup(int group) noexcept;
    static float sanitizePeak(float peak) noexcept;

    int acquireSlot(int scene, int track, std::uint8_t cg, int stealFrame) noexcept;
    int selectStealVictim(int scene, int track, std::uint8_t cg) const noexcept;
    void rebuildActiveMasks() noexcept;

    double sampleRate_ = base::kEngineRate;
    int maxBlock_ = kBlockFrames;
    std::uint64_t nextSeq_ = 0;
    int activeCount_ = 0;
    int softVoiceCap_ = base::kGlobalVoices;
    std::uint16_t activeScenesMask_ = 0;
    std::array<std::uint16_t, base::kScenes> activeTracksMask_ {};

    std::array<TrackVoice, base::kGlobalVoices> voices_ {};
    std::array<VoiceSlotMeta, base::kGlobalVoices> meta_ {};

    alignas(16) float scratchMainL_[kBlockFrames] {};
    alignas(16) float scratchMainR_[kBlockFrames] {};
    alignas(16) float scratchTailL_[kBlockFrames] {};
    alignas(16) float scratchTailR_[kBlockFrames] {};
};
} // namespace engine::voice
