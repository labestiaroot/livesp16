#include "engine/fx/SidechainGraph.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace engine::fxbank
{
namespace
{
bool isValidEndpoint(const SidechainGraph::RouteEndpoint& ep) noexcept
{
    switch (ep.kind)
    {
    case model::BusKind::Track:
        return ep.rack >= 0 && ep.rack < base::kRacks && ep.track >= 0 && ep.track < base::kTracks;
    case model::BusKind::Rack:
        return ep.rack >= 0 && ep.rack < base::kRacks;
    case model::BusKind::Send:
        return ep.track >= 0 && ep.track < base::kSendBuses;
    case model::BusKind::Master:
        return true;
    case model::BusKind::None:
    default:
        return false;
    }
}

int endpointNodeId(const SidechainGraph::RouteEndpoint& ep) noexcept
{
    switch (ep.kind)
    {
    case model::BusKind::Track:
        return static_cast<int>(ep.rack) * base::kTracks + static_cast<int>(ep.track);
    case model::BusKind::Rack:
        return base::kRacks * base::kTracks + static_cast<int>(ep.rack);
    case model::BusKind::Send:
        return base::kRacks * base::kTracks + base::kRacks + static_cast<int>(ep.track);
    case model::BusKind::Master:
        return base::kRacks * base::kTracks + base::kRacks + base::kSendBuses;
    case model::BusKind::None:
    default:
        return -1;
    }
}

SidechainGraph::RouteEndpoint endpointFromSource(const model::SidechainSource& src, int defaultRack) noexcept
{
    const auto c = src.clamped();
    SidechainGraph::RouteEndpoint ep;
    ep.kind = c.kind;
    ep.tap = c.tap;
    switch (c.kind)
    {
    case model::BusKind::Track:
        ep.rack = static_cast<std::int8_t>(c.rack >= 0 ? c.rack : defaultRack);
        ep.track = static_cast<std::int8_t>(c.index);
        break;
    case model::BusKind::Rack:
        ep.rack = static_cast<std::int8_t>(c.index);
        ep.track = 0;
        break;
    case model::BusKind::Send:
        ep.rack = 0;
        ep.track = static_cast<std::int8_t>(c.index);
        break;
    case model::BusKind::Master:
    case model::BusKind::None:
    default:
        ep.rack = 0;
        ep.track = 0;
        break;
    }
    return ep;
}

template <int Count, int UnitsPerBus, typename SlotAtFn, typename SourceAtFn>
void sortWavesGeneric(std::array<std::uint16_t, Count>& deps,
                      model::BusKind sameKind,
                      SlotAtFn&& slotAt,
                      SourceAtFn&& sourceAt,
                      std::array<bool, kSparseFxSlots>& usePrevBlock,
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
            const int s = slotAt(node, u);
            if (s < 0 || s >= kSparseFxSlots)
                continue;
            const auto& sc = sourceAt(s);
            const int idx = (sameKind == model::BusKind::Track) ? static_cast<int>(sc.track) : static_cast<int>(sc.rack);
            if (sc.kind == sameKind && idx >= 0 && idx < Count && ((remaining >> idx) & 1u) != 0)
                usePrevBlock[static_cast<std::size_t>(s)] = true;
        }
        deps[static_cast<std::size_t>(node)] =
            static_cast<std::uint16_t>(deps[static_cast<std::size_t>(node)] & ~remaining);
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
    sparseMode_ = false;
    focusedRack_ = 0;
    usePrevBlock_.fill(false);
    sparseUsePrevBlock_.fill(false);
    sparseConsumers_.fill({});
    sparseSources_.fill({});
    for (auto& row : trackSourceKey_)
        row.fill(-1);
    for (int t = 0; t < base::kTracks; ++t)
        trackSourceKey_[0][static_cast<std::size_t>(t)] = static_cast<std::int8_t>(t);
    for (auto& row : fxMapCopy_)
        row.fill(-1);
    for (int t = 0; t < base::kTracks; ++t)
        fxMapCopy_[0][static_cast<std::size_t>(t)] = static_cast<std::int8_t>(t);

    subscribedTrackMask_.fill(0);
    subscribedRackMask_ = 0;
    for (auto& row : subscribedTrackTaps_)
        row.fill(0);
    subscribedRackTaps_.fill(0);
    subscribedSendTaps_.fill(0);
    subscribedMasterTaps_ = 0;
    subscribedSend_.fill(false);
    subscribedMaster_ = false;
    hasActiveEdges_ = false;
    ghostKeyMask_.fill(0);
    ghostKeyRacksMask_ = 0;

    std::array<std::uint16_t, base::kTracks> trackDeps {};
    std::array<std::uint16_t, base::kRackBuses> rackDeps {};

    for (int s = 0; s < kFxSlots; ++s)
    {
        const auto sc = sources[static_cast<std::size_t>(s)].clamped();
        sources_[static_cast<std::size_t>(s)] = sc;

        RouteEndpoint dstEp;
        if (s < kInsertSlots)
            dstEp = {model::BusKind::Track, 0, static_cast<std::int8_t>(s / kInsertUnits), model::SidechainTap::PostFader};
        else if (s < kSendASlotBase)
            dstEp = {model::BusKind::Rack, static_cast<std::int8_t>((s - kRackSlotBase) / kRackUnits), 0,
                     model::SidechainTap::PostFader};
        else if (s < kSendBSlotBase)
            dstEp = {model::BusKind::Send, 0, 0, model::SidechainTap::PostFader};
        else if (s < kMasterSlotBase)
            dstEp = {model::BusKind::Send, 0, 1, model::SidechainTap::PostFader};
        else
            dstEp = {model::BusKind::Master, 0, 0, model::SidechainTap::PostFader};

        sparseConsumers_[static_cast<std::size_t>(s)] = dstEp;
        const RouteEndpoint srcEp = endpointFromSource(sc, 0);
        sparseSources_[static_cast<std::size_t>(s)] = srcEp;

        if (! sc.isActive())
            continue;
        hasActiveEdges_ = true;
        const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(sc.tap));
        switch (sc.kind)
        {
        case model::BusKind::Track:
        {
            const auto sr = static_cast<std::size_t>(srcEp.rack);
            const auto st = static_cast<std::size_t>(srcEp.track);
            subscribedTrackMask_[sr] = static_cast<std::uint16_t>(subscribedTrackMask_[sr] | (1u << st));
            subscribedTrackTaps_[sr][st] = static_cast<std::uint8_t>(subscribedTrackTaps_[sr][st] | tapBit);
            if (sc.tap == model::SidechainTap::PreFader || sc.tap == model::SidechainTap::PostInsert)
            {
                ghostKeyMask_[sr] = static_cast<std::uint16_t>(ghostKeyMask_[sr] | (1u << st));
                ghostKeyRacksMask_ = static_cast<std::uint16_t>(ghostKeyRacksMask_ | (1u << sr));
            }
            break;
        }
        case model::BusKind::Rack:
            subscribedRackMask_ = static_cast<std::uint16_t>(subscribedRackMask_ | (1u << sc.index));
            subscribedRackTaps_[sc.index] = static_cast<std::uint8_t>(subscribedRackTaps_[sc.index] | tapBit);
            if (sc.tap == model::SidechainTap::PreFader || sc.tap == model::SidechainTap::PostInsert)
                ghostKeyRacksMask_ = static_cast<std::uint16_t>(ghostKeyRacksMask_ | (1u << sc.index));
            break;
        case model::BusKind::Send:
        {
            const auto sb = static_cast<std::size_t>(srcEp.track);
            if (sb < base::kSendBuses)
            {
                subscribedSend_[sb] = true;
                subscribedSendTaps_[sb] = static_cast<std::uint8_t>(subscribedSendTaps_[sb] | tapBit);
            }
            break;
        }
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
                if (srcEp.rack != 0 || static_cast<int>(sc.index) == dstTrack)
                    sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true;
                else
                    trackDeps[static_cast<std::size_t>(dstTrack)] =
                        static_cast<std::uint16_t>(trackDeps[static_cast<std::size_t>(dstTrack)] | (1u << sc.index));
            }
            else
            {
                sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true; // upstream Tier B/C -> Tier A uses N-1
            }
        }
        else if (s < kSendASlotBase)
        {
            const int dstRack = (s - kRackSlotBase) / kRackUnits;
            if (sc.kind == model::BusKind::Rack)
            {
                if (static_cast<int>(sc.index) == dstRack)
                    sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true;
                else
                    rackDeps[static_cast<std::size_t>(dstRack)] =
                        static_cast<std::uint16_t>(rackDeps[static_cast<std::size_t>(dstRack)] | (1u << sc.index));
            }
            else if (sc.kind == model::BusKind::Send || sc.kind == model::BusKind::Master)
            {
                sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true; // upstream Tier C -> Tier B uses N-1
            }
        }
        else if (s < kMasterSlotBase)
        {
            if ((sc.kind == model::BusKind::Send && srcEp.track >= dstEp.track) || sc.kind == model::BusKind::Master)
                sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true;
        }
        else
        {
            if (sc.kind == model::BusKind::Master)
                sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true;
        }
    }

    sortWavesGeneric<base::kTracks, kInsertUnits>(
        trackDeps, model::BusKind::Track, [](int t, int u) noexcept { return insertSlot(t, u); },
        [this](int s) noexcept -> const RouteEndpoint& { return sparseSources_[static_cast<std::size_t>(s)]; },
        sparseUsePrevBlock_, trackWaves_, trackWaveCount_);
    sortWavesGeneric<base::kRackBuses, kRackUnits>(
        rackDeps, model::BusKind::Rack, [](int r, int u) noexcept { return rackSlot(r, u); },
        [this](int s) noexcept -> const RouteEndpoint& { return sparseSources_[static_cast<std::size_t>(s)]; },
        sparseUsePrevBlock_, rackWaves_, rackWaveCount_);

    for (int s = 0; s < kFxSlots; ++s)
        usePrevBlock_[static_cast<std::size_t>(s)] = sparseUsePrevBlock_[static_cast<std::size_t>(s)];
}

void SidechainGraph::compileSparse(const std::array<model::SidechainSource, kSparseFxSlots>& sources,
                                   const std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>& fxMap,
                                   int focusedRack) noexcept
{
    std::array<RouteEndpoint, kSparseFxSlots> eps {};
    std::array<int, kMaxTrackChains> chainRack {};
    chainRack.fill(0);
    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int c = fxMap[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)];
            if (c >= 0 && c < kMaxTrackChains)
                chainRack[static_cast<std::size_t>(c)] = r;
        }

    for (int s = 0; s < kSparseFxSlots; ++s)
    {
        int defaultRack = focusedRack & (base::kRacks - 1);
        if (s < kSparseInsertSlots)
            defaultRack = chainRack[static_cast<std::size_t>(s / kInsertUnits)];
        else if (s < kSparseSendASlotBase)
            defaultRack = (s - kSparseRackSlotBase) / kRackUnits;
        eps[static_cast<std::size_t>(s)] = endpointFromSource(sources[static_cast<std::size_t>(s)], defaultRack);
    }
    compileSparse(eps, fxMap, focusedRack);
}

void SidechainGraph::compileSparse(const std::array<RouteEndpoint, kSparseFxSlots>& sources,
                                   const std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>& fxMap,
                                   int focusedRack) noexcept
{
    sparseMode_ = true;
    focusedRack_ = focusedRack & (base::kRacks - 1);
    fxMapCopy_ = fxMap;

    std::array<std::int8_t, kMaxTrackChains> chainRack {};
    std::array<std::int8_t, kMaxTrackChains> chainTrack {};
    chainRack.fill(-1);
    chainTrack.fill(-1);
    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int c = fxMap[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)];
            if (c >= 0 && c < kMaxTrackChains)
            {
                chainRack[static_cast<std::size_t>(c)] = static_cast<std::int8_t>(r);
                chainTrack[static_cast<std::size_t>(c)] = static_cast<std::int8_t>(t);
            }
        }

    for (int s = 0; s < kSparseFxSlots; ++s)
    {
        RouteEndpoint dstEp;
        if (s < kSparseInsertSlots)
        {
            const int c = s / kInsertUnits;
            if (chainRack[static_cast<std::size_t>(c)] >= 0)
                dstEp = {model::BusKind::Track, chainRack[static_cast<std::size_t>(c)],
                         chainTrack[static_cast<std::size_t>(c)], model::SidechainTap::PostFader};
        }
        else if (s < kSparseSendASlotBase)
        {
            dstEp = {model::BusKind::Rack, static_cast<std::int8_t>((s - kSparseRackSlotBase) / kRackUnits), 0,
                     model::SidechainTap::PostFader};
        }
        else if (s < kSparseSendBSlotBase)
        {
            dstEp = {model::BusKind::Send, 0, 0, model::SidechainTap::PostFader};
        }
        else if (s < kSparseMasterSlotBase)
        {
            dstEp = {model::BusKind::Send, 0, 1, model::SidechainTap::PostFader};
        }
        else
        {
            dstEp = {model::BusKind::Master, 0, 0, model::SidechainTap::PostFader};
        }
        sparseConsumers_[static_cast<std::size_t>(s)] = dstEp;
        sparseSources_[static_cast<std::size_t>(s)] = sources[static_cast<std::size_t>(s)];
    }

    rebuildSparseDerived();
}

void SidechainGraph::rebuildSparseDerived() noexcept
{
    sparseUsePrevBlock_.fill(false);
    usePrevBlock_.fill(false);
    for (auto& row : trackSourceKey_)
        row.fill(-1);

    std::uint64_t usedKeysMask = 0;
    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int c = fxMapCopy_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)];
            if (c >= 0 && c < kTrackKeys)
            {
                trackSourceKey_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)] = static_cast<std::int8_t>(c);
                usedKeysMask |= (std::uint64_t {1} << c);
            }
        }

    subscribedTrackMask_.fill(0);
    subscribedRackMask_ = 0;
    for (auto& row : subscribedTrackTaps_)
        row.fill(0);
    subscribedRackTaps_.fill(0);
    subscribedSendTaps_.fill(0);
    subscribedMasterTaps_ = 0;
    subscribedSend_.fill(false);
    subscribedMaster_ = false;
    hasActiveEdges_ = false;
    ghostKeyMask_.fill(0);
    ghostKeyRacksMask_ = 0;

    std::array<std::uint16_t, base::kTracks> focusedTrackDeps {};
    std::array<std::uint16_t, base::kRackBuses> rackDeps {};

    for (int s = 0; s < kSparseFxSlots; ++s)
    {
        const auto& dst = sparseConsumers_[static_cast<std::size_t>(s)];
        const auto& sc = sparseSources_[static_cast<std::size_t>(s)];
        if (! dst.isActive() || ! isValidEndpoint(sc))
            continue;
        hasActiveEdges_ = true;

        const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(sc.tap));
        switch (sc.kind)
        {
        case model::BusKind::Track:
        {
            const auto r = static_cast<std::size_t>(sc.rack);
            const auto t = static_cast<std::size_t>(sc.track);
            subscribedTrackMask_[r] = static_cast<std::uint16_t>(subscribedTrackMask_[r] | (1u << t));
            subscribedTrackTaps_[r][t] = static_cast<std::uint8_t>(subscribedTrackTaps_[r][t] | tapBit);
            if (trackSourceKey_[r][t] < 0 && usedKeysMask != ~std::uint64_t {0})
            {
                const int key = std::countr_one(usedKeysMask);
                usedKeysMask |= (std::uint64_t {1} << key);
                trackSourceKey_[r][t] = static_cast<std::int8_t>(key);
            }
            if (sc.tap == model::SidechainTap::PreFader || sc.tap == model::SidechainTap::PostInsert)
            {
                ghostKeyMask_[r] = static_cast<std::uint16_t>(ghostKeyMask_[r] | (1u << t));
                ghostKeyRacksMask_ = static_cast<std::uint16_t>(ghostKeyRacksMask_ | (1u << r));
            }
            break;
        }
        case model::BusKind::Rack:
            subscribedRackMask_ = static_cast<std::uint16_t>(subscribedRackMask_ | (1u << sc.rack));
            subscribedRackTaps_[static_cast<std::size_t>(sc.rack)] =
                static_cast<std::uint8_t>(subscribedRackTaps_[static_cast<std::size_t>(sc.rack)] | tapBit);
            if (sc.tap == model::SidechainTap::PreFader || sc.tap == model::SidechainTap::PostInsert)
                ghostKeyRacksMask_ = static_cast<std::uint16_t>(ghostKeyRacksMask_ | (1u << sc.rack));
            break;
        case model::BusKind::Send:
        {
            const auto sb = static_cast<std::size_t>(sc.track);
            if (sb < base::kSendBuses)
            {
                subscribedSend_[sb] = true;
                subscribedSendTaps_[sb] = static_cast<std::uint8_t>(subscribedSendTaps_[sb] | tapBit);
            }
            break;
        }
        case model::BusKind::Master:
            subscribedMaster_ = true;
            subscribedMasterTaps_ = static_cast<std::uint8_t>(subscribedMasterTaps_ | tapBit);
            break;
        case model::BusKind::None:
            break;
        }

        if (s < kSparseInsertSlots)
        {
            if (sc.kind == model::BusKind::Track)
            {
                if (sc.rack == dst.rack && sc.track == dst.track)
                    sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true;
                else if (sc.rack == dst.rack && static_cast<int>(dst.rack) == focusedRack_)
                    focusedTrackDeps[static_cast<std::size_t>(dst.track)] = static_cast<std::uint16_t>(
                        focusedTrackDeps[static_cast<std::size_t>(dst.track)] | (1u << sc.track));
                else
                    sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true; // cross-rack Stage A edges use N-1 safely
            }
            else
            {
                sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true; // upstream Tier B/C -> Tier A uses N-1
            }
        }
        else if (s < kSparseSendASlotBase)
        {
            const int dstRack = (s - kSparseRackSlotBase) / kRackUnits;
            if (sc.kind == model::BusKind::Rack)
            {
                if (static_cast<int>(sc.rack) == dstRack)
                    sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true;
                else
                    rackDeps[static_cast<std::size_t>(dstRack)] =
                        static_cast<std::uint16_t>(rackDeps[static_cast<std::size_t>(dstRack)] | (1u << sc.rack));
            }
            else if (sc.kind == model::BusKind::Send || sc.kind == model::BusKind::Master)
            {
                sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true;
            }
        }
        else if (s < kSparseMasterSlotBase)
        {
            if ((sc.kind == model::BusKind::Send && sc.track >= dst.track) || sc.kind == model::BusKind::Master)
                sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true;
        }
        else
        {
            if (sc.kind == model::BusKind::Master)
                sparseUsePrevBlock_[static_cast<std::size_t>(s)] = true;
        }
    }

    sortWavesGeneric<base::kTracks, kInsertUnits>(
        focusedTrackDeps, model::BusKind::Track,
        [this](int t, int u) noexcept
        {
            const int c = fxMapCopy_[static_cast<std::size_t>(focusedRack_)][static_cast<std::size_t>(t)];
            return c >= 0 ? sparseInsertSlot(c, u) : -1;
        },
        [this](int s) noexcept -> const RouteEndpoint& { return sparseSources_[static_cast<std::size_t>(s)]; },
        sparseUsePrevBlock_, trackWaves_, trackWaveCount_);
    sortWavesGeneric<base::kRackBuses, kRackUnits>(
        rackDeps, model::BusKind::Rack, [](int r, int u) noexcept { return sparseRackSlot(r, u); },
        [this](int s) noexcept -> const RouteEndpoint& { return sparseSources_[static_cast<std::size_t>(s)]; },
        sparseUsePrevBlock_, rackWaves_, rackWaveCount_);

    // Mirror logical indices 0..169 for compatibility callers inspecting usePrevBlock_.
    for (int t = 0; t < base::kTracks; ++t)
    {
        const int c = fxMapCopy_[static_cast<std::size_t>(focusedRack_)][static_cast<std::size_t>(t)];
        for (int u = 0; u < kInsertUnits; ++u)
        {
            const int ls = insertSlot(t, u);
            usePrevBlock_[static_cast<std::size_t>(ls)] =
                c >= 0 ? sparseUsePrevBlock_[static_cast<std::size_t>(sparseInsertSlot(c, u))] : false;
        }
    }
    for (int r = 0; r < base::kRackBuses; ++r)
        for (int u = 0; u < kRackUnits; ++u)
            usePrevBlock_[static_cast<std::size_t>(rackSlot(r, u))] =
                sparseUsePrevBlock_[static_cast<std::size_t>(sparseRackSlot(r, u))];
    for (int bus = 0; bus < base::kSendBuses; ++bus)
        for (int u = 0; u < kSendUnits; ++u)
            usePrevBlock_[static_cast<std::size_t>(sendBusSlot(bus, u))] =
                sparseUsePrevBlock_[static_cast<std::size_t>(sparseSendBusSlot(bus, u))];
    for (int u = 0; u < kMasterUnits; ++u)
        usePrevBlock_[static_cast<std::size_t>(masterSlot(u))] =
            sparseUsePrevBlock_[static_cast<std::size_t>(sparseMasterSlot(u))];
}

bool SidechainGraph::wouldCreateCycle(const RouteEndpoint& consumer, const RouteEndpoint& source) const noexcept
{
    if (! source.isActive())
        return false;
    const int dstNode = endpointNodeId(consumer);
    const int srcNode = endpointNodeId(source);
    if (dstNode < 0 || srcNode < 0)
        return false;
    if (dstNode == srcNode)
        return true; // direct self-cycle A -> A

    std::array<std::uint64_t, (kLogicalNodes + 63) / 64> visited {};
    std::array<std::uint16_t, kLogicalNodes> stack {};
    int top = 0;

    const auto markVisited = [&visited](int node) noexcept
    {
        const auto w = static_cast<std::size_t>(node >> 6);
        const std::uint64_t bit = std::uint64_t {1} << (node & 63);
        const bool was = (visited[w] & bit) != 0;
        visited[w] |= bit;
        return ! was;
    };

    markVisited(srcNode);
    stack[static_cast<std::size_t>(top++)] = static_cast<std::uint16_t>(srcNode);

    const int limit = sparseMode_ ? kSparseFxSlots : kFxSlots;
    while (top > 0)
    {
        const int cur = stack[static_cast<std::size_t>(--top)];
        for (int s = 0; s < limit; ++s)
        {
            const auto& edgeConsumer = sparseConsumers_[static_cast<std::size_t>(s)];
            const auto& edgeSource = sparseSources_[static_cast<std::size_t>(s)];
            if (! edgeConsumer.isActive() || ! edgeSource.isActive())
                continue;
            if (endpointNodeId(edgeConsumer) != cur)
                continue;
            const int next = endpointNodeId(edgeSource);
            if (next < 0)
                continue;
            if (next == dstNode)
                return true;
            if (markVisited(next) && top < kLogicalNodes)
                stack[static_cast<std::size_t>(top++)] = static_cast<std::uint16_t>(next);
        }
    }
    return false;
}

bool SidechainGraph::validateRoute(const RouteEndpoint& consumer, const RouteEndpoint& source) const noexcept
{
    if (! isValidEndpoint(consumer))
        return false;
    if (! source.isActive())
        return true;
    if (! isValidEndpoint(source))
        return false;
    return ! wouldCreateCycle(consumer, source);
}

bool SidechainGraph::wouldCreateCycle(int logicalSlot, model::SidechainSource src) const noexcept
{
    if (logicalSlot < 0 || logicalSlot >= kFxSlots)
        return false;
    RouteEndpoint consumer;
    if (logicalSlot < kInsertSlots)
        consumer = {model::BusKind::Track, static_cast<std::int8_t>(focusedRack_),
                    static_cast<std::int8_t>(logicalSlot / kInsertUnits), model::SidechainTap::PostFader};
    else if (logicalSlot < kSendASlotBase)
        consumer = {model::BusKind::Rack, static_cast<std::int8_t>((logicalSlot - kRackSlotBase) / kRackUnits), 0,
                    model::SidechainTap::PostFader};
    else if (logicalSlot < kSendBSlotBase)
        consumer = {model::BusKind::Send, 0, 0, model::SidechainTap::PostFader};
    else if (logicalSlot < kMasterSlotBase)
        consumer = {model::BusKind::Send, 0, 1, model::SidechainTap::PostFader};
    else
        consumer = {model::BusKind::Master, 0, 0, model::SidechainTap::PostFader};
    return wouldCreateCycle(consumer, endpointFromSource(src, focusedRack_));
}

bool SidechainGraph::validateRoute(int logicalSlot, model::SidechainSource src) const noexcept
{
    if (logicalSlot < 0 || logicalSlot >= kFxSlots)
        return false;
    if (! src.isActive())
        return true;
    return ! wouldCreateCycle(logicalSlot, src);
}

bool SidechainGraph::setRoute(int physicalSlot, const RouteEndpoint& consumer, const RouteEndpoint& source) noexcept
{
    if (physicalSlot < 0 || physicalSlot >= kSparseFxSlots)
        return false;
    if (! validateRoute(consumer, source))
        return false;
    sparseMode_ = true;
    sparseConsumers_[static_cast<std::size_t>(physicalSlot)] = consumer;
    sparseSources_[static_cast<std::size_t>(physicalSlot)] = source;
    rebuildSparseDerived();
    return true;
}

void SidechainGraph::setMutedMask(std::uint16_t mutedRacksMask,
                                  const std::array<std::uint16_t, base::kRacks>& mutedTracksMask) noexcept
{
    mutedRacksMask_ = mutedRacksMask;
    mutedTracksMask_ = mutedTracksMask;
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

int SidechainGraph::tapIndexForEndpoint(const RouteEndpoint& ep) const noexcept
{
    if (! isValidEndpoint(ep))
        return -1;
    switch (ep.kind)
    {
    case model::BusKind::Track:
    {
        const int key = trackSourceKey_[static_cast<std::size_t>(ep.rack)][static_cast<std::size_t>(ep.track)];
        return busKeyTapIndex(key, ep.tap);
    }
    case model::BusKind::Rack:
        return busKeyTapIndex(rackKey(ep.rack), ep.tap);
    case model::BusKind::Send:
        return busKeyTapIndex(sendKey(ep.track), ep.tap);
    case model::BusKind::Master:
        return busKeyTapIndex(masterKey(), ep.tap);
    case model::BusKind::None:
    default:
        return -1;
    }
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
    publishTrackTap(focusedRack_, track, tap, l, r);
}

void SidechainGraph::publishTrackTap(int rack, int track, model::SidechainTap tap, const float* l,
                                     const float* r) noexcept
{
    if (rack < 0 || rack >= base::kRacks || track < 0 || track >= base::kTracks)
        return;
    const auto rIdx = static_cast<std::size_t>(rack);
    if (((subscribedTrackMask_[rIdx] >> track) & 1u) == 0)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((subscribedTrackTaps_[rIdx][static_cast<std::size_t>(track)] & tapBit) == 0)
        return;
    const int key = trackSourceKey_[rIdx][static_cast<std::size_t>(track)];
    if (key < 0)
        return;
    publishTap(busKeyTapIndex(key, tap), l, r);
}

void SidechainGraph::publishChainTap(int chainIdx, model::SidechainTap tap, const float* l, const float* r) noexcept
{
    const int key = trackKey(chainIdx);
    if (key < 0)
        return;
    publishTap(busKeyTapIndex(key, tap), l, r);
}

void SidechainGraph::publishRackTap(int rack, model::SidechainTap tap, const float* l, const float* r) noexcept
{
    if (rack < 0 || rack >= base::kRackBuses || ((subscribedRackMask_ >> rack) & 1u) == 0)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((subscribedRackTaps_[static_cast<std::size_t>(rack)] & tapBit) == 0)
        return;
    publishTap(busKeyTapIndex(rackKey(rack), tap), l, r);
}

void SidechainGraph::publishSendTap(int bus, model::SidechainTap tap, const float* l, const float* r) noexcept
{
    if (bus < 0 || bus >= base::kSendBuses || ! subscribedSend_[static_cast<std::size_t>(bus)])
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((subscribedSendTaps_[static_cast<std::size_t>(bus)] & tapBit) == 0)
        return;
    publishTap(busKeyTapIndex(sendKey(bus), tap), l, r);
}

void SidechainGraph::publishMasterTap(model::SidechainTap tap, const float* l, const float* r) noexcept
{
    if (! subscribedMaster_)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((subscribedMasterTaps_ & tapBit) == 0)
        return;
    publishTap(busKeyTapIndex(masterKey(), tap), l, r);
}

bool SidechainGraph::isSourceMuted(const RouteEndpoint& ep) const noexcept
{
    if (ep.tap != model::SidechainTap::PostFader)
        return false;
    if (ep.kind == model::BusKind::Rack)
        return ep.rack >= 0 && ep.rack < base::kRacks && ((mutedRacksMask_ >> ep.rack) & 1u) != 0;
    if (ep.kind == model::BusKind::Track)
        return ep.rack >= 0 && ep.rack < base::kRacks && ep.track >= 0 && ep.track < base::kTracks &&
               (((mutedRacksMask_ >> ep.rack) & 1u) != 0 ||
                ((mutedTracksMask_[static_cast<std::size_t>(ep.rack)] >> ep.track) & 1u) != 0);
    return false;
}

void SidechainGraph::resolveEndpoint(const RouteEndpoint& ep, bool prevBlock, const float*& outL,
                                     const float*& outR) const noexcept
{
    if (! ep.isActive())
    {
        outL = outR = nullptr;
        return;
    }
    if (isSourceMuted(ep))
    {
        outL = silence_.data();
        outR = silence_.data();
        return;
    }
    const int idx = tapIndexForEndpoint(ep);
    if (idx < 0 || idx >= kTotalTaps)
    {
        outL = silence_.data();
        outR = silence_.data();
        return;
    }
    if (prevBlock)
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

void SidechainGraph::resolveKey(int fxSlot, const float*& outL, const float*& outR) const noexcept
{
    if (fxSlot < 0 || fxSlot >= kFxSlots)
    {
        outL = outR = nullptr;
        return;
    }
    if (! sparseMode_)
    {
        resolveEndpoint(sparseSources_[static_cast<std::size_t>(fxSlot)],
                        sparseUsePrevBlock_[static_cast<std::size_t>(fxSlot)], outL, outR);
        return;
    }
    int p = -1;
    if (fxSlot < kInsertSlots)
    {
        const int t = fxSlot / kInsertUnits;
        const int u = fxSlot % kInsertUnits;
        const int c = fxMapCopy_[static_cast<std::size_t>(focusedRack_)][static_cast<std::size_t>(t)];
        p = c >= 0 ? sparseInsertSlot(c, u) : -1;
    }
    else if (fxSlot < kSendASlotBase)
    {
        p = kSparseRackSlotBase + (fxSlot - kRackSlotBase);
    }
    else if (fxSlot < kMasterSlotBase)
    {
        p = kSparseSendASlotBase + (fxSlot - kSendASlotBase);
    }
    else
    {
        p = kSparseMasterSlotBase + (fxSlot - kMasterSlotBase);
    }
    resolveKeySparse(p, outL, outR);
}

void SidechainGraph::resolveKeySparse(int physicalSlot, const float*& outL, const float*& outR) const noexcept
{
    if (physicalSlot < 0 || physicalSlot >= kSparseFxSlots)
    {
        outL = outR = nullptr;
        return;
    }
    resolveEndpoint(sparseSources_[static_cast<std::size_t>(physicalSlot)],
                    sparseUsePrevBlock_[static_cast<std::size_t>(physicalSlot)], outL, outR);
}
} // namespace engine::fxbank
