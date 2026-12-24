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

bool matchesPhysicalSlot(int physicalSlot, const SidechainGraph::RouteEndpoint& consumer) noexcept
{
    if (physicalSlot < 0 || physicalSlot >= kSparseFxSlots)
        return false;
    if (physicalSlot < kSparseInsertSlots)
        return consumer.kind == model::BusKind::Track;
    if (physicalSlot < kSparseSendASlotBase)
        return consumer.kind == model::BusKind::Rack &&
               static_cast<int>(consumer.rack) == (physicalSlot - kSparseRackSlotBase) / kRackUnits;
    if (physicalSlot < kSparseSendBSlotBase)
        return consumer.kind == model::BusKind::Send && consumer.track == 0;
    if (physicalSlot < kSparseMasterSlotBase)
        return consumer.kind == model::BusKind::Send && consumer.track == 1;
    return consumer.kind == model::BusKind::Master;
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
void sortWavesGeneric(std::array<std::uint16_t, Count>& deps, model::BusKind sameKind, SlotAtFn&& slotAt,
                      SourceAtFn&& sourceAt, std::array<bool, kSparseFxSlots>& usePrevBlock,
                      std::array<std::uint16_t, Count>& outWaves, int& outWaveCount) noexcept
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
            const int idx =
                (sameKind == model::BusKind::Track) ? static_cast<int>(sc.track) : static_cast<int>(sc.rack);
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
    std::array<model::SidechainSource, kFxSlots> sources{};
    for (int s = 0; s < kFxSlots; ++s)
        sources[static_cast<std::size_t>(s)] = state.slot[static_cast<std::size_t>(s)].sidechain;
    compile(sources);
}

void SidechainGraph::compile(const std::array<model::SidechainSource, kFxSlots>& sources) noexcept
{
    const std::uint8_t cur = activeIdx_.load(std::memory_order_relaxed) & 1u;
    const std::uint8_t next = static_cast<std::uint8_t>(cur ^ 1u);
    Compiled& dst = compiled_[next];
    dst = Compiled{};
    dst.sparseMode = false;
    focusedRack_ = 0;
    for (auto& row : dst.trackSourceKey)
        row.fill(-1);
    for (int t = 0; t < base::kTracks; ++t)
        dst.trackSourceKey[0][static_cast<std::size_t>(t)] = static_cast<std::int8_t>(t);
    for (auto& row : dst.fxMapCopy)
        row.fill(-1);
    for (int t = 0; t < base::kTracks; ++t)
        dst.fxMapCopy[0][static_cast<std::size_t>(t)] = static_cast<std::int8_t>(t);

    std::array<std::uint16_t, base::kTracks> trackDeps{};
    std::array<std::uint16_t, base::kRackBuses> rackDeps{};

    for (int s = 0; s < kFxSlots; ++s)
    {
        const auto sc = sources[static_cast<std::size_t>(s)].clamped();
        dst.sources[static_cast<std::size_t>(s)] = sc;

        RouteEndpoint dstEp;
        if (s < kInsertSlots)
            dstEp = {model::BusKind::Track, 0, static_cast<std::int8_t>(s / kInsertUnits),
                     model::SidechainTap::PostFader};
        else if (s < kSendASlotBase)
            dstEp = {model::BusKind::Rack, static_cast<std::int8_t>((s - kRackSlotBase) / kRackUnits), 0,
                     model::SidechainTap::PostFader};
        else if (s < kSendBSlotBase)
            dstEp = {model::BusKind::Send, 0, 0, model::SidechainTap::PostFader};
        else if (s < kMasterSlotBase)
            dstEp = {model::BusKind::Send, 0, 1, model::SidechainTap::PostFader};
        else
            dstEp = {model::BusKind::Master, 0, 0, model::SidechainTap::PostFader};

        dst.sparseConsumers[static_cast<std::size_t>(s)] = dstEp;
        const RouteEndpoint srcEp = endpointFromSource(sc, 0);
        dst.sparseSources[static_cast<std::size_t>(s)] = srcEp;

        if (! sc.isActive())
            continue;
        dst.hasActiveEdges = true;
        const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(sc.tap));
        switch (sc.kind)
        {
        case model::BusKind::Track:
        {
            const auto sr = static_cast<std::size_t>(srcEp.rack);
            const auto st = static_cast<std::size_t>(srcEp.track);
            dst.subscribedTrackMask[sr] = static_cast<std::uint16_t>(dst.subscribedTrackMask[sr] | (1u << st));
            dst.subscribedTrackTaps[sr][st] = static_cast<std::uint8_t>(dst.subscribedTrackTaps[sr][st] | tapBit);
            if (sc.tap == model::SidechainTap::PreFader || sc.tap == model::SidechainTap::PostInsert)
            {
                dst.ghostKeyMask[sr] = static_cast<std::uint16_t>(dst.ghostKeyMask[sr] | (1u << st));
                dst.ghostKeyRacksMask = static_cast<std::uint16_t>(dst.ghostKeyRacksMask | (1u << sr));
            }
            break;
        }
        case model::BusKind::Rack:
            dst.subscribedRackMask = static_cast<std::uint16_t>(dst.subscribedRackMask | (1u << sc.index));
            dst.subscribedRackTaps[sc.index] = static_cast<std::uint8_t>(dst.subscribedRackTaps[sc.index] | tapBit);
            if (sc.tap == model::SidechainTap::PreFader || sc.tap == model::SidechainTap::PostInsert)
                dst.ghostKeyRacksMask = static_cast<std::uint16_t>(dst.ghostKeyRacksMask | (1u << sc.index));
            break;
        case model::BusKind::Send:
        {
            const auto sb = static_cast<std::size_t>(srcEp.track);
            if (sb < base::kSendBuses)
            {
                dst.subscribedSend[sb] = true;
                dst.subscribedSendTaps[sb] = static_cast<std::uint8_t>(dst.subscribedSendTaps[sb] | tapBit);
            }
            break;
        }
        case model::BusKind::Master:
            dst.subscribedMaster = true;
            dst.subscribedMasterTaps = static_cast<std::uint8_t>(dst.subscribedMasterTaps | tapBit);
            break;
        case model::BusKind::None:
            break;
        }

        if (s < kInsertSlots)
        {
            const int dstTrack = s / kInsertUnits;
            if (sc.kind == model::BusKind::Track)
            {
                if (srcEp.rack != dstEp.rack || static_cast<int>(sc.index) == dstTrack)
                    dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true;
                else
                    trackDeps[static_cast<std::size_t>(dstTrack)] =
                        static_cast<std::uint16_t>(trackDeps[static_cast<std::size_t>(dstTrack)] | (1u << sc.index));
            }
            else
            {
                dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true; // upstream Tier B/C -> Tier A uses N-1
            }
        }
        else if (s < kSendASlotBase)
        {
            const int dstRack = (s - kRackSlotBase) / kRackUnits;
            if (sc.kind == model::BusKind::Rack)
            {
                if (static_cast<int>(sc.index) == dstRack)
                    dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true;
                else
                    rackDeps[static_cast<std::size_t>(dstRack)] =
                        static_cast<std::uint16_t>(rackDeps[static_cast<std::size_t>(dstRack)] | (1u << sc.index));
            }
            else if (sc.kind == model::BusKind::Send || sc.kind == model::BusKind::Master)
            {
                dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true; // upstream Tier C -> Tier B uses N-1
            }
        }
        else if (s < kMasterSlotBase)
        {
            if ((sc.kind == model::BusKind::Send && srcEp.track >= dstEp.track) || sc.kind == model::BusKind::Master)
                dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true;
        }
        else
        {
            if (sc.kind == model::BusKind::Master)
                dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true;
        }
    }

    dst.trackWaves[0].fill(0u);
    sortWavesGeneric<base::kTracks, kInsertUnits>(
        trackDeps, model::BusKind::Track, [](int t, int u) noexcept { return insertSlot(t, u); },
        [&dst](int s) noexcept -> const RouteEndpoint& { return dst.sparseSources[static_cast<std::size_t>(s)]; },
        dst.sparseUsePrevBlock, dst.trackWaves[0], dst.trackWaveCount[0]);
    for (int r = 1; r < base::kRacks; ++r)
    {
        dst.trackWaves[static_cast<std::size_t>(r)].fill(0u);
        dst.trackWaves[static_cast<std::size_t>(r)][0] = 0xFFFFu;
        dst.trackWaveCount[static_cast<std::size_t>(r)] = 1;
    }
    dst.rackWaves.fill(0u);
    sortWavesGeneric<base::kRackBuses, kRackUnits>(
        rackDeps, model::BusKind::Rack, [](int r, int u) noexcept { return rackSlot(r, u); },
        [&dst](int s) noexcept -> const RouteEndpoint& { return dst.sparseSources[static_cast<std::size_t>(s)]; },
        dst.sparseUsePrevBlock, dst.rackWaves, dst.rackWaveCount);

    for (int s = 0; s < kFxSlots; ++s)
        dst.usePrevBlock[static_cast<std::size_t>(s)] = dst.sparseUsePrevBlock[static_cast<std::size_t>(s)];

    activeIdx_.store(next, std::memory_order_release);
    compileCount_.fetch_add(1u, std::memory_order_release);
}

void SidechainGraph::compileSparse(const std::array<model::SidechainSource, kSparseFxSlots>& sources,
                                   const std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>& fxMap,
                                   int focusedRack) noexcept
{
    std::array<RouteEndpoint, kSparseFxSlots> eps{};
    std::array<int, kMaxTrackChains> chainRack{};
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
    const std::uint8_t cur = activeIdx_.load(std::memory_order_relaxed) & 1u;
    const std::uint8_t next = static_cast<std::uint8_t>(cur ^ 1u);
    Compiled& dst = compiled_[next];
    dst = Compiled{};
    dst.sparseMode = true;
    focusedRack_ = focusedRack & (base::kRacks - 1);
    dst.fxMapCopy = fxMap;

    std::array<std::int8_t, kMaxTrackChains> chainRack{};
    std::array<std::int8_t, kMaxTrackChains> chainTrack{};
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
        dst.sparseConsumers[static_cast<std::size_t>(s)] = dstEp;
        dst.sparseSources[static_cast<std::size_t>(s)] = sources[static_cast<std::size_t>(s)];
    }

    rebuildSparseDerived(dst);
    activeIdx_.store(next, std::memory_order_release);
    compileCount_.fetch_add(1u, std::memory_order_release);
}

void SidechainGraph::rebuildSparseDerived(Compiled& dst) const noexcept
{
    dst.sparseUsePrevBlock.fill(false);
    dst.usePrevBlock.fill(false);
    for (auto& row : dst.trackSourceKey)
        row.fill(-1);

    constexpr int kKeyWords = (kTrackKeys + 63) / 64;
    std::array<std::uint64_t, kKeyWords> usedKeysMask{};
    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int c = dst.fxMapCopy[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)];
            if (c >= 0 && c < kTrackKeys)
            {
                dst.trackSourceKey[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)] =
                    static_cast<std::int8_t>(c);
                usedKeysMask[static_cast<std::size_t>(c >> 6)] |= (std::uint64_t{1} << static_cast<unsigned>(c & 63));
            }
        }

    dst.subscribedTrackMask.fill(0);
    dst.subscribedRackMask = 0;
    for (auto& row : dst.subscribedTrackTaps)
        row.fill(0);
    dst.subscribedRackTaps.fill(0);
    dst.subscribedSendTaps.fill(0);
    dst.subscribedMasterTaps = 0;
    dst.subscribedSend.fill(false);
    dst.subscribedMaster = false;
    dst.hasActiveEdges = false;
    dst.ghostKeyMask.fill(0);
    dst.ghostKeyRacksMask = 0;

    std::array<std::array<std::uint16_t, base::kTracks>, base::kRacks> rackTrackDeps{};
    std::array<std::uint16_t, base::kRackBuses> rackDeps{};

    for (int s = 0; s < kSparseFxSlots; ++s)
    {
        const auto& consumer = dst.sparseConsumers[static_cast<std::size_t>(s)];
        const auto& sc = dst.sparseSources[static_cast<std::size_t>(s)];
        if (! isValidEndpoint(consumer) || ! isValidEndpoint(sc))
            continue;
        dst.hasActiveEdges = true;

        const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(sc.tap));
        switch (sc.kind)
        {
        case model::BusKind::Track:
        {
            const auto r = static_cast<std::size_t>(sc.rack);
            const auto t = static_cast<std::size_t>(sc.track);
            dst.subscribedTrackMask[r] = static_cast<std::uint16_t>(dst.subscribedTrackMask[r] | (1u << t));
            dst.subscribedTrackTaps[r][t] = static_cast<std::uint8_t>(dst.subscribedTrackTaps[r][t] | tapBit);
            if (dst.trackSourceKey[r][t] < 0)
            {
                for (int w = 0; w < kKeyWords; ++w)
                {
                    const std::uint64_t word = usedKeysMask[static_cast<std::size_t>(w)];
                    if (word != ~std::uint64_t{0})
                    {
                        const int bit = std::countr_one(word);
                        const int key = (w << 6) + bit;
                        if (key < kTrackKeys)
                        {
                            usedKeysMask[static_cast<std::size_t>(w)] |=
                                (std::uint64_t{1} << static_cast<unsigned>(bit));
                            dst.trackSourceKey[r][t] = static_cast<std::int8_t>(key);
                        }
                        break;
                    }
                }
            }
            if (sc.tap == model::SidechainTap::PreFader || sc.tap == model::SidechainTap::PostInsert)
            {
                dst.ghostKeyMask[r] = static_cast<std::uint16_t>(dst.ghostKeyMask[r] | (1u << t));
                dst.ghostKeyRacksMask = static_cast<std::uint16_t>(dst.ghostKeyRacksMask | (1u << r));
            }
            break;
        }
        case model::BusKind::Rack:
            dst.subscribedRackMask = static_cast<std::uint16_t>(dst.subscribedRackMask | (1u << sc.rack));
            dst.subscribedRackTaps[static_cast<std::size_t>(sc.rack)] =
                static_cast<std::uint8_t>(dst.subscribedRackTaps[static_cast<std::size_t>(sc.rack)] | tapBit);
            if (sc.tap == model::SidechainTap::PreFader || sc.tap == model::SidechainTap::PostInsert)
                dst.ghostKeyRacksMask = static_cast<std::uint16_t>(dst.ghostKeyRacksMask | (1u << sc.rack));
            break;
        case model::BusKind::Send:
        {
            const auto sb = static_cast<std::size_t>(sc.track);
            if (sb < base::kSendBuses)
            {
                dst.subscribedSend[sb] = true;
                dst.subscribedSendTaps[sb] = static_cast<std::uint8_t>(dst.subscribedSendTaps[sb] | tapBit);
            }
            break;
        }
        case model::BusKind::Master:
            dst.subscribedMaster = true;
            dst.subscribedMasterTaps = static_cast<std::uint8_t>(dst.subscribedMasterTaps | tapBit);
            break;
        case model::BusKind::None:
            break;
        }

        if (s < kSparseInsertSlots)
        {
            if (sc.kind == model::BusKind::Track)
            {
                if (sc.rack == consumer.rack && sc.track == consumer.track)
                {
                    dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true;
                }
                else if (sc.rack == consumer.rack)
                {
                    const auto cr = static_cast<std::size_t>(consumer.rack);
                    const auto ct = static_cast<std::size_t>(consumer.track);
                    rackTrackDeps[cr][ct] = static_cast<std::uint16_t>(rackTrackDeps[cr][ct] | (1u << sc.track));
                }
                else
                {
                    dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] =
                        true; // cross-rack Stage A edges use N-1 safely
                }
            }
            else
            {
                dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true; // upstream Tier B/C -> Tier A uses N-1
            }
        }
        else if (s < kSparseSendASlotBase)
        {
            const int dstRack = (s - kSparseRackSlotBase) / kRackUnits;
            if (sc.kind == model::BusKind::Rack)
            {
                if (static_cast<int>(sc.rack) == dstRack)
                    dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true;
                else
                    rackDeps[static_cast<std::size_t>(dstRack)] =
                        static_cast<std::uint16_t>(rackDeps[static_cast<std::size_t>(dstRack)] | (1u << sc.rack));
            }
            else if (sc.kind == model::BusKind::Send || sc.kind == model::BusKind::Master)
            {
                dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true;
            }
        }
        else if (s < kSparseMasterSlotBase)
        {
            if ((sc.kind == model::BusKind::Send && sc.track >= consumer.track) || sc.kind == model::BusKind::Master)
                dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true;
        }
        else
        {
            if (sc.kind == model::BusKind::Master)
                dst.sparseUsePrevBlock[static_cast<std::size_t>(s)] = true;
        }
    }

    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        bool hasDeps = false;
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (rackTrackDeps[ri][static_cast<std::size_t>(t)] != 0u)
            {
                hasDeps = true;
                break;
            }
        }
        dst.trackWaves[ri].fill(0u);
        if (! hasDeps)
        {
            dst.trackWaves[ri][0] = 0xFFFFu;
            dst.trackWaveCount[ri] = 1;
            continue;
        }
        sortWavesGeneric<base::kTracks, kInsertUnits>(
            rackTrackDeps[ri], model::BusKind::Track,
            [&dst, ri](int t, int u) noexcept
            {
                const int c = dst.fxMapCopy[ri][static_cast<std::size_t>(t)];
                return c >= 0 ? sparseInsertSlot(c, u) : -1;
            },
            [&dst](int s) noexcept -> const RouteEndpoint& { return dst.sparseSources[static_cast<std::size_t>(s)]; },
            dst.sparseUsePrevBlock, dst.trackWaves[ri], dst.trackWaveCount[ri]);
    }
    dst.rackWaves.fill(0u);
    sortWavesGeneric<base::kRackBuses, kRackUnits>(
        rackDeps, model::BusKind::Rack, [](int r, int u) noexcept { return sparseRackSlot(r, u); },
        [&dst](int s) noexcept -> const RouteEndpoint& { return dst.sparseSources[static_cast<std::size_t>(s)]; },
        dst.sparseUsePrevBlock, dst.rackWaves, dst.rackWaveCount);

    // Mirror logical indices 0..169 for compatibility callers inspecting usePrevBlock_.
    for (int t = 0; t < base::kTracks; ++t)
    {
        const int c = dst.fxMapCopy[static_cast<std::size_t>(focusedRack_)][static_cast<std::size_t>(t)];
        for (int u = 0; u < kInsertUnits; ++u)
        {
            const int ls = insertSlot(t, u);
            dst.usePrevBlock[static_cast<std::size_t>(ls)] =
                c >= 0 ? dst.sparseUsePrevBlock[static_cast<std::size_t>(sparseInsertSlot(c, u))] : false;
        }
    }
    for (int r = 0; r < base::kRackBuses; ++r)
        for (int u = 0; u < kRackUnits; ++u)
            dst.usePrevBlock[static_cast<std::size_t>(rackSlot(r, u))] =
                dst.sparseUsePrevBlock[static_cast<std::size_t>(sparseRackSlot(r, u))];
    for (int bus = 0; bus < base::kSendBuses; ++bus)
        for (int u = 0; u < kSendUnits; ++u)
            dst.usePrevBlock[static_cast<std::size_t>(sendBusSlot(bus, u))] =
                dst.sparseUsePrevBlock[static_cast<std::size_t>(sparseSendBusSlot(bus, u))];
    for (int u = 0; u < kMasterUnits; ++u)
        dst.usePrevBlock[static_cast<std::size_t>(masterSlot(u))] =
            dst.sparseUsePrevBlock[static_cast<std::size_t>(sparseMasterSlot(u))];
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

    std::array<std::uint64_t, (kLogicalNodes + 63) / 64> visited{};
    std::array<std::uint16_t, kLogicalNodes> stack{};
    int top = 0;

    const auto markVisited = [&visited](int node) noexcept
    {
        const auto w = static_cast<std::size_t>(node >> 6);
        const std::uint64_t bit = std::uint64_t{1} << (node & 63);
        const bool was = (visited[w] & bit) != 0;
        visited[w] |= bit;
        return ! was;
    };

    markVisited(srcNode);
    stack[static_cast<std::size_t>(top++)] = static_cast<std::uint16_t>(srcNode);

    const Compiled& c = active();
    const int limit = c.sparseMode ? kSparseFxSlots : kFxSlots;
    while (top > 0)
    {
        const int cur = stack[static_cast<std::size_t>(--top)];
        for (int s = 0; s < limit; ++s)
        {
            const auto& edgeConsumer = c.sparseConsumers[static_cast<std::size_t>(s)];
            const auto& edgeSource = c.sparseSources[static_cast<std::size_t>(s)];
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
    if (! matchesPhysicalSlot(physicalSlot, consumer))
        return false;
    if (! validateRoute(consumer, source))
        return false;
    const std::uint8_t cur = activeIdx_.load(std::memory_order_relaxed) & 1u;
    if (! compiled_[cur].sparseMode && compiled_[cur].hasActiveEdges)
        return false;
    const std::uint8_t next = static_cast<std::uint8_t>(cur ^ 1u);
    Compiled& dst = compiled_[next];
    dst = compiled_[cur];
    dst.sparseMode = true;
    dst.sparseConsumers[static_cast<std::size_t>(physicalSlot)] = consumer;
    dst.sparseSources[static_cast<std::size_t>(physicalSlot)] = source;
    rebuildSparseDerived(dst);
    activeIdx_.store(next, std::memory_order_release);
    compileCount_.fetch_add(1u, std::memory_order_release);
    return true;
}

void SidechainGraph::setFocusedRack(int rack) noexcept
{
    const int clamped = rack & (base::kRacks - 1);
    if (clamped == focusedRack_)
        return;
    focusedRack_ = clamped;
    const std::uint8_t cur = activeIdx_.load(std::memory_order_relaxed) & 1u;
    if (! compiled_[cur].sparseMode)
        return;
    const std::uint8_t next = static_cast<std::uint8_t>(cur ^ 1u);
    Compiled& dst = compiled_[next];
    dst = compiled_[cur];
    rebuildSparseDerived(dst);
    activeIdx_.store(next, std::memory_order_release);
    compileCount_.fetch_add(1u, std::memory_order_release);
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
    prevBlockHadEdges_ = false;
    for (auto& bank : ring_)
        for (auto& blk : bank)
            blk.clear();
}

int SidechainGraph::tapIndexForEndpoint(const Compiled& c, const RouteEndpoint& ep) noexcept
{
    if (! isValidEndpoint(ep))
        return -1;
    switch (ep.kind)
    {
    case model::BusKind::Track:
    {
        const int key = c.trackSourceKey[static_cast<std::size_t>(ep.rack)][static_cast<std::size_t>(ep.track)];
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
    const Compiled& c = active();
    const auto rIdx = static_cast<std::size_t>(rack);
    if (((c.subscribedTrackMask[rIdx] >> track) & 1u) == 0)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((c.subscribedTrackTaps[rIdx][static_cast<std::size_t>(track)] & tapBit) == 0)
        return;
    const int key = c.trackSourceKey[rIdx][static_cast<std::size_t>(track)];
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
    const Compiled& c = active();
    if (rack < 0 || rack >= base::kRackBuses || ((c.subscribedRackMask >> rack) & 1u) == 0)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((c.subscribedRackTaps[static_cast<std::size_t>(rack)] & tapBit) == 0)
        return;
    publishTap(busKeyTapIndex(rackKey(rack), tap), l, r);
}

void SidechainGraph::publishSendTap(int bus, model::SidechainTap tap, const float* l, const float* r) noexcept
{
    const Compiled& c = active();
    if (bus < 0 || bus >= base::kSendBuses || ! c.subscribedSend[static_cast<std::size_t>(bus)])
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((c.subscribedSendTaps[static_cast<std::size_t>(bus)] & tapBit) == 0)
        return;
    publishTap(busKeyTapIndex(sendKey(bus), tap), l, r);
}

void SidechainGraph::publishMasterTap(model::SidechainTap tap, const float* l, const float* r) noexcept
{
    const Compiled& c = active();
    if (! c.subscribedMaster)
        return;
    const auto tapBit = static_cast<std::uint8_t>(1u << static_cast<int>(tap));
    if ((c.subscribedMasterTaps & tapBit) == 0)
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

void SidechainGraph::resolveEndpoint(const Compiled& c, const RouteEndpoint& ep, bool prevBlock, const float*& outL,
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
    const int idx = tapIndexForEndpoint(c, ep);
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
    const Compiled& c = active();
    if (! c.sparseMode)
    {
        resolveEndpoint(c, c.sparseSources[static_cast<std::size_t>(fxSlot)],
                        c.sparseUsePrevBlock[static_cast<std::size_t>(fxSlot)], outL, outR);
        return;
    }
    int p = -1;
    if (fxSlot < kInsertSlots)
    {
        const int t = fxSlot / kInsertUnits;
        const int u = fxSlot % kInsertUnits;
        const int chain = c.fxMapCopy[static_cast<std::size_t>(focusedRack_)][static_cast<std::size_t>(t)];
        p = chain >= 0 ? sparseInsertSlot(chain, u) : -1;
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
    if (p < 0 || p >= kSparseFxSlots)
    {
        outL = outR = nullptr;
        return;
    }
    resolveEndpoint(c, c.sparseSources[static_cast<std::size_t>(p)], c.sparseUsePrevBlock[static_cast<std::size_t>(p)],
                    outL, outR);
}

void SidechainGraph::resolveKeySparse(int physicalSlot, const float*& outL, const float*& outR) const noexcept
{
    if (physicalSlot < 0 || physicalSlot >= kSparseFxSlots)
    {
        outL = outR = nullptr;
        return;
    }
    const Compiled& c = active();
    resolveEndpoint(c, c.sparseSources[static_cast<std::size_t>(physicalSlot)],
                    c.sparseUsePrevBlock[static_cast<std::size_t>(physicalSlot)], outL, outR);
}
} // namespace engine::fxbank
