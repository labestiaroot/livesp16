// Addresses of the model values the domain's edits replace (edit::SetValue / edit::Exchange accessors): each names
// its target with the structural change it is (scene / track scope, pattern), so the engine forwarder rebuilds the
// right image. Scenes, tracks and patterns 0-based. Header-only.
#pragma once

#include "edit/Commands.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace domain
{
namespace slots
{
inline model::Scene& sceneOf(model::Project& p, const edit::StructuralChange& w) noexcept
{
    return p.scenes[static_cast<std::size_t>(w.scope.scene.value() & (base::kScenes - 1))];
}
inline model::Track& trackOf(model::Project& p, const edit::StructuralChange& w) noexcept
{
    return sceneOf(p, w).tracks[static_cast<std::size_t>(w.scope.track.value() & (base::kTracks - 1))];
}
inline edit::StructuralChange trackChange(edit::Structure kind, int scene, int track) noexcept
{
    return {kind,
            base::Scope::ofTrack(base::SceneIndex{scene & (base::kScenes - 1)},
                                 base::TrackIndex{track & (base::kTracks - 1)}),
            {}};
}
inline edit::StructuralChange sceneChange(edit::Structure kind, int scene) noexcept
{
    return {kind, base::Scope::ofScene(base::SceneIndex{scene & (base::kScenes - 1)}), {}};
}
} // namespace slots

inline edit::ExchangeSlot<model::Pattern> patternValue(int scene, int pattern) noexcept
{
    return edit::patternSlot(base::SceneIndex{scene & (base::kScenes - 1)},
                             base::PatternIndex{pattern & (base::kPatterns - 1)});
}

// One effect slot: FX1 / FX2 of a track, or the scene's SEND / MASTER (FxSlot order 0–3).
inline edit::ExchangeSlot<model::EffectSlot> effectValue(int slot, int scene, int track) noexcept
{
    using W = edit::StructuralChange;
    using P = model::Project;
    switch (slot & 3)
    {
    case 0:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[0]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case 1:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[1]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case 2:
        return {[](P& p, const W&) noexcept -> model::EffectSlot& { return p.sendFx; },
                {edit::Structure::Effect, base::Scope::project(), {}}};
    default:
        return {[](P& p, const W&) noexcept -> model::EffectSlot& { return p.masterFx; },
                {edit::Structure::Effect, base::Scope::project(), {}}};
    }
}

// Unified 103-slot DeviceChain addressing (Pro Groovebox 3/3/2/2/3, ADR-TWL-02 / Dual Global Send):
//   0..47     Track(16) x 3
//   48..95    Rack(16) x 3
//   96..97    Send A x 2
//   98..99    Send B x 2
//   100..102  Master x 3
enum class ChainTarget : std::uint8_t
{
    Track = 0,
    Rack = 1,
    Send = 2,
    Master = 3
};

struct ChainAddress
{
    ChainTarget target = ChainTarget::Track;
    std::uint8_t busIndex = 0;
    std::uint8_t unitIndex = 0;
    friend constexpr bool operator==(const ChainAddress&, const ChainAddress&) = default;
};

inline constexpr int kTrackChainBase = 0;
inline constexpr int kRackChainBase = base::kTracks * base::kTrackChainMax;
inline constexpr int kSendAChainBase = kRackChainBase + base::kRackBuses * base::kRackChainMax;
inline constexpr int kSendChainBase = kSendAChainBase; // backward-compat alias
inline constexpr int kSendSlotBase = kSendAChainBase;  // backward-compat alias
inline constexpr int kSendBChainBase = kSendAChainBase + base::kSendChainMax;
inline constexpr int kMasterChainBase = kSendAChainBase + base::kSendBuses * base::kSendChainMax;
inline constexpr int kMasterSlotBase = kMasterChainBase; // backward-compat alias
inline constexpr int kTotalLogicalFxSlots = base::kTotalFxChainSlots;
inline constexpr int kLogicalSlots = base::kTotalFxChainSlots;
static_assert(kMasterChainBase + base::kMasterChainMax == base::kTotalFxChainSlots);

constexpr bool isTrackFxSlot(int slot) noexcept
{
    return slot >= kTrackChainBase && slot < kRackChainBase;
}
constexpr bool isRackBusFxSlot(int slot) noexcept
{
    return slot >= kRackChainBase && slot < kSendAChainBase;
}
constexpr bool isSendASlot(int slot) noexcept
{
    return slot >= kSendAChainBase && slot < kSendBChainBase;
}
constexpr bool isSendBSlot(int slot) noexcept
{
    return slot >= kSendBChainBase && slot < kMasterChainBase;
}
constexpr bool isSendSlot(int slot) noexcept
{
    return slot >= kSendAChainBase && slot < kMasterChainBase;
}
constexpr bool isMasterSlot(int slot) noexcept
{
    return slot >= kMasterChainBase && slot < base::kTotalFxChainSlots;
}
constexpr bool isGlobalFxSlot(int slot) noexcept
{
    return slot >= kSendAChainBase && slot < base::kTotalFxChainSlots;
}

constexpr int chainCapacity(ChainTarget target) noexcept
{
    switch (target)
    {
    case ChainTarget::Track:
        return base::kTrackChainMax;
    case ChainTarget::Rack:
        return base::kRackChainMax;
    case ChainTarget::Send:
        return base::kSendChainMax;
    case ChainTarget::Master:
        return base::kMasterChainMax;
    }
    return 0;
}

constexpr int chainBusCount(ChainTarget target) noexcept
{
    switch (target)
    {
    case ChainTarget::Track:
        return base::kTracks;
    case ChainTarget::Rack:
        return base::kRackBuses;
    case ChainTarget::Send:
        return base::kSendBuses;
    case ChainTarget::Master:
        return 1;
    }
    return 0;
}

constexpr bool isValidChainAddress(const ChainAddress& addr) noexcept
{
    const int buses = chainBusCount(addr.target);
    const int cap = chainCapacity(addr.target);
    return buses > 0 && cap > 0 && static_cast<int>(addr.busIndex) < buses && static_cast<int>(addr.unitIndex) < cap;
}

constexpr int toGlobalFxSlot(const ChainAddress& addr) noexcept
{
    if (! isValidChainAddress(addr))
        return -1;
    switch (addr.target)
    {
    case ChainTarget::Track:
        return kTrackChainBase + static_cast<int>(addr.busIndex) * base::kTrackChainMax +
               static_cast<int>(addr.unitIndex);
    case ChainTarget::Rack:
        return kRackChainBase + static_cast<int>(addr.busIndex) * base::kRackChainMax +
               static_cast<int>(addr.unitIndex);
    case ChainTarget::Send:
        return kSendAChainBase + static_cast<int>(addr.busIndex) * base::kSendChainMax +
               static_cast<int>(addr.unitIndex);
    case ChainTarget::Master:
        return kMasterChainBase + static_cast<int>(addr.unitIndex);
    }
    return -1;
}

constexpr ChainAddress fromGlobalFxSlot(int globalSlot) noexcept
{
    const int s =
        globalSlot < 0 ? 0 : (globalSlot >= base::kTotalFxChainSlots ? base::kTotalFxChainSlots - 1 : globalSlot);
    if (s < kRackChainBase)
        return {ChainTarget::Track, static_cast<std::uint8_t>(s / base::kTrackChainMax),
                static_cast<std::uint8_t>(s % base::kTrackChainMax)};
    if (s < kSendAChainBase)
    {
        const int rel = s - kRackChainBase;
        return {ChainTarget::Rack, static_cast<std::uint8_t>(rel / base::kRackChainMax),
                static_cast<std::uint8_t>(rel % base::kRackChainMax)};
    }
    if (s < kMasterChainBase)
    {
        const int rel = s - kSendAChainBase;
        return {ChainTarget::Send, static_cast<std::uint8_t>(rel / base::kSendChainMax),
                static_cast<std::uint8_t>(rel % base::kSendChainMax)};
    }
    return {ChainTarget::Master, 0, static_cast<std::uint8_t>(s - kMasterChainBase)};
}

namespace detail
{
template <int Unit> model::EffectSlot& trackChainGetter(model::Project& p, const edit::StructuralChange& w) noexcept
{
    return slots::trackOf(p, w).chainSlot(Unit);
}
template <int Bus, int Unit>
model::EffectSlot& rackChainGetter(model::Project& p, const edit::StructuralChange&) noexcept
{
    return p.scenes[static_cast<std::size_t>(Bus)].bus.chainSlot(Unit);
}
template <int Bus, int Unit>
model::EffectSlot& sendChainGetter(model::Project& p, const edit::StructuralChange&) noexcept
{
    return Bus == 0 ? p.sendChainSlot(Unit) : p.sendBChainSlot(Unit);
}
template <int Unit> model::EffectSlot& masterChainGetter(model::Project& p, const edit::StructuralChange&) noexcept
{
    return p.masterChainSlot(Unit);
}

using SlotGetter = model::EffectSlot& (*)(model::Project&, const edit::StructuralChange&) noexcept;

template <std::size_t... Us>
constexpr std::array<SlotGetter, sizeof...(Us)> makeTrackGetters(std::index_sequence<Us...>) noexcept
{
    return {&trackChainGetter<static_cast<int>(Us)>...};
}
template <int Bus, std::size_t... Us>
constexpr std::array<SlotGetter, sizeof...(Us)> makeRackRowGetters(std::index_sequence<Us...>) noexcept
{
    return {&rackChainGetter<Bus, static_cast<int>(Us)>...};
}
template <std::size_t... Bs>
constexpr std::array<std::array<SlotGetter, base::kRackChainMax>, sizeof...(Bs)>
makeRackGetters(std::index_sequence<Bs...>) noexcept
{
    return {makeRackRowGetters<static_cast<int>(Bs)>(std::make_index_sequence<base::kRackChainMax>{})...};
}
template <int Bus, std::size_t... Us>
constexpr std::array<SlotGetter, sizeof...(Us)> makeSendRowGetters(std::index_sequence<Us...>) noexcept
{
    return {&sendChainGetter<Bus, static_cast<int>(Us)>...};
}
template <std::size_t... Bs>
constexpr std::array<std::array<SlotGetter, base::kSendChainMax>, sizeof...(Bs)>
makeSendGetters(std::index_sequence<Bs...>) noexcept
{
    return {makeSendRowGetters<static_cast<int>(Bs)>(std::make_index_sequence<base::kSendChainMax>{})...};
}
template <std::size_t... Us>
constexpr std::array<SlotGetter, sizeof...(Us)> makeMasterGetters(std::index_sequence<Us...>) noexcept
{
    return {&masterChainGetter<static_cast<int>(Us)>...};
}

inline constexpr auto kTrackGetters = makeTrackGetters(std::make_index_sequence<base::kTrackChainMax>{});
inline constexpr auto kRackGetters = makeRackGetters(std::make_index_sequence<base::kRackBuses>{});
inline constexpr auto kSendGetters = makeSendGetters(std::make_index_sequence<base::kSendBuses>{});
inline constexpr auto kMasterGetters = makeMasterGetters(std::make_index_sequence<base::kMasterChainMax>{});
} // namespace detail

inline edit::ExchangeSlot<model::EffectSlot> chainEffectValue(const ChainAddress& addr, int scene) noexcept
{
    switch (addr.target)
    {
    case ChainTarget::Track:
    {
        const int bus = std::clamp(static_cast<int>(addr.busIndex), 0, base::kTracks - 1);
        const int unit = std::clamp(static_cast<int>(addr.unitIndex), 0, base::kTrackChainMax - 1);
        return {detail::kTrackGetters[static_cast<std::size_t>(unit)],
                slots::trackChange(edit::Structure::Effect, scene, bus)};
    }
    case ChainTarget::Rack:
    {
        const int bus = std::clamp(static_cast<int>(addr.busIndex), 0, base::kRacks - 1);
        const int unit = std::clamp(static_cast<int>(addr.unitIndex), 0, base::kRackChainMax - 1);
        return {detail::kRackGetters[static_cast<std::size_t>(bus)][static_cast<std::size_t>(unit)],
                slots::sceneChange(edit::Structure::Effect, bus)};
    }
    case ChainTarget::Send:
    {
        const int bus = std::clamp(static_cast<int>(addr.busIndex), 0, base::kSendBuses - 1);
        const int unit = std::clamp(static_cast<int>(addr.unitIndex), 0, base::kSendChainMax - 1);
        return {detail::kSendGetters[static_cast<std::size_t>(bus)][static_cast<std::size_t>(unit)],
                {edit::Structure::Effect, base::Scope::project(), {}}};
    }
    case ChainTarget::Master:
    default:
    {
        const int unit = std::clamp(static_cast<int>(addr.unitIndex), 0, base::kMasterChainMax - 1);
        return {detail::kMasterGetters[static_cast<std::size_t>(unit)],
                {edit::Structure::Effect, base::Scope::project(), {}}};
    }
    }
}

inline model::EffectSlot& rackBusChainSlot(model::Project& p, int rack, int unit) noexcept
{
    return p.rackBus(rack).chainSlot(unit);
}
inline const model::EffectSlot& rackBusChainSlot(const model::Project& p, int rack, int unit) noexcept
{
    return p.rackBus(rack).chainSlot(unit);
}
inline model::EffectSlot& fxSlot(model::Project& p, int scene, int globalSlot) noexcept
{
    const auto ex = chainEffectValue(fromGlobalFxSlot(globalSlot), scene);
    return ex.get(p, ex.where);
}
inline const model::EffectSlot& fxSlot(const model::Project& p, int scene, int globalSlot) noexcept
{
    return fxSlot(const_cast<model::Project&>(p), scene, globalSlot);
}

inline edit::ExchangeSlot<model::Lfo> lfoValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::Lfo&
            { return slots::trackOf(p, w).lfo; }, slots::trackChange(edit::Structure::LfoTarget, scene, track)};
}

inline edit::ExchangeSlot<model::XyFxState> xyFxValue() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> model::XyFxState& { return p.xyFx; },
            {edit::Structure::Effect, base::Scope::project(), base::PatternIndex{0}}};
}

inline edit::ExchangeSlot<model::SliceSettings> sliceValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::SliceSettings&
            { return slots::trackOf(p, w).slices; }, slots::trackChange(edit::Structure::Track, scene, track)};
}

// A track's playback block (the sample it plays and the region): a Sample change reloads the slot.
inline edit::ExchangeSlot<model::Playback> playbackValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::Playback&
            { return slots::trackOf(p, w).playback; }, slots::trackChange(edit::Structure::Sample, scene, track)};
}

inline edit::ExchangeSlot<std::vector<model::SampleRef>> samplePoolValue() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> std::vector<model::SampleRef>&
            { return p.samples; },
            {edit::Structure::Sample, base::Scope::project(), {}}};
}

inline edit::ExchangeSlot<model::MidiPortSettings> midiOutValue() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> model::MidiPortSettings&
            { return p.midi.output; },
            {edit::Structure::MidiSettings, base::Scope::project(), {}}};
}

inline edit::ExchangeSlot<model::Track> trackValue(int scene, int track) noexcept
{
    return edit::trackSlot(base::SceneIndex{scene & (base::kScenes - 1)},
                           base::TrackIndex{track & (base::kTracks - 1)});
}
} // namespace domain
