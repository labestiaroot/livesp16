#include "engine/fx/SidechainGraph.h"

#include <bit>
#include <cstring>

namespace engine::fxbank
{
namespace
{
template <int Count, int Base, int UnitsPerBus>
void sortIntraTierWaves(std::array<std::uint16_t, Count>& deps,
                        const std::array<model::SidechainSource, kFxSlots>& sources,
                        model::BusKind sameKind,
                        std::array<bool, kFxSlots>& usePrevBlock,
                        std::array<std::uint16_t, Count>& outWaves,
                        int& outWaveCount) noexcept
{
    static_assert(Count <= 16, "16-bit mask covers up to 16 buses per tier"); // lint-ok: uint16_t bitmask width
    outWaveCount = 0;
    std::uint16_t remaining = static_cast<std::uint16_t>((1u << Count) - 1u);
    while (remaining != 0)
    {
        std::uint16_t ready = 0;
        for (std::uint16_t m = remaining; m != 0; m = static_cast<std::uint16_t>(m & (m - 1u)))
        {
            const int node = std::countr_zero(m);
            if ((deps[static_cast<std::size_t>(node)] & remaining) == 0)
                ready = static_cast<std::uint16_t>(ready | (1u << node));
        }
        if (ready != 0)
        {
            outWaves[static_cast<std::size_t>(outWaveCount++)] = ready;
            remaining = static_cast<std::uint16_t>(remaining & ~ready);
            continue;
        }
        // Deterministic cycle break: emit lowest remaining bus first and route its back-edges to N-1.
        const int node = std::countr_zero(remaining);
        for (int u = 0; u < UnitsPerBus; ++u)
        {
            const int s = Base + node * UnitsPerBus + u;
            const auto& sc = sources[static_cast<std::size_t>(s)];
            if (sc.kind == sameKind && sc.index < Count && ((remaining >> sc.index) & 1u) != 0)
                usePrevBlock[static_cast<std::size_t>(s)] = true;
        }
        deps[static_cast<std::size_t>(node)] = static_cast<std::uint16_t>(deps[static_cast<std::size_t>(node)] & ~remaining);
        outWaves[static_cast<std::size_t>(outWaveCount++)] = static_cast<std::uint16_t>(1u << node);
        remaining = static_cast<std::uint16_t>(remaining & ~(1u << node));
    }
    if (outWaveCount == 0)
    {
        outWaves[0] = static_cast<std::uint16_t>((1u << Count) - 1u);
        outWaveCount = 1;
    }
}
} // namespace

void SidechainGraph::compile(const FxSlotState& state) noexcept
{
    std::array<model::SidechainSource, kFxSlots> sources {};
    for (int s = 0; s < kFxSlots; ++s)
        sources[static_cast<std::size_t>(s)] = state.slot[static_cast<std::size_t>(s)].sidechain;
    compile(sources);
}

void SidechainGraph::compile(const std::array<model::SidechainSource, kFxSlots>& sources) noexcept
{
    usePrevBlock_.fill(false);
    subscribedTrackMask_ = 0;
    subscribedRackMask_ = 0;
    subscribedTrackTaps_.fill(0);
    subscribedRackTaps_.fill(0);
    subscribedSendTaps_ = 0;
    subscribedMasterTaps_ = 0;
    subscribedSend_ = false;
    subscribedMaster_ = false;
    hasActiveEdges_ = false;

    std::array<std::uint16_t, base::kTracks> trackDeps {};
    std::array<std::uint16_t, base::kRackBuses> rackDeps {};

    for (int s = 0; s < kFxSlots; ++s)
    {
        const auto sc = sources[static_cast<std::size_t>(s)].clamped();
        sources_[static_cast<std::size_t>(s)] = sc;
        if (! sc.isActive())
            continue;
        hasActiveEdges_ = true;
        const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(sc.tap));
        switch (sc.kind)
        {
        case model::BusKind::Track:
            subscribedTrackMask_ = static_cast<std::uint16_t>(subscribedTrackMask_ | (1u << sc.index));
            subscribedTrackTaps_[sc.index] = static_cast<std::uint8_t>(subscribedTrackTaps_[sc.index] | tapBit);
            break;
        case model::BusKind::Rack:
            subscribedRackMask_ = static_cast<std::uint16_t>(subscribedRackMask_ | (1u << sc.index));
            subscribedRackTaps_[sc.index] = static_cast<std::uint8_t>(subscribedRackTaps_[sc.index] | tapBit);
            break;
        case model::BusKind::Send:
            subscribedSend_ = true;
            subscribedSendTaps_ = static_cast<std::uint8_t>(subscribedSendTaps_ | tapBit);
            break;
        case model::BusKind::Master:
            subscribedMaster_ = true;
            subscribedMasterTaps_ = static_cast<std::uint8_t>(subscribedMasterTaps_ | tapBit);
            break;
        case model::BusKind::None:
            break;
        }

        if (s < kInsertSlots)
        {
            const int dstTrack = s / kInsertUnits;
            if (sc.kind == model::BusKind::Track)
            {
                if (static_cast<int>(sc.index) == dstTrack)
                    usePrevBlock_[static_cast<std::size_t>(s)] = true;
                else
                    trackDeps[static_cast<std::size_t>(dstTrack)] =
                        static_cast<std::uint16_t>(trackDeps[static_cast<std::size_t>(dstTrack)] | (1u << sc.index));
            }
            else
            {
                usePrevBlock_[static_cast<std::size_t>(s)] = true; // upstream Tier B/C -> Tier A uses N-1
            }
        }
        else if (s < kSendSlotBase)
        {
            const int dstRack = (s - kRackSlotBase) / kRackUnits;
            if (sc.kind == model::BusKind::Rack)
            {
                if (static_cast<int>(sc.index) == dstRack)
                    usePrevBlock_[static_cast<std::size_t>(s)] = true;
                else
                    rackDeps[static_cast<std::size_t>(dstRack)] =
                        static_cast<std::uint16_t>(rackDeps[static_cast<std::size_t>(dstRack)] | (1u << sc.index));
            }
            else if (sc.kind == model::BusKind::Send || sc.kind == model::BusKind::Master)
            {
                usePrevBlock_[static_cast<std::size_t>(s)] = true; // upstream Tier C -> Tier B uses N-1
            }
        }
        else if (s < kMasterSlotBase)
        {
            // Send chain (Tier C1): Track & Rack are already finished in block N; Send/Master use N-1.
            if (sc.kind == model::BusKind::Send || sc.kind == model::BusKind::Master)
                usePrevBlock_[static_cast<std::size_t>(s)] = true;
        }
        else
        {
            // Master chain (Tier C2): Track, Rack & Send are finished in block N; Master self-key uses N-1.
            if (sc.kind == model::BusKind::Master)
                usePrevBlock_[static_cast<std::size_t>(s)] = true;
        }
    }

    sortIntraTierWaves<base::kTracks, 0, kInsertUnits>(trackDeps, sources_, model::BusKind::Track, usePrevBlock_,
                                                       trackWaves_, trackWaveCount_);
    sortIntraTierWaves<base::kRackBuses, kRackSlotBase, kRackUnits>(rackDeps, sources_, model::BusKind::Rack,
                                                                    usePrevBlock_, rackWaves_, rackWaveCount_);
}

void SidechainGraph::clear() noexcept
{
    curBank_ = 0;
    curValid_.fill(false);
    prevValid_.fill(false);
    for (auto& bank : ring_)
        for (auto& blk : bank)
            blk.clear();
}

void SidechainGraph::publishTap(int idx, const float* l, const float* r) noexcept
{
    if (idx < 0 || idx >= kTotalTaps)
        return;
    auto& dst = ring_[static_cast<std::size_t>(curBank_)][static_cast<std::size_t>(idx)];
    if (l != nullptr && r != nullptr)
    {
        std::memcpy(dst.l, l, sizeof(float) * base::kBlockFrames);
        std::memcpy(dst.r, r, sizeof(float) * base::kBlockFrames);
    }
    else
    {
        dst.clear();
    }
    curValid_[static_cast<std::size_t>(idx)] = true;
}

void SidechainGraph::publishTrackTap(int track, model::SidechainTap tap, const float* l, const float* r) noexcept
{
    if (track < 0 || track >= base::kTracks || ((subscribedTrackMask_ >> track) & 1u) == 0)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((subscribedTrackTaps_[static_cast<std::size_t>(track)] & tapBit) == 0)
        return;
    publishTap(tapIndex(model::BusKind::Track, track, tap), l, r);
}

void SidechainGraph::publishRackTap(int rack, model::SidechainTap tap, const float* l, const float* r) noexcept
{
    if (rack < 0 || rack >= base::kRackBuses || ((subscribedRackMask_ >> rack) & 1u) == 0)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((subscribedRackTaps_[static_cast<std::size_t>(rack)] & tapBit) == 0)
        return;
    publishTap(tapIndex(model::BusKind::Rack, rack, tap), l, r);
}

void SidechainGraph::publishSendTap(model::SidechainTap tap, const float* l, const float* r) noexcept
{
    if (! subscribedSend_)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((subscribedSendTaps_ & tapBit) == 0)
        return;
    publishTap(tapIndex(model::BusKind::Send, 0, tap), l, r);
}

void SidechainGraph::publishMasterTap(model::SidechainTap tap, const float* l, const float* r) noexcept
{
    if (! subscribedMaster_)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((subscribedMasterTaps_ & tapBit) == 0)
        return;
    publishTap(tapIndex(model::BusKind::Master, 0, tap), l, r);
}

void SidechainGraph::resolveKey(int fxSlot, const float*& outL, const float*& outR) const noexcept
{
    if (fxSlot < 0 || fxSlot >= kFxSlots)
    {
        outL = outR = nullptr;
        return;
    }
    const auto& sc = sources_[static_cast<std::size_t>(fxSlot)];
    if (! sc.isActive())
    {
        outL = outR = nullptr;
        return;
    }
    const int idx = tapIndex(sc.kind, sc.index, sc.tap);
    if (idx < 0 || idx >= kTotalTaps)
    {
        outL = outR = nullptr;
        return;
    }
    if (usePrevBlock_[static_cast<std::size_t>(fxSlot)])
    {
        if (prevValid_[static_cast<std::size_t>(idx)])
        {
            const auto& blk = ring_[static_cast<std::size_t>(curBank_ ^ 1)][static_cast<std::size_t>(idx)];
            outL = blk.l;
            outR = blk.r;
        }
        else
        {
            outL = silence_.data();
            outR = silence_.data();
        }
    }
    else
    {
        if (curValid_[static_cast<std::size_t>(idx)])
        {
            const auto& blk = ring_[static_cast<std::size_t>(curBank_)][static_cast<std::size_t>(idx)];
            outL = blk.l;
            outR = blk.r;
        }
        else
        {
            outL = silence_.data();
            outR = silence_.data();
        }
    }
}
} // namespace engine::fxbank
