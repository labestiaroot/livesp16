// Step 9, the track render (plan §5.2, §7.3): for every track, source → FX1 → FX2 → strip, then the bus sums.
//
//   renderTrack(t)  SourceBank::render (sample voice, THRU input) into BlockBuffers::track[t]; a silent track whose
//                   inserts still ring (a delay tail) gets a cleared block and stays active (FxSlotBank tail claim);
//                   then Mixer::stripTrack (insert hooks, pan, mute, send tap, fader). Everything it writes belongs to
//                   track t (voice, envelope lane, insert slots, strip ramps, the track's mixer scratch).
//   process()       Mixer::beginTracks; the tracks of partition A here and of partition B on the fork-join helper
//                   (none = all here); then BlockBuffers::activeTracks from the per-track results and Mixer::endTracks
//                   (main / send bus in track order). The output does not depend on the partition or the threads.
//
// Partition: tracks 9–16 on the helper by default (plan §7.3); setHelperTracks() changes it (a cost-based partition,
// only at pattern boundaries to stay deterministic in time). MIDI / AS-1 tracks have no audio source: their render
// is silent and their strip idles.
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/mix/Mixer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace engine::sources
{
class SourceBank;
}
namespace engine::fxbank
{
class FxSlotBank;
class SidechainGraph;
}
namespace engine::parallel
{
class ForkJoin;
}
namespace engine::voice
{
class GlobalVoicePool;
}
namespace engine::afs
{
class AnalogFilterSlot;
}

namespace engine::mix
{
// Greedy cost-based track partition for ForkJoin: assigns active tracks (cost > 0) in descending cost order
// (ascending track index on ties) to whichever of the audio thread or helper has less accumulated load. Returns 0
// when at most one track has cost > 0 so the helper stays asleep for idle or solo-track playback.
[[nodiscard]] constexpr std::uint32_t computeHelperPartition(std::span<const std::uint16_t> trackCosts) noexcept
{
    constexpr std::size_t kMaxMaskTracks = 32u;
    const std::size_t count = std::min(trackCosts.size(), kMaxMaskTracks);
    std::array<std::uint8_t, kMaxMaskTracks> active {};
    std::size_t activeCount = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (trackCosts[i] > 0u)
            active[activeCount++] = static_cast<std::uint8_t>(i);
    }
    if (activeCount <= 1u)
        return 0u;

    for (std::size_t i = 1; i < activeCount; ++i)
    {
        const std::uint8_t keyIdx = active[i];
        const std::uint16_t keyCost = trackCosts[keyIdx];
        std::size_t j = i;
        while (j > 0u)
        {
            const std::uint8_t prevIdx = active[j - 1u];
            const std::uint16_t prevCost = trackCosts[prevIdx];
            if (prevCost > keyCost || (prevCost == keyCost && prevIdx < keyIdx))
                break;
            active[j] = prevIdx;
            --j;
        }
        active[j] = keyIdx;
    }

    std::uint32_t coreLoad = 0u;
    std::uint32_t helperLoad = 0u;
    std::uint32_t helperMask = 0u;
    for (std::size_t i = 0; i < activeCount; ++i)
    {
        const std::uint8_t idx = active[i];
        const std::uint32_t cost = trackCosts[idx];
        if (helperLoad < coreLoad)
        {
            helperMask |= (std::uint32_t {1} << idx);
            helperLoad += cost;
        }
        else
        {
            coreLoad += cost;
        }
    }
    return helperMask;
}

// Greedy cost-based RackBus partition for ForkJoin (delegates to the shared LPT algorithm).
[[nodiscard]] constexpr std::uint32_t computeRackHelperPartition(std::span<const std::uint16_t> rackCosts) noexcept
{
    return computeHelperPartition(rackCosts);
}

class TrackSlots
{
public:
    static constexpr std::uint32_t kAllTracks = (1u << kTracks) - 1u;
    static constexpr std::uint32_t kDefaultHelperTracks = kAllTracks & ~((1u << (kTracks / 2)) - 1u); // 9–16

    // ---- set-up (message thread) ----
    void attach(sources::SourceBank* sources, fxbank::FxSlotBank* fx, Mixer* mixer) noexcept
    {
        sources_ = sources;
        fx_ = fx;
        mixer_ = mixer;
    }
    void setForkJoin(parallel::ForkJoin* fj) noexcept { forkJoin_ = fj; }
    void setVoicePool(voice::GlobalVoicePool* pool) noexcept { voicePool_ = pool; }
    void setSidechainGraph(fxbank::SidechainGraph* g) noexcept { sidechain_ = g; }
    void setAnalogFilter(afs::AnalogFilterSlot* afs) noexcept { afs_ = afs; }
    parallel::ForkJoin* forkJoin() const noexcept { return forkJoin_; }

    // ---- audio thread ----
    void setScene(int scene) noexcept { scene_ = scene & (kScenes - 1); }
    void setFocusedRack(int rack) noexcept { focusedRack_ = rack & (kScenes - 1); }
    void setAwakeMask(std::uint32_t mask) noexcept { awakeMask_ = mask & kAllTracks; }
    void setHelperTracks(std::uint32_t mask) noexcept { helper_ = mask & kAllTracks; }
    // Tracks that render this block even when their source is silent (a cleared block: the analog filter's return
    // of a track still sounds). Set before process(), every block.
    void setKeepAlive(std::uint32_t mask) noexcept { keepAlive_ = mask & kAllTracks; }
    std::uint32_t helperTracks() const noexcept { return helper_; }
    // One block of step 9 (1D compat path for standalone TrackSlots / Mixer tests).
    void process(BlockBuffers& b, const Hooks& hooks) noexcept;
    // Dual-Mode Multi-Rack Stage A (PR-MR-03 Wave 3B):
    //   1 active Rack -> Track-level ForkJoin into b.rackBus[rack]
    //   >=2 active Racks -> Rack-level Greedy LPT ForkJoin with 1 KB stack StageAScratch
    void processSingleRack(int rack, BlockBuffers& b, std::uint16_t awakeMask, std::uint16_t keepAliveMask,
                           std::uint16_t ghostMask, std::uint32_t helperMask) noexcept;
    void processMultiRack(std::uint16_t workRacksMask, BlockBuffers& b,
                          const std::array<std::uint16_t, kScenes>& awakeMasks,
                          const std::array<std::uint16_t, kScenes>& keepAliveMasks,
                          const std::array<std::uint16_t, kScenes>& ghostMasks,
                          std::uint32_t rackHelperMask) noexcept;
    // One track (process() calls it; public for the benches).
    void renderTrack(int track) noexcept;

private:
    struct MultiRackCtx
    {
        TrackSlots* self = nullptr;
        BlockBuffers* b = nullptr;
        const std::array<std::uint16_t, kScenes>* awakeMasks = nullptr;
        const std::array<std::uint16_t, kScenes>* keepAliveMasks = nullptr;
        const std::array<std::uint16_t, kScenes>* ghostMasks = nullptr;
    };

    static void job(void* self, std::uint32_t mask) noexcept;
    static void singleRackJob(void* self, std::uint32_t mask) noexcept;
    static void multiRackJob(void* ctx, std::uint32_t mask) noexcept;
    void renderSingleRackTrack(int track) noexcept;
    void renderRackAllTracks(int rack, const MultiRackCtx& ctx) noexcept;

    sources::SourceBank* sources_ = nullptr;
    fxbank::FxSlotBank* fx_ = nullptr;
    Mixer* mixer_ = nullptr;
    parallel::ForkJoin* forkJoin_ = nullptr;
    voice::GlobalVoicePool* voicePool_ = nullptr;
    fxbank::SidechainGraph* sidechain_ = nullptr;
    afs::AnalogFilterSlot* afs_ = nullptr;
    int scene_ = 0;
    int focusedRack_ = 0;
    std::uint32_t awakeMask_ = kAllTracks;
    std::uint32_t helper_ = kDefaultHelperTracks;
    // The block being rendered (set by process(), read by renderTrack on both threads).
    BlockBuffers* b_ = nullptr;
    const Hooks* hooks_ = nullptr;
    std::array<bool, kTracks> active_ {};
    std::uint32_t keepAlive_ = 0;
    std::uint32_t ghostMask_ = 0;
};
} // namespace engine::mix
