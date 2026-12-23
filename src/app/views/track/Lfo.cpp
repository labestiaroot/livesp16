// LFO (PR-B3D): view "lfo.targets" — auto-discovered destination list for the selected track (catalogue LFO targets
// including send.amountB, active Track FX1..FX3 built-in or CLAP FX plugins, active CLAP Track Instrument) plus the
// 4-slot bipolar target matrix and Touch-to-Learn edit interceptor.
#include "app/views/track/FxKeys.h"
#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "domain/FrameOps.h"
#include "domain/ModEdits.h"
#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotState.h"
#include "gui/core/CommandIds.h"
#include "gui/screens/lfo/LfoView.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace app::track
{
namespace
{
constexpr int kFxUnits = base::kTrackChainMax;
constexpr std::array<std::string_view, 3> kFirstGroups{"PLAYBACK", "AMP ENV", "AMP ENVELOPE"};
constexpr std::array<std::string_view, 3> kFxGroupLabels{"FX1", "FX2", "FX3"};

bool midiType(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

bool targetAvailableForTrack(const params::ParamSpec& p, bool midi) noexcept
{
    if (! p.has(params::kLfoTarget))
        return false;
    if (p.group == "SEQUENCE" || p.key.starts_with("seq."))
        return true;
    return p.key.starts_with("midi.") == midi;
}

int fxParamOf(int unit, int k) noexcept
{
    if (k < 0 || k >= base::kKnobs)
        return -1;
    switch (unit)
    {
    case 0:
        return static_cast<int>(params::ParamId::Fx1P1) + k;
    case 1:
        return static_cast<int>(params::ParamId::Fx2P1) + k;
    case 2:
        return static_cast<int>(params::ParamId::Fx3P1) + k;
    default:
        return -1;
    }
}

// The insert unit (0 FX1, 1 FX2, 2 FX3) and knob k of an FX ParamId; false for another parameter.
bool fxKnobOf(int id, int& unit, int& k) noexcept
{
    for (unit = 0; unit < kFxUnits; ++unit)
    {
        const int base = fxParamOf(unit, 0);
        if (base < 0)
            continue;
        k = id - base;
        if (k >= 0 && k < base::kKnobs)
            return true;
    }
    return false;
}

std::string_view fxGroupLabel(int unit) noexcept
{
    return unit >= 0 && unit < static_cast<int>(kFxGroupLabels.size()) ? kFxGroupLabels[static_cast<std::size_t>(unit)]
                                                                       : std::string_view("FX");
}

bool parseU32(std::string_view s, std::uint32_t& out) noexcept
{
    if (s.empty())
        return false;
    std::uint32_t v = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || ptr != s.data() + s.size())
        return false;
    out = v;
    return true;
}

bool parseInt(std::string_view s, int& out) noexcept
{
    if (s.empty())
        return false;
    int v = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || ptr != s.data() + s.size())
        return false;
    out = v;
    return true;
}

struct TargetOwned
{
    std::string name;
    std::string group;
    std::string key;
    int id = -1;
    int fxUnit = 0;
    std::uint32_t clapParamId = 0;
};

struct BuildKey
{
    int scene = -1;
    int track = -1;
    model::TrackType trackType = model::TrackType::Sample;
    std::array<model::EffectType, kFxUnits> fxTypes{};
    std::array<bool, kFxUnits> fxSync{};
    const void* instNode = nullptr;
    std::uint32_t instRestarts = 0;
    std::size_t instParamCount = 0;
    std::array<const void*, kFxUnits> fxClapNodes{};
    std::array<std::uint32_t, kFxUnits> fxClapRestarts{};
    std::array<std::size_t, kFxUnits> fxClapParamCounts{};
    friend bool operator==(const BuildKey&, const BuildKey&) = default;
};

struct LfoPart : std::enable_shared_from_this<LfoPart>
{
    explicit LfoPart(Shared& s) : sh(s) {}
    ~LfoPart() { disarmLearn(); }

    Shared& sh;
    std::vector<TargetOwned> ownedTargets;
    std::vector<gui::screens::LfoTarget> targets;
    std::array<std::string, gui::screens::kLfoTargetSlots> slotDests{};
    std::array<std::string, gui::screens::kLfoTargetSlots> slotLabels{};
    gui::screens::LfoTargetsView view{};
    BuildKey builtFor{};
    bool hasBuilt = false;

    bool learnActive = false;
    int learnScene = 0;
    int learnTrack = 0;
    int learnSlot = -1;

    BuildKey keyOf(int scene, int track, const model::Track& t) const noexcept
    {
        BuildKey k;
        k.scene = scene;
        k.track = track;
        k.trackType = t.type;
        for (int u = 0; u < kFxUnits; ++u)
        {
            const auto& fx = t.chainSlot(u);
            k.fxTypes[static_cast<std::size_t>(u)] = fx.type;
            k.fxSync[static_cast<std::size_t>(u)] = fx.sync;
        }
        if (sh.ctx.plugins != nullptr)
        {
            if (sh.ctx.plugins->tracks().live(scene, track))
            {
                if (const auto* node = sh.ctx.plugins->tracks().node(scene, track))
                {
                    k.instNode = node;
                    k.instRestarts = node->instance().restarts();
                    k.instParamCount = node->instance().params().size();
                }
            }
            for (int u = 0; u < kFxUnits; ++u)
            {
                const int slot = engine::fxbank::insertSlot(track, u);
                if (sh.ctx.plugins->fx().live(scene, slot))
                {
                    if (const auto* node = sh.ctx.plugins->fx().node(scene, slot))
                    {
                        k.fxClapNodes[static_cast<std::size_t>(u)] = node;
                        k.fxClapRestarts[static_cast<std::size_t>(u)] = node->instance().restarts();
                        k.fxClapParamCounts[static_cast<std::size_t>(u)] = node->instance().params().size();
                    }
                }
            }
        }
        return k;
    }

    std::string_view fxKey(const model::Track& t, int unit, int k) const
    {
        if (sh.fx == nullptr)
            return {};
        const auto& fx = t.chainSlot(unit);
        const auto effect = engine::fxbank::effectIdOf(fx.type);
        return effect.empty() ? std::string_view{}
                              : sh.fx->keyOfChainKnob(domain::ChainTarget::Track, 0, unit, effect, k, fx.sync);
    }

    void build(int scene, int track, const model::Track& t)
    {
        ownedTargets.clear();
        ownedTargets.push_back({"NONE", {}, {}, -1, 0, 0});
        const bool midi = midiType(t.type);

        auto addGroup = [&](auto&& pick)
        {
            for (int i = 0; i < params::kParamCount; ++i)
            {
                const auto& p = params::spec(static_cast<params::ParamId>(i));
                if (! targetAvailableForTrack(p, midi) || ! pick(p))
                    continue;
                int unit = 0, k = 0;
                if (fxKnobOf(i, unit, k))
                    continue; // FX rows come dynamically by active slot
                ownedTargets.push_back({std::string(p.shortLabel.empty() ? p.label : p.shortLabel),
                                        std::string(p.group), std::string(p.key), i, 0, 0});
            }
        };

        auto isFirst = [](const params::ParamSpec& p)
        {
            for (const auto g : kFirstGroups)
                if (p.group == g)
                    return true;
            return false;
        };

        for (const auto g : kFirstGroups)
            addGroup([g](const params::ParamSpec& p) { return p.group == g; });

        if (! midi)
        {
            for (int unit = 0; unit < kFxUnits; ++unit)
            {
                const int fxSlot = engine::fxbank::insertSlot(track, unit);
                const std::string group(fxGroupLabel(unit));
                if (sh.ctx.plugins != nullptr && sh.ctx.plugins->fx().live(scene, fxSlot))
                {
                    if (const auto* node = sh.ctx.plugins->fx().node(scene, fxSlot))
                    {
                        for (const auto& p : node->instance().params())
                        {
                            if (p.hidden() || p.readOnly())
                                continue;
                            const std::string pName = p.name.empty() ? ("#" + std::to_string(p.id)) : p.name;
                            ownedTargets.push_back({group + ": " + pName, group,
                                                    "clap.fx:" + std::to_string(unit) + ":" + std::to_string(p.id), -1,
                                                    unit, p.id});
                        }
                    }
                    continue;
                }
                const auto& fx = t.chainSlot(unit);
                if (fx.type == model::EffectType::Off)
                    continue;
                const std::string effName(domain::frame::effectName(fx.type));
                for (int k = 0; k < base::kKnobs; ++k)
                {
                    const auto key = fxKey(t, unit, k);
                    const auto* spec = key.empty() || sh.fx == nullptr ? nullptr : sh.fx->spec(key);
                    if (spec == nullptr)
                        continue;
                    const int pid = fxParamOf(unit, k);
                    if (pid < 0 || pid >= params::kParamCount)
                        continue;
                    const auto& catSpec = params::spec(static_cast<params::ParamId>(pid));
                    ownedTargets.push_back({group + ": " + effName + " " + std::string(spec->label), group,
                                            std::string(catSpec.key), pid, unit, 0});
                }
            }

            if (sh.ctx.plugins != nullptr && sh.ctx.plugins->tracks().live(scene, track))
            {
                if (const auto* node = sh.ctx.plugins->tracks().node(scene, track))
                {
                    for (const auto& p : node->instance().params())
                    {
                        if (p.hidden() || p.readOnly())
                            continue;
                        const std::string pName = p.name.empty() ? ("#" + std::to_string(p.id)) : p.name;
                        ownedTargets.push_back(
                            {"INST: " + pName, "INST", "clap.inst:" + std::to_string(p.id), -1, 0, p.id});
                    }
                }
            }
        }

        addGroup([](const params::ParamSpec& p) { return p.group == "MIXER"; });
        addGroup([&](const params::ParamSpec& p) { return ! isFirst(p) && p.group != "MIXER"; });

        // Second pass: construct views only after ownedTargets is completely finalized (no reallocation invalidation).
        targets.clear();
        targets.reserve(ownedTargets.size());
        for (const auto& o : ownedTargets)
            targets.push_back({o.name, o.id, o.group, o.key, o.fxUnit, o.clapParamId});
    }

    void ensureBuilt(int scene, int track)
    {
        const auto& t = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const auto k = keyOf(scene, track, t);
        if (! hasBuilt || ! (k == builtFor))
        {
            build(scene, track, t);
            builtFor = k;
            hasBuilt = true;
        }
    }

    std::string staleLabelOf(std::string_view dest) const
    {
        if (const auto* spec = params::find(dest))
        {
            int unit = 0, k = 0;
            if (fxKnobOf(static_cast<int>(spec->id), unit, k))
                return std::string(fxGroupLabel(unit)) + " P" + std::to_string(k + 1);
            return std::string(spec->shortLabel.empty() ? spec->label : spec->shortLabel);
        }
        return std::string(dest);
    }

    std::string labelForDest(std::string_view dest, std::string_view fallback) const
    {
        for (std::size_t i = 1; i < targets.size(); ++i)
            if (targets[i].key == dest)
                return std::string(targets[i].name);
        return std::string(fallback);
    }

    const gui::screens::LfoTargetsView* fill()
    {
        const int scene = sh.scene();
        const int track = sh.track();
        ensureBuilt(scene, track);
        const auto& t = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];

        view = {};
        view.targets = targets;
        const bool learnOnThisTrack = learnActive && learnScene == scene && learnTrack == track;
        view.learnActive = learnOnThisTrack;
        view.learnSlot = learnOnThisTrack ? learnSlot : -1;

        for (int s = 0; s < gui::screens::kLfoTargetSlots; ++s)
        {
            const auto si = static_cast<std::size_t>(s);
            const auto& mt = t.lfo.targets[si];
            std::string dest = mt.destination;
            int depth = static_cast<int>(mt.depth);
            if (dest.empty() && s == 0 && ! t.lfo.destination.empty())
            {
                dest = t.lfo.destination;
                depth = std::clamp(t.lfo.depth, -100, 100);
            }
            slotDests[si] = dest;
            auto& row = view.slots[si];
            row.destination = slotDests[si];
            row.depth = dest.empty() ? 0 : depth;
            row.learnArmed = learnOnThisTrack && learnSlot == s;
            if (dest.empty())
            {
                slotLabels[si] = "NONE";
                row.label = slotLabels[si];
                row.targetIndex = 0;
                row.active = false;
                row.stale = false;
                continue;
            }
            row.active = true;
            bool found = false;
            for (std::size_t i = 1; i < targets.size(); ++i)
            {
                if (targets[i].key == dest)
                {
                    row.targetIndex = static_cast<int>(i);
                    slotLabels[si] = std::string(targets[i].name);
                    row.label = slotLabels[si];
                    row.stale = false;
                    found = true;
                    break;
                }
            }
            if (! found)
            {
                row.targetIndex = 0;
                row.stale = true;
                slotLabels[si] = staleLabelOf(dest);
                row.label = slotLabels[si];
            }
        }

        // Mirror slot 0 into top-level compatibility fields.
        view.current = view.slots[0].targetIndex;
        view.name = view.slots[0].label;
        view.none = ! view.slots[0].active;
        view.stale = view.slots[0].stale;
        return &view;
    }

    bool resolveLearnKey(std::string_view key, const model::Track& track, std::string& destKey, int& fxUnit,
                         std::uint32_t& clapParamId, std::string& label) const
    {
        if (key.empty() || key.substr(0, 4) == "lfo.")
            return false;

        const bool midi = midiType(track.type);

        // 1. Direct catalogue parameter marked kLfoTarget.
        if (const auto* p = params::find(key))
        {
            if (! targetAvailableForTrack(*p, midi))
                return false;
            destKey = std::string(p->key);
            int u = 0, k = 0;
            fxUnit = fxKnobOf(static_cast<int>(p->id), u, k) ? u : 0;
            clapParamId = 0;
            label = labelForDest(destKey, p->shortLabel.empty() ? p->label : p->shortLabel);
            return true;
        }

        // 2. FxKeys knob key (fx1.*, fx2.*, trk2.*).
        if (! midi && sh.fx != nullptr)
        {
            const int unit = sh.fx->trackUnitOf(key);
            const int knob = sh.fx->knobOf(key);
            if (unit >= 0 && unit < kFxUnits && knob >= 0 && knob < base::kKnobs)
            {
                const int pid = fxParamOf(unit, knob);
                if (pid >= 0 && pid < params::kParamCount)
                {
                    const auto& catSpec = params::spec(static_cast<params::ParamId>(pid));
                    destKey = std::string(catSpec.key);
                    fxUnit = unit;
                    clapParamId = 0;
                    const std::string fallback = std::string(fxGroupLabel(unit)) + " P" + std::to_string(knob + 1);
                    label = labelForDest(destKey, fallback);
                    return true;
                }
            }
        }

        // 3. CLAP keys: "clap.inst:<id>", "clap.track.<id>", "clap.fx:<unit>:<id>", "clap.fx.<slot>.<id>".
        if (! midi)
        {
            if (key.substr(0, 10) == "clap.inst:" || key.substr(0, 11) == "clap.track.")
            {
                const std::size_t off = key[9] == ':' ? 10u : 11u;
                std::uint32_t id = 0;
                if (parseU32(key.substr(off), id))
                {
                    destKey = "clap.inst:" + std::to_string(id);
                    fxUnit = 0;
                    clapParamId = id;
                    label = labelForDest(destKey, "INST: #" + std::to_string(id));
                    return true;
                }
            }
            if (key.substr(0, 8) == "clap.fx:")
            {
                const std::string_view rest = key.substr(8);
                const std::size_t sep = rest.find(':');
                int unit = -1;
                std::uint32_t id = 0;
                if (sep != std::string_view::npos && parseInt(rest.substr(0, sep), unit) && unit >= 0 &&
                    unit < kFxUnits && parseU32(rest.substr(sep + 1), id))
                {
                    destKey = "clap.fx:" + std::to_string(unit) + ":" + std::to_string(id);
                    fxUnit = unit;
                    clapParamId = id;
                    label = labelForDest(destKey, std::string(fxGroupLabel(unit)) + ": #" + std::to_string(id));
                    return true;
                }
            }
            if (key.substr(0, 8) == "clap.fx.")
            {
                const std::string_view rest = key.substr(8);
                const std::size_t sep = rest.find('.');
                int slot = -1;
                std::uint32_t id = 0;
                if (sep != std::string_view::npos && parseInt(rest.substr(0, sep), slot) && slot >= 0 &&
                    slot < engine::fxbank::kRackSlotBase && parseU32(rest.substr(sep + 1), id))
                {
                    const int unit = slot % engine::fxbank::kInsertUnits;
                    if (unit >= 0 && unit < kFxUnits)
                    {
                        destKey = "clap.fx:" + std::to_string(unit) + ":" + std::to_string(id);
                        fxUnit = unit;
                        clapParamId = id;
                        label = labelForDest(destKey, std::string(fxGroupLabel(unit)) + ": #" + std::to_string(id));
                        return true;
                    }
                }
            }
        }
        return false;
    }

    void disarmLearn()
    {
        if (! learnActive)
            return;
        learnActive = false;
        learnSlot = -1;
        if (sh.ctx.setParamInterceptor)
            sh.ctx.setParamInterceptor({});
    }

    void armLearn(int scene, int track, int slot)
    {
        learnActive = true;
        learnScene = scene & (base::kScenes - 1);
        learnTrack = track & (base::kTracks - 1);
        learnSlot = std::clamp(slot, 0, model::kLfoTargets - 1);
        if (! sh.ctx.setParamInterceptor)
            return;
        std::weak_ptr<LfoPart> weak = weak_from_this();
        sh.ctx.setParamInterceptor(
            [weak](std::string_view key, std::uint16_t) -> bool
            {
                const auto self = weak.lock();
                if (! self || ! self->learnActive)
                    return false;
                self->ensureBuilt(self->learnScene, self->learnTrack);
                const auto& t = self->sh.project()
                                    .scenes[static_cast<std::size_t>(self->learnScene)]
                                    .tracks[static_cast<std::size_t>(self->learnTrack)];
                std::string destKey;
                std::string label;
                int fxUnit = 0;
                std::uint32_t clapParamId = 0;
                if (! self->resolveLearnKey(key, t, destKey, fxUnit, clapParamId, label))
                    return false;
                const int boundScene = self->learnScene;
                const int boundTrack = self->learnTrack;
                const int boundSlot = self->learnSlot;
                const auto& curSlot = t.lfo.targets[static_cast<std::size_t>(boundSlot)];
                const int depth = curSlot.destination.empty() ? 63 : static_cast<int>(curSlot.depth);
                domain::setLfoTarget(self->sh.bus(), boundScene, boundTrack, boundSlot, destKey, depth, fxUnit,
                                     clapParamId);
                self->disarmLearn();
                self->sh.toast("LFO T" + std::to_string(boundSlot + 1) + " -> " + label);
                return true;
            });
    }
};
} // namespace

void registerLfo(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<LfoPart>(sh);
    r.addView(params::RouteId::LfoTargets, [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand(
        gui::cmd::kLfoSetDestination,
        [part](const gui::UiCommand& c)
        {
            const int scene = part->sh.scene(), track = c.a & (base::kTracks - 1);
            if (c.b >= params::kParamCount)
                return false;
            const auto& cur =
                part->sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].lfo;
            const int depth = cur.targets[0].destination.empty() ? std::clamp(cur.depth, -100, 100)
                                                                 : static_cast<int>(cur.targets[0].depth);
            if (c.b < 0)
                return domain::setLfoTarget(part->sh.bus(), scene, track, 0, {}, depth, 0, 0);
            const auto& spec = params::spec(static_cast<params::ParamId>(c.b));
            int u = 0, k = 0;
            const int fxUnit = fxKnobOf(c.b, u, k) ? u : 0;
            return domain::setLfoTarget(part->sh.bus(), scene, track, 0, std::string(spec.key), depth, fxUnit, 0);
        });
    r.addCommand(gui::cmd::kLfoSetTarget,
                 [part](const gui::UiCommand& c)
                 {
                     const int scene = part->sh.scene(), track = c.a & (base::kTracks - 1);
                     const int slot = std::clamp(c.b, 0, model::kLfoTargets - 1);
                     part->ensureBuilt(scene, track);
                     if (c.c <= 0)
                         return domain::clearLfoTarget(part->sh.bus(), scene, track, slot);
                     if (c.c >= static_cast<int>(part->targets.size()))
                         return false;
                     const auto& tgt = part->targets[static_cast<std::size_t>(c.c)];
                     const auto& curSlot = part->sh.project()
                                               .scenes[static_cast<std::size_t>(scene)]
                                               .tracks[static_cast<std::size_t>(track)]
                                               .lfo.targets[static_cast<std::size_t>(slot)];
                     const int depth = curSlot.destination.empty() ? 63 : static_cast<int>(curSlot.depth);
                     return domain::setLfoTarget(part->sh.bus(), scene, track, slot, std::string(tgt.key), depth,
                                                 tgt.fxUnit, tgt.clapParamId);
                 });
    r.addCommand(gui::cmd::kLfoSetTargetDepth,
                 [part](const gui::UiCommand& c)
                 {
                     const int scene = part->sh.scene(), track = c.a & (base::kTracks - 1);
                     const int slot = std::clamp(c.b, 0, model::kLfoTargets - 1);
                     return domain::setLfoTargetDepth(part->sh.bus(), scene, track, slot, c.c);
                 });
    r.addCommand(gui::cmd::kLfoClearTarget,
                 [part](const gui::UiCommand& c)
                 {
                     const int scene = part->sh.scene(), track = c.a & (base::kTracks - 1);
                     const int slot = std::clamp(c.b, 0, model::kLfoTargets - 1);
                     return domain::clearLfoTarget(part->sh.bus(), scene, track, slot);
                 });
    r.addCommand(gui::cmd::kLfoToggleLearn,
                 [part](const gui::UiCommand& c)
                 {
                     const int scene = part->sh.scene(), track = c.a & (base::kTracks - 1);
                     const int slot = std::clamp(c.b, 0, model::kLfoTargets - 1);
                     if (c.c == 0)
                     {
                         part->disarmLearn();
                         return true;
                     }
                     if (c.c < 0 && part->learnActive && part->learnScene == scene && part->learnTrack == track &&
                         part->learnSlot == slot)
                     {
                         part->disarmLearn();
                         return true;
                     }
                     part->armLearn(scene, track, slot);
                     return true;
                 });
    r.addCommand(
        "lfo.setSyncTable",
        [part](const gui::UiCommand& c)
        {
            const int scene = part->sh.scene(), track = part->sh.track();
            const auto& now =
                part->sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].lfo;
            auto next = now;
            next.syncTable = c.a != 0 ? model::lfo::SyncTable::Musical : model::lfo::SyncTable::Steps;
            if (next == now)
                return false;
            part->sh.bus().execute(edit::makeSetValue("LFO SYNC TABLE", domain::lfoValue(scene, track), std::move(next),
                                                      edit::Coalesce::Yes));
            return true;
        });
}
} // namespace app::track
