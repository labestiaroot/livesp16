// The model's effects → the FX slot bank — see FxModel.h.
#include "engine/fx/FxModel.h"

#include "engine/fx/FxSlotBank.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"
#include "fx/effects/Plugin.h"
#include "model/Project.h"

namespace engine::fxbank
{
namespace
{
using model::EffectType;

constexpr std::uint8_t slotBitOf(::fx::SlotKind k) noexcept
{
    return k == ::fx::SlotKind::Insert ? ::fx::kSlotInsert
                                       : (k == ::fx::SlotKind::Send ? ::fx::kSlotSend : ::fx::kSlotMaster);
}

float clamp01(double v) noexcept
{
    return v >= 0.0 ? (v <= 1.0 ? static_cast<float>(v) : 1.0f) : 0.0f; // NaN → 0
}
} // namespace

int optionIndexOf(const ::fx::EffectDescriptor& d, std::string_view effect, std::string_view key) noexcept
{
    constexpr std::string_view kPrefix = "fx.";
    for (std::size_t i = 0; i < d.options.size(); ++i)
    {
        const std::string_view o = d.options[i];
        if (o.size() == kPrefix.size() + effect.size() + 1 + key.size() && o.substr(0, kPrefix.size()) == kPrefix &&
            o.substr(kPrefix.size(), effect.size()) == effect && o[kPrefix.size() + effect.size()] == '.' &&
            o.substr(kPrefix.size() + effect.size() + 1) == key)
            return static_cast<int>(i);
    }
    return -1;
}

std::string_view effectIdOf(EffectType t) noexcept
{
    switch (t)
    {
    case EffectType::Chorus:
        return "chorus";
    case EffectType::Flanger:
        return "flanger";
    case EffectType::Phaser:
        return "phaser";
    case EffectType::ParametricEq2:
        return "eq2";
    case EffectType::MultiModeFilter:
        return "filter";
    case EffectType::InsertDelay:
        return "delay";
    case EffectType::SendDelay:
        return "delayBus";
    case EffectType::Reverb:
        return "reverb";
    case EffectType::LoFi:
        return "lofi";
    case EffectType::Distortion:
        return "distortion";
    case EffectType::Compressor:
        return "compressor";
    case EffectType::Ducker:
        return "ducker";
    case EffectType::VintagePitch:
        return "vpitch";
    case EffectType::Plugin:
        return "plugin";
    case EffectType::Utility:
        return "utility";
    case EffectType::StudioEq:
        return "studioEq";
    case EffectType::StudioComp:
        return "studioComp";
    case EffectType::AutoFilter:
        return "autoFilter";
    case EffectType::Saturator:
        return "saturator";
    case EffectType::MasterLimiter:
        return "masterLimiter";
    case EffectType::MultiDelay:
        return "multiDelay";
    case EffectType::MultiReverb:
        return "multiReverb";
    case EffectType::Off:
        break;
    }
    return {};
}

EffectType effectTypeOf(std::string_view id) noexcept
{
    for (int i = 1; i <= static_cast<int>(EffectType::MultiReverb); ++i)
        if (effectIdOf(static_cast<EffectType>(i)) == id)
            return static_cast<EffectType>(i);
    return EffectType::Off;
}

FxSlotSettings settingsOf(const model::EffectSlot& slot, ::fx::SlotKind kind,
                          std::span<const ::fx::EffectDescriptor* const> types) noexcept
{
    FxSlotSettings out;
    out.bypass = slot.bypass ? 1 : 0; // FX-045/046 (kept for Off too: the slot remembers it)
    out.sidechain = slot.sidechain.clamped();
    const std::string_view id = effectIdOf(slot.type);
    if (id.empty())
        return out;
    const int type = ::fx::typeIndexOf(types, id);
    if (type < 0)
        return out;
    out.type = static_cast<std::int8_t>(type);
    for (int k = 0; k < base::kKnobs; ++k)
        out.params[k] = clamp01(slot.params[static_cast<std::size_t>(k)]);
    const auto& d = *types[static_cast<std::size_t>(type)];
    // PLUGIN: the hosted effect's own bypass (latency-aligned) and the slot kind, not the processor's bypass.
    if (::fx::isPluginEffect(d))
    {
        using ::fx::effects::Plugin;
        out.bypass = 0;
        out.options[Plugin::kBypass] = slot.bypass ? 1 : 0;
        out.options[Plugin::kSend] = kind == ::fx::SlotKind::Send ? 1 : 0;
        out.optionMask = static_cast<std::uint8_t>(1u << Plugin::kBypass | 1u << Plugin::kSend);
        return out;
    }
    const auto* set = ::fx::effectParams(id, slotBitOf(kind));
    if (set == nullptr)
        return out;
    for (const auto& o : set->options)
    {
        int v = 0;
        if (o.key == "type1")
            v = slot.type1;
        else if (o.key == "type2")
            v = slot.type2;
        else if (o.key == "sync")
            v = slot.sync ? 1 : 0;
        else if (o.key == "lookAhead")
            v = slot.lookAhead ? 1 : 0;
        else
            continue; // the effect's own options are not in the model yet
        const int i = optionIndexOf(d, id, o.key);
        if (i < 0 || i >= kSlotOptions)
            continue;
        out.optionMask = static_cast<std::uint8_t>(out.optionMask | (1u << i));
        out.options[i] = static_cast<std::int16_t>(v);
    }
    return out;
}

FxSlotState sceneState(const model::Project& p, int scene, const FxSlotBank& bank, std::uint32_t quirkMask) noexcept
{
    FxSlotState st;
    const int s = scene >= 0 && scene < base::kScenes ? scene : 0;
    const auto& sc = p.scenes[static_cast<std::size_t>(s)];
    st.scene = static_cast<std::uint8_t>(s);
    st.fxMode = static_cast<std::uint8_t>(p.routing.fxMode);
    st.quirkMask = quirkMask;
    const auto ins = bank.types(::fx::SlotKind::Insert);
    for (int t = 0; t < base::kTracks; ++t)
        for (int u = 0; u < kInsertUnits; ++u)
            st.slot[static_cast<std::size_t>(insertSlot(t, u))] =
                settingsOf(sc.tracks[static_cast<std::size_t>(t)].chainSlot(u), ::fx::SlotKind::Insert, ins);
    for (int r = 0; r < base::kRacks; ++r)
        for (int u = 0; u < kRackUnits; ++u)
            st.slot[static_cast<std::size_t>(rackSlot(r, u))] =
                settingsOf(p.scenes[static_cast<std::size_t>(r)].bus.chainSlot(u), ::fx::SlotKind::Insert, ins);
    const auto snd = bank.types(::fx::SlotKind::Send);
    for (int u = 0; u < kSendUnits; ++u)
    {
        st.slot[static_cast<std::size_t>(sendASlot(u))] = settingsOf(p.sendChainSlot(u), ::fx::SlotKind::Send, snd);
        st.slot[static_cast<std::size_t>(sendBSlot(u))] = settingsOf(p.sendBChainSlot(u), ::fx::SlotKind::Send, snd);
    }
    const auto mst = bank.types(::fx::SlotKind::Master);
    for (int u = 0; u < kMasterUnits; ++u)
        st.slot[static_cast<std::size_t>(masterSlot(u))] =
            settingsOf(p.masterChainSlot(u), ::fx::SlotKind::Master, mst);
    return st;
}

bool trackHasActiveEffects(const model::Track& track) noexcept
{
    for (int u = 0; u < base::kTrackChainMax; ++u)
    {
        const auto& sl = track.chainSlot(u);
        if (sl.type != model::EffectType::Off || sl.sidechain.isActive())
            return true;
    }
    return false;
}

bool buildSparseFxMap(const model::Project& p, std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>& outMap,
                      std::array<std::uint64_t, kTrackChainMaskWords>& outMask) noexcept
{
    for (auto& row : outMap)
        row.fill(-1);
    outMask.fill(0);
    int nextChain = 0;
    bool fits = true;
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto& rack = p.scenes[static_cast<std::size_t>(r)];
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (! trackHasActiveEffects(rack.tracks[static_cast<std::size_t>(t)]))
                continue;
            if (nextChain >= kMaxTrackChains)
            {
                fits = false;
                continue;
            }
            outMap[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)] = static_cast<std::int8_t>(nextChain);
            outMask[static_cast<std::size_t>(nextChain >> 6)] |=
                (std::uint64_t{1} << static_cast<unsigned>(nextChain & 63));
            ++nextChain;
        }
    }
    return fits;
}
} // namespace engine::fxbank
