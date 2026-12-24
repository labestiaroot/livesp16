// Sidechain topological DAG compiler and double-buffered N / N-1 sparse key ring (ADR-TWL-03 / ADR-TWL-05).
//
// Physical sparse tap ring: 128 Track FX keys (0..127) + 16 Rack buses (128..143) + Send A (144) + Send B (145) +
// Master (146) = 147 buses x 3 taps (PostFader, PreFader, PostInsert) = 441 double-buffered stereo taps (64 frames
// each, 0 RT allocations).
//
// Execution tiers per block:
//   Tier A: Tracks (sorted into acyclic intra-tier topological waves)
//   Tier B: RackBuses 0..15 (sorted into acyclic intra-tier topological waves)
//   Tier C: Send -> Master
//
// Edges pointing downstream across tiers or forward across intra-tier waves read the current block N key with zero
// extra latency. Self-edges (X->X), upstream edges, and cycle back-edges fall back deterministically to N-1.
// Acyclic validation (wouldCreateCycle / validateRoute) performs iterative multi-rack DFS without mutating state.
#pragma once

#include "engine/Block.h"
#include "engine/fx/FxSlotState.h"
#include "model/Enums.h"
#include "model/Track.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace engine::fxbank
{
class SidechainGraph
{
public:
    static constexpr int kTapCount = 3;                // PostFader(0), PreFader(1), PostInsert(2)
    static constexpr int kTrackKeys = kMaxTrackChains; // 128
    static constexpr int kBusCount = kTrackKeys + base::kRacks + base::kSendBuses + 1; // 128 + 16 + 2 + 1 = 147 buses
    static constexpr int kTotalTaps = kBusCount * kTapCount;                           // 441 stereo taps
    static constexpr int kLogicalNodes =
        base::kRacks * base::kTracks + base::kRacks + base::kSendBuses + 1; // 275 endpoints

    struct RouteEndpoint
    {
        model::BusKind kind = model::BusKind::None;
        std::int8_t rack = 0;  // 0..15 (Track / Rack)
        std::int8_t track = 0; // 0..15 (Track) or 0..1 (Send bus A/B)
        model::SidechainTap tap = model::SidechainTap::PostFader;

        constexpr bool isActive() const noexcept { return kind != model::BusKind::None; }
        friend constexpr bool operator==(const RouteEndpoint&, const RouteEndpoint&) = default;
    };

    SidechainGraph() noexcept = default;

    // Sparse key index helpers (0..127 track keys, 128..143 racks, 144 send A, 145 send B, 146 master).
    static constexpr int trackKey(int chainIdx) noexcept
    {
        return (chainIdx >= 0 && chainIdx < kTrackKeys) ? chainIdx : -1;
    }
    static constexpr int rackKey(int rack) noexcept
    {
        return (rack >= 0 && rack < base::kRacks) ? (kTrackKeys + rack) : -1;
    }
    static constexpr int sendKey(int bus = 0) noexcept
    {
        return (bus >= 0 && bus < base::kSendBuses) ? (kTrackKeys + base::kRacks + bus) : -1;
    }
    static constexpr int masterKey() noexcept { return kTrackKeys + base::kRacks + base::kSendBuses; }

    // Audio or message thread: compiles POD topological waves and cycle back-edge N-1 flags (zero heap allocs).
    void compile(const std::array<model::SidechainSource, kFxSlots>& sources) noexcept;
    void compile(const FxSlotState& state) noexcept;
    void compileSparse(const std::array<model::SidechainSource, kSparseFxSlots>& sources,
                       const std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>& fxMap,
                       int focusedRack = 0) noexcept;
    void compileSparse(const std::array<RouteEndpoint, kSparseFxSlots>& sources,
                       const std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>& fxMap,
                       int focusedRack = 0) noexcept;

    // Non-mutating multi-rack cycle check (iterative DFS over all 274 logical endpoints, 0 heap allocs).
    bool wouldCreateCycle(const RouteEndpoint& consumer, const RouteEndpoint& source) const noexcept;
    bool validateRoute(const RouteEndpoint& consumer, const RouteEndpoint& source) const noexcept;
    bool wouldCreateCycle(int logicalSlot, model::SidechainSource src) const noexcept;
    bool validateRoute(int logicalSlot, model::SidechainSource src) const noexcept;
    // Mutates route only if validateRoute() passes; returns false and leaves graph intact on cycle or OOB.
    bool setRoute(int physicalSlot, const RouteEndpoint& consumer, const RouteEndpoint& source) noexcept;

    // Muted-source guards (CTRL-MR-06): muted PostFader sources resolve cleanly to silence (0.0f).
    void setMutedMask(std::uint16_t mutedRacksMask,
                      const std::array<std::uint16_t, base::kRacks>& mutedTracksMask) noexcept;
    void setFocusedRack(int rack) noexcept;

    // Resets all tap ring buffers to silence (message thread prepare() / hardStop()).
    void clear() noexcept;

    // Audio thread block lifecycle.
    void beginBlock() noexcept
    {
        const bool hasEdges = active().hasActiveEdges;
        if (hasEdges) [[unlikely]]
        {
            curValid_.fill(false);
            if (! prevBlockHadEdges_)
                prevValid_.fill(false);
        }
        else if (prevBlockHadEdges_) [[unlikely]]
        {
            prevValid_.fill(false);
            curValid_.fill(false);
        }
        prevBlockHadEdges_ = hasEdges;
    }
    void endBlock() noexcept
    {
        if (active().hasActiveEdges) [[unlikely]]
        {
            prevValid_ = curValid_;
            curValid_.fill(false);
            curBank_ ^= 1;
        }
    }

    // Audio thread tap publication (disjoint per bus/tap; safe across ForkJoin worker threads within a wave).
    void publishTrackTap(int track, model::SidechainTap tap, const float* l, const float* r) noexcept;
    void publishTrackTap(int rack, int track, model::SidechainTap tap, const float* l, const float* r) noexcept;
    void publishChainTap(int chainIdx, model::SidechainTap tap, const float* l, const float* r) noexcept;
    void publishRackTap(int rack, model::SidechainTap tap, const float* l, const float* r) noexcept;
    void publishSendTap(int bus, model::SidechainTap tap, const float* l, const float* r) noexcept;
    void publishSendTap(model::SidechainTap tap, const float* l, const float* r) noexcept
    {
        publishSendTap(0, tap, l, r);
    }
    void publishMasterTap(model::SidechainTap tap, const float* l, const float* r) noexcept;

    // Audio thread key lookup: logical slot (0..102) and physical sparse slot (0..438).
    void resolveKey(int fxSlot, const float*& outL, const float*& outR) const noexcept;
    void resolveKeySparse(int physicalSlot, const float*& outL, const float*& outR) const noexcept;

    // Topological waves for Tier A (Tracks, per-rack) and Tier B (Racks).
    int trackWaveCount(int rack) const noexcept
    {
        return (rack >= 0 && rack < base::kRacks) ? active().trackWaveCount[static_cast<std::size_t>(rack)] : 1;
    }
    std::uint16_t trackWave(int rack, int w) const noexcept
    {
        if (rack < 0 || rack >= base::kRacks)
            return 0u;
        const auto& c = active();
        const auto ri = static_cast<std::size_t>(rack);
        return (w >= 0 && w < c.trackWaveCount[ri]) ? c.trackWaves[ri][static_cast<std::size_t>(w)] : 0u;
    }
    int trackWaveCount() const noexcept { return trackWaveCount(focusedRack_); }
    std::uint16_t trackWave(int w) const noexcept { return trackWave(focusedRack_, w); }
    int rackWaveCount() const noexcept { return active().rackWaveCount; }
    std::uint16_t rackWave(int w) const noexcept
    {
        const auto& c = active();
        return (w >= 0 && w < c.rackWaveCount) ? c.rackWaves[static_cast<std::size_t>(w)] : 0u;
    }

    // Fast checks for Mixer/TrackSlot/Zero-Cost Gate.
    bool hasActiveEdges() const noexcept { return active().hasActiveEdges; }
    bool isSparseCompiled() const noexcept { return active().sparseMode; }
    std::uint64_t compileCount() const noexcept { return compileCount_.load(std::memory_order_acquire); }
    bool hasSubscribedTrackTap(int track) const noexcept { return hasSubscribedTrackTap(focusedRack_, track); }
    bool hasSubscribedTrackTap(int rack, int track) const noexcept
    {
        return rack >= 0 && rack < base::kRacks && track >= 0 && track < base::kTracks &&
               ((active().subscribedTrackMask[static_cast<std::size_t>(rack)] >> track) & 1u) != 0;
    }
    bool hasSubscribedRackTap(int rack) const noexcept
    {
        return rack >= 0 && rack < base::kRackBuses && ((active().subscribedRackMask >> rack) & 1u) != 0;
    }
    bool hasSubscribedSendTap(int bus = 0) const noexcept
    {
        return bus >= 0 && bus < base::kSendBuses && active().subscribedSend[static_cast<std::size_t>(bus)];
    }
    bool hasSubscribedMasterTap() const noexcept { return active().subscribedMaster; }

    // Ghost-key masks (CTRL-MR-06 / ADR-TWL-05 §5.3): PreFader/PostInsert taps on muted sources stay valid/silent-safe.
    std::uint16_t ghostKeyMask(int rack) const noexcept
    {
        return (rack >= 0 && rack < base::kRacks) ? active().ghostKeyMask[static_cast<std::size_t>(rack)] : 0u;
    }
    std::uint16_t ghostKeyRacksMask() const noexcept { return active().ghostKeyRacksMask; }
    bool hasGhostKey(int rack, int track) const noexcept
    {
        return rack >= 0 && rack < base::kRacks && track >= 0 && track < base::kTracks &&
               ((active().ghostKeyMask[static_cast<std::size_t>(rack)] >> track) & 1u) != 0;
    }

    // Inspection helpers (tests / verification).
    int trackKeyFor(int rack, int track) const noexcept
    {
        if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks)
            return -1;
        return active().trackSourceKey[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
    }
    bool usesPrevBlock(int fxSlot) const noexcept
    {
        return fxSlot >= 0 && fxSlot < kFxSlots && active().usePrevBlock[static_cast<std::size_t>(fxSlot)];
    }
    bool usesPrevBlockSparse(int physicalSlot) const noexcept
    {
        return physicalSlot >= 0 && physicalSlot < kSparseFxSlots &&
               active().sparseUsePrevBlock[static_cast<std::size_t>(physicalSlot)];
    }
    const model::SidechainSource& slotSource(int fxSlot) const noexcept
    {
        static const model::SidechainSource kNone{};
        return (fxSlot >= 0 && fxSlot < kFxSlots) ? active().sources[static_cast<std::size_t>(fxSlot)] : kNone;
    }

private:
    // Derived read-only routing tables double-buffered and atomically published via activeIdx_.
    // Tap ring buffers (ring_, ~248.5 KiB) and mute masks stay outside so setMutedMask() never recompiles.
    struct alignas(64) Compiled
    {
        std::array<model::SidechainSource, kFxSlots> sources{};
        std::array<bool, kFxSlots> usePrevBlock{};

        std::array<RouteEndpoint, kSparseFxSlots> sparseConsumers{};
        std::array<RouteEndpoint, kSparseFxSlots> sparseSources{};
        std::array<bool, kSparseFxSlots> sparseUsePrevBlock{};
        std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> trackSourceKey{};
        std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMapCopy{};

        static constexpr std::array<std::array<std::uint16_t, base::kTracks>, base::kRacks>
        makeDefaultTrackWaves() noexcept
        {
            std::array<std::array<std::uint16_t, base::kTracks>, base::kRacks> waves{};
            for (auto& row : waves)
                row[0] = 0xFFFFu;
            return waves;
        }
        static constexpr std::array<int, base::kRacks> makeDefaultTrackWaveCount() noexcept
        {
            std::array<int, base::kRacks> counts{};
            for (auto& count : counts)
                count = 1;
            return counts;
        }

        std::array<std::array<std::uint16_t, base::kTracks>, base::kRacks> trackWaves = makeDefaultTrackWaves();
        std::array<int, base::kRacks> trackWaveCount = makeDefaultTrackWaveCount();
        std::array<std::uint16_t, base::kRackBuses> rackWaves{0xFFFFu};
        int rackWaveCount = 1;

        std::array<std::uint16_t, base::kRacks> subscribedTrackMask{};
        std::uint16_t subscribedRackMask = 0;
        std::array<std::array<std::uint8_t, base::kTracks>, base::kRacks> subscribedTrackTaps{};
        std::array<std::uint8_t, base::kRackBuses> subscribedRackTaps{};
        std::array<std::uint8_t, base::kSendBuses> subscribedSendTaps{};
        std::uint8_t subscribedMasterTaps = 0;
        std::array<bool, base::kSendBuses> subscribedSend{};
        bool subscribedMaster = false;
        bool hasActiveEdges = false;
        bool sparseMode = false;

        std::array<std::uint16_t, base::kRacks> ghostKeyMask{};
        std::uint16_t ghostKeyRacksMask = 0;
    };
    static_assert(sizeof(Compiled) <= 16384, "SidechainGraph::Compiled must stay <= 16 KiB for double-buffering");

    const Compiled& active() const noexcept { return compiled_[activeIdx_.load(std::memory_order_acquire) & 1u]; }

    static int busKeyTapIndex(int busKey, model::SidechainTap tap) noexcept
    {
        const int t = static_cast<int>(tap);
        if (busKey < 0 || busKey >= kBusCount || t < 0 || t >= kTapCount)
            return -1;
        return busKey * kTapCount + t;
    }
    static int tapIndexForEndpoint(const Compiled& c, const RouteEndpoint& ep) noexcept;
    void publishTap(int idx, const float* l, const float* r) noexcept;
    bool isSourceMuted(const RouteEndpoint& ep) const noexcept;
    void resolveEndpoint(const Compiled& c, const RouteEndpoint& ep, bool prevBlock, const float*& outL,
                         const float*& outR) const noexcept;
    void rebuildSparseDerived(Compiled& dst) const noexcept;

    std::array<Compiled, 2> compiled_{};
    std::atomic<std::uint8_t> activeIdx_{0};
    std::atomic<std::uint64_t> compileCount_{0};
    int focusedRack_ = 0;

    std::uint16_t mutedRacksMask_ = 0;
    std::array<std::uint16_t, base::kRacks> mutedTracksMask_{};

    // Double-buffered 64-frame stereo key ring (bank 0 / bank 1).
    int curBank_ = 0;
    std::array<std::array<StereoBlock, kTotalTaps>, 2> ring_{};
    std::array<bool, kTotalTaps> curValid_{};
    std::array<bool, kTotalTaps> prevValid_{};
    bool prevBlockHadEdges_ = false;
    alignas(16) std::array<float, base::kBlockFrames> silence_{};
};
} // namespace engine::fxbank
