// Sidechain topological DAG compiler and double-buffered N / N-1 key ring (ADR-TWL-03).
//
// Execution tiers per block:
//   Tier A: Tracks 0..15 (sorted into acyclic intra-tier topological waves)
//   Tier B: RackBuses 0..15 (sorted into acyclic intra-tier topological waves)
//   Tier C: Send -> Master
//
// Edges pointing downstream across tiers (Track->Rack/Send/Master, Rack->Send/Master, Send->Master) or forward
// across intra-tier waves read the current block N key with zero extra latency. Self-edges (X->X), upstream edges
// (Rack/Send/Master->Track, Send/Master->Rack, Master->Send), and cycle back-edges fall back deterministically
// to the double-buffered 1-block (64-frame) previous-block key (N-1) with zero deadlocks and zero RT heap allocations.
#pragma once

#include "engine/Block.h"
#include "engine/fx/FxSlotState.h"
#include "model/Enums.h"
#include "model/Track.h"

#include <array>
#include <cstdint>

namespace engine::fxbank
{
class SidechainGraph
{
public:
    static constexpr int kTapCount = 3; // PostFader(0), PreFader(1), PostInsert(2)
    static constexpr int kBusCount = base::kTracks + base::kRackBuses + 2; // 16 tracks + 16 racks + Send + Master
    static constexpr int kTotalTaps = kBusCount * kTapCount;               // 102 stereo taps

    SidechainGraph() noexcept = default;

    // Audio or message thread: compiles POD topological waves and cycle back-edge N-1 flags (zero heap allocs).
    void compile(const std::array<model::SidechainSource, kFxSlots>& sources) noexcept;
    void compile(const FxSlotState& state) noexcept;

    // Resets all tap ring buffers to silence (message thread prepare() / hardStop()).
    void clear() noexcept;

    // Audio thread block lifecycle.
    void beginBlock() noexcept
    {
        if (hasActiveEdges_) [[unlikely]]
            curValid_.fill(false);
    }
    void endBlock() noexcept
    {
        if (hasActiveEdges_) [[unlikely]]
        {
            prevValid_ = curValid_;
            curValid_.fill(false);
            curBank_ ^= 1;
        }
    }

    // Audio thread tap publication (disjoint per bus/tap; safe across ForkJoin worker threads within a wave).
    void publishTrackTap(int track, model::SidechainTap tap, const float* l, const float* r) noexcept;
    void publishRackTap(int rack, model::SidechainTap tap, const float* l, const float* r) noexcept;
    void publishSendTap(model::SidechainTap tap, const float* l, const float* r) noexcept;
    void publishMasterTap(model::SidechainTap tap, const float* l, const float* r) noexcept;

    // Audio thread key lookup for a given global FX slot (0..169). Sets outL/outR to nullptr when no key is active.
    void resolveKey(int fxSlot, const float*& outL, const float*& outR) const noexcept;

    // Topological waves for Tier A (Tracks) and Tier B (Racks).
    int trackWaveCount() const noexcept { return trackWaveCount_; }
    std::uint16_t trackWave(int w) const noexcept
    {
        return (w >= 0 && w < trackWaveCount_) ? trackWaves_[static_cast<std::size_t>(w)] : 0u;
    }
    int rackWaveCount() const noexcept { return rackWaveCount_; }
    std::uint16_t rackWave(int w) const noexcept
    {
        return (w >= 0 && w < rackWaveCount_) ? rackWaves_[static_cast<std::size_t>(w)] : 0u;
    }

    // Fast checks for Mixer/TrackSlot to skip unused tap copies.
    bool hasActiveEdges() const noexcept { return hasActiveEdges_; }
    bool hasSubscribedTrackTap(int track) const noexcept
    {
        return track >= 0 && track < base::kTracks && ((subscribedTrackMask_ >> track) & 1u) != 0;
    }
    bool hasSubscribedRackTap(int rack) const noexcept
    {
        return rack >= 0 && rack < base::kRackBuses && ((subscribedRackMask_ >> rack) & 1u) != 0;
    }
    bool hasSubscribedSendTap() const noexcept { return subscribedSend_; }
    bool hasSubscribedMasterTap() const noexcept { return subscribedMaster_; }

    // Inspection helpers (tests / verification).
    bool usesPrevBlock(int fxSlot) const noexcept
    {
        return fxSlot >= 0 && fxSlot < kFxSlots && usePrevBlock_[static_cast<std::size_t>(fxSlot)];
    }
    const model::SidechainSource& slotSource(int fxSlot) const noexcept
    {
        static const model::SidechainSource kNone {};
        return (fxSlot >= 0 && fxSlot < kFxSlots) ? sources_[static_cast<std::size_t>(fxSlot)] : kNone;
    }

private:
    static constexpr int tapIndex(model::BusKind kind, int busIndex, model::SidechainTap tap) noexcept
    {
        const int t = static_cast<int>(tap);
        if (t < 0 || t >= kTapCount)
            return -1;
        switch (kind)
        {
        case model::BusKind::Track:
            return (busIndex >= 0 && busIndex < base::kTracks) ? (busIndex * kTapCount + t) : -1;
        case model::BusKind::Rack:
            return (busIndex >= 0 && busIndex < base::kRackBuses)
                       ? ((base::kTracks + busIndex) * kTapCount + t)
                       : -1;
        case model::BusKind::Send:
            return (base::kTracks + base::kRackBuses) * kTapCount + t;
        case model::BusKind::Master:
            return (base::kTracks + base::kRackBuses + 1) * kTapCount + t;
        case model::BusKind::None:
        default:
            return -1;
        }
    }

    void publishTap(int idx, const float* l, const float* r) noexcept;

    std::array<model::SidechainSource, kFxSlots> sources_ {};
    std::array<bool, kFxSlots> usePrevBlock_ {};

    std::array<std::uint16_t, base::kTracks> trackWaves_ {0xFFFFu};
    int trackWaveCount_ = 1;
    std::array<std::uint16_t, base::kRackBuses> rackWaves_ {0xFFFFu};
    int rackWaveCount_ = 1;

    std::uint16_t subscribedTrackMask_ = 0;
    std::uint16_t subscribedRackMask_ = 0;
    std::array<std::uint8_t, base::kTracks> subscribedTrackTaps_ {};
    std::array<std::uint8_t, base::kRackBuses> subscribedRackTaps_ {};
    std::uint8_t subscribedSendTaps_ = 0;
    std::uint8_t subscribedMasterTaps_ = 0;
    bool subscribedSend_ = false;
    bool subscribedMaster_ = false;
    bool hasActiveEdges_ = false;

    // Double-buffered 64-frame stereo key ring (bank 0 / bank 1).
    int curBank_ = 0;
    std::array<std::array<StereoBlock, kTotalTaps>, 2> ring_ {};
    std::array<bool, kTotalTaps> curValid_ {};
    std::array<bool, kTotalTaps> prevValid_ {};
    alignas(16) std::array<float, base::kBlockFrames> silence_ {};
};
} // namespace engine::fxbank
