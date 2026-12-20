// LFO (lfo/Commands.md, gui/screens/lfo/LfoView.h; v1 ui/screens/lfo/Targets): view "lfo.targets" — the DESTINATION
// list of the selected track generated from the catalogue's LFO targets, never a hand list: NONE, then PLAYBACK,
// AMP ENV, FX1 / FX2 (only the knobs of the effect now in that insert, named by it: "FX1 TIME", FX-083), MIXER, then
// any other group in catalogue order; a MIDI / AS-1 track lists its MIDI targets only. A destination whose FX knob is
// not in its slot any more is stale (LFO-013). The command lfo.setDestination writes the model's destination key
// (model::Lfo::destination; the scene image resolves it to the ParamId the engine modulates), one undo step —
// consecutive turns of column 4 coalesce.
#include "app/views/track/FxKeys.h"
#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "engine/fx/FxModel.h"
#include "gui/screens/lfo/LfoView.h"
#include "model/Project.h"
#include "params/Params.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace app::track
{
namespace
{
constexpr int kFxUnits = 2;
constexpr std::array<std::string_view, 3> kFirstGroups {"PLAYBACK", "AMP ENV", "AMP ENVELOPE"};

bool midiType(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

int fxParamOf(int unit, int k) noexcept
{
    return static_cast<int>(unit == 0 ? params::ParamId::Fx1P1 : params::ParamId::Fx2P1) + k;
}

// The insert unit (0 FX1, 1 FX2) and knob k of an FX ParamId; false for another parameter.
bool fxKnobOf(int id, int& unit, int& k) noexcept
{
    for (unit = 0; unit < kFxUnits; ++unit)
    {
        k = id - fxParamOf(unit, 0);
        if (k >= 0 && k < base::kKnobs)
            return true;
    }
    return false;
}

struct LfoPart
{
    explicit LfoPart(Shared& s) : sh(s) {}
    Shared& sh;
    std::vector<gui::screens::LfoTarget> targets;
    std::vector<std::string> names; // the FX rows' names (stable until the next rebuild)
    gui::screens::LfoTargetsView view;
    std::string shown;
    std::uint64_t builtFor = ~0ull;

    std::uint64_t keyOf(const model::Track& t) const noexcept
    {
        std::uint64_t k = static_cast<std::uint64_t>(sh.scene()) << 4 | static_cast<std::uint64_t>(sh.track());
        k = k << 8 | static_cast<std::uint64_t>(t.type);
        for (const auto& fx : t.insertFx)
            k = k << 8 | static_cast<std::uint64_t>(fx.type);
        return k << 2 | (t.insertFx[0].sync ? 1u : 0u) | (t.insertFx[1].sync ? 2u : 0u);
    }

    std::string_view fxKey(const model::Track& t, int unit, int k) const
    {
        if (sh.fx == nullptr)
            return {};
        const auto& fx = t.insertFx[static_cast<std::size_t>(unit)];
        const auto effect = engine::fxbank::effectIdOf(fx.type);
        return effect.empty() ? std::string_view {} : sh.fx->keyOfKnob(unit, effect, k, fx.sync);
    }

    void build(const model::Track& t)
    {
        targets.clear();
        names.clear();
        names.reserve(kFxUnits * base::kKnobs); // the rows keep views into it
        targets.push_back({"NONE", -1});
        const bool midi = midiType(t.type);
        auto addGroup = [&](auto&& pick) {
            for (int i = 0; i < params::kParamCount; ++i)
            {
                const auto& p = params::spec(static_cast<params::ParamId>(i));
                if (! p.has(params::kLfoTarget) || (p.key.substr(0, 5) == "midi.") != midi || ! pick(p))
                    continue;
                int unit = 0, k = 0;
                if (fxKnobOf(i, unit, k))
                    continue; // FX rows come by slot
                targets.push_back({p.shortLabel.empty() ? p.label : p.shortLabel, i});
            }
        };
        auto first = [](const params::ParamSpec& p) {
            for (const auto g : kFirstGroups)
                if (p.group == g)
                    return true;
            return false;
        };
        for (const auto g : kFirstGroups)
            addGroup([g](const params::ParamSpec& p) { return p.group == g; });
        if (! midi)
            for (int unit = 0; unit < kFxUnits; ++unit)
                for (int k = 0; k < base::kKnobs; ++k)
                {
                    const auto key = fxKey(t, unit, k);
                    const auto* spec = key.empty() ? nullptr : sh.fx->spec(key);
                    if (spec == nullptr)
                        continue;
                    names.push_back((unit == 0 ? "FX1 " : "FX2 ") + std::string(spec->label));
                    targets.push_back({names.back(), fxParamOf(unit, k)});
                }
        addGroup([](const params::ParamSpec& p) { return p.group == "MIXER"; });
        addGroup([&](const params::ParamSpec& p) { return ! first(p) && p.group != "MIXER"; });
    }

    const gui::screens::LfoTargetsView* fill()
    {
        const auto& t = sh.project().scenes[static_cast<std::size_t>(sh.scene())].tracks[static_cast<std::size_t>(sh.track())];
        if (const auto k = keyOf(t); k != builtFor)
        {
            build(t);
            builtFor = k;
        }
        view = {};
        view.targets = targets;
        const auto& dest = t.lfo.destination;
        if (dest.empty())
            return &view;
        view.none = false;
        const auto* spec = params::find(dest);
        const int id = spec != nullptr ? static_cast<int>(spec->id) : -1;
        for (std::size_t i = 0; i < targets.size(); ++i)
            if (id >= 0 && targets[i].id == id)
            {
                view.current = static_cast<int>(i);
                view.name = targets[i].name;
                return &view;
            }
        // Not in the list: an FX knob whose effect left its slot (LFO-013), or a target of another track type.
        view.stale = true;
        int unit = 0, k = 0;
        if (spec != nullptr && fxKnobOf(id, unit, k))
            shown = (unit == 0 ? "FX1 P" : "FX2 P") + std::to_string(k + 1);
        else
            shown = spec != nullptr ? std::string(spec->shortLabel) : dest;
        view.name = shown;
        return &view;
    }
};
} // namespace

void registerLfo(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<LfoPart>(sh);
    r.addView(params::RouteId::LfoTargets, [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("lfo.setDestination", [part](const gui::UiCommand& c) {
        const int scene = part->sh.scene(), track = c.a & (base::kTracks - 1);
        if (c.b >= params::kParamCount)
            return false;
        const auto& now = part->sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].lfo;
        auto next = now;
        next.destination = c.b < 0 ? std::string {} : std::string(params::spec(static_cast<params::ParamId>(c.b)).key);
        if (next == now)
            return false;
        part->sh.bus().execute(edit::makeSetValue("LFO DESTINATION", domain::lfoValue(scene, track), std::move(next),
                                                  edit::Coalesce::Yes));
        return true;
    });
    r.addCommand("lfo.setSyncTable", [part](const gui::UiCommand& c) {
        const int scene = part->sh.scene(), track = part->sh.track();
        const auto& now = part->sh.project().scenes[static_cast<std::size_t>(scene)]
                              .tracks[static_cast<std::size_t>(track)]
                              .lfo;
        auto next = now;
        next.syncTable = c.a != 0 ? model::lfo::SyncTable::Musical : model::lfo::SyncTable::Steps;
        if (next == now)
            return false;
        // The stage's table is global: set it first, then the model change reinstalls the scene image (per track values).
        if (part->sh.ctx.engine != nullptr)
            part->sh.ctx.engine->bridge().control(engine::bridge::ControlId::LfoSyncTable,
                                                 c.a != 0 ? 1.0f : 0.0f);
        part->sh.bus().execute(edit::makeSetValue("LFO SYNC TABLE", domain::lfoValue(scene, track), std::move(next),
                                                  edit::Coalesce::Yes));
        return true;
    });
}
} // namespace app::track
