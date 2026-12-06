// FX1 / FX2 and the bus FX panel (effects/Commands.md, popups/Commands.md): view "fx.slots" (the selected track's
// inserts and the scene's SEND / MASTER), view "fx.select" (the SELECT FX lists), the commands fx.toggleBypass,
// fx.setMode, fx.select over domain/FxEdits, and a parameter layer for the effects' knob and option keys
// ("fx1.delay.time", "fx1.delay.time.div" while SYNC is on, "send.reverb.type1" …; fx::registerEffect's ids in v1):
// values from the model's slot when it holds that effect, written through domain/FxEdits; insert knobs lock through
// the FX lock slots (Fx1P1 … Fx2P6) of the current pattern. The panel's visual: command fx.meter picks the slot the
// engine meters (FxMeteredSlot), view "fx.live" reads its peaks / telemetry back from the engine's UiFeed. PLUGIN slots
// (SELECT EFFECT PLUGIN, the plug-in's knobs, page and EDITOR): app/views/track/PluginFx.h.
#include "app/EngineHost.h"
#include "app/FxPresetSource.h"
#include "app/views/track/FxKeys.h"
#include "app/views/track/PluginFx.h"
#include "app/views/track/TrackShared.h"

#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/widgets/EffectIcon.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

namespace app::track
{
namespace
{
using gui::screens::FxOptionView;
using gui::screens::FxSlotView;

constexpr int kSlots = 4;

struct EffectsPart
{
    explicit EffectsPart(Shared& s) : sh(s), keys(sh), plugins(sh) {}
    Shared& sh;
    FxKeys keys;
    PluginFx plugins;
    gui::screens::FxSlotsView slots;
    gui::popups::FxSelectView select;
    // SELECT FX lists per slot kind (insert, send, master): NONE first, then fx::listFor's order.
    std::array<std::vector<const fx::EffectDescriptor*>, 3> lists;
    std::array<std::vector<gui::popups::FxChoice>, 3> choices;
    gui::popups::FxSlot busPage = gui::popups::FxSlot::Send;
    gui::screens::FxLiveView live;
    gui::screens::DeviceChainView deviceChain;
    std::array<std::array<std::string, base::kTrackChainMax>, 3> devicePluginNames;
    // PRESETS of the four slots (FxPresetSource; a PLUGIN slot's through the plug-in's source).
    std::array<std::unique_ptr<FxPresetSource>, kSlots> presetSources;
    gui::screens::FxPresetsView presetsView;
    int metered = -1; // the engine slot fx.meter asked for (engine::fxbank slot index), −1 = none

    static int kindOf(int slot) noexcept { return slot < 2 ? 0 : slot - 1; }
    static fx::SlotKind slotKind(int kind) noexcept
    {
        return kind == 0 ? fx::SlotKind::Insert : (kind == 1 ? fx::SlotKind::Send : fx::SlotKind::Master);
    }

    void buildLists()
    {
        const auto& reg = fx::EffectRegistry::builtin();
        for (int k = 0; k < 3; ++k)
        {
            auto& l = lists[static_cast<std::size_t>(k)];
            auto& c = choices[static_cast<std::size_t>(k)];
            l.clear();
            c.clear();
            l.push_back(nullptr); // NONE
            c.push_back({"NONE", "none", false});
            const auto order = fx::referenceOrder(slotKind(k));
            for (const auto* d : fx::listFor(reg, slotKind(k)))
            {
                if (d == nullptr || d->id == "none" || engine::fxbank::effectTypeOf(d->id) == model::EffectType::Off)
                    continue; // the model cannot keep an effect without a model type (yet)
                l.push_back(d);
                const bool reference = std::find(order.begin(), order.end(), d->id) != order.end();
                c.push_back({d->name, gui::iconIdFor(d->id), ! reference, fx::isPluginEffect(*d)});
            }
        }
        select.insert = choices[0];
        select.send = choices[1];
        select.master = choices[2];
    }

    const fx::EffectDescriptor* descriptorOf(const model::EffectSlot& s) const noexcept
    {
        const auto id = engine::fxbank::effectIdOf(s.type);
        return id.empty() ? nullptr : fx::EffectRegistry::builtin().find(id);
    }

    void fillSlot(FxSlotView& v, int slot, int scene, int track)
    {
        v = {};
        const auto& s = domain::fxSlotOf(sh.project(), slot, scene, track);
        v.bypass = s.bypass;
        v.sync = s.sync;
        const auto* d = descriptorOf(s);
        if (d == nullptr)
            return;
        v.effect = d->id;
        v.name = d->name;
        v.icon = gui::iconIdFor(d->id);
        v.visual = d->visual;
        for (int n = 0; n < base::kKnobs; ++n)
            v.columns[static_cast<std::size_t>(n)] =
                keys.knobKey(slot, *d, d->params[static_cast<std::size_t>(n)], s.sync);
        if (fx::isPluginEffect(*d)) // the plug-in's page on the knobs (MIX on knob 6 unless its EDITOR is open)
            plugins.columns(slot, v.columns[base::kKnobs - 1], v.columns);
        const int count = std::min<int>(static_cast<int>(d->options.size()), base::kKnobs);
        for (int i = 0; i < count; ++i)
        {
            auto& o = v.options[static_cast<std::size_t>(i)];
            o.key = keys.optionKey(slot, d->options[static_cast<std::size_t>(i)]);
            const auto* spec = keys.spec(o.key);
            if (spec == nullptr)
                continue;
            o.cell = i;
            o.control = spec->kind == gui::ColumnSpec::Kind::Bool ? FxOptionView::Control::Toggle
                        : spec->maxValue <= 3                     ? FxOptionView::Control::Segmented
                                                                  : FxOptionView::Control::Selector;
        }
        // UID-837: knob 6 (MIX) defaults to 0 and is 0 now.
        if (const auto* mix = keys.spec(v.columns[base::kKnobs - 1]))
        {
            const float now = keys.get(v.columns[base::kKnobs - 1], sh.ctx.state() ? sh.ctx.state()->trackScope() : 0);
            v.mixHint = keys.defaultOf(v.columns[base::kKnobs - 1]) == 0.0f && now == 0.0f && mix != nullptr;
        }
    }

    const gui::screens::FxSlotsView* fillSlots()
    {
        const int scene = sh.scene(), track = sh.track();
        std::uint32_t h = 2166136261u;
        for (int s = 0; s < kSlots; ++s)
        {
            fillSlot(slots.slots[static_cast<std::size_t>(s)], s, scene, track);
            const auto& m = domain::fxSlotOf(sh.project(), s, scene, track);
            h = (h ^ (static_cast<std::uint32_t>(m.type) << 1 | (m.sync ? 1u : 0u))) * 16777619u;
            if (m.type == model::EffectType::Plugin)
                h = (h ^ plugins.changes(s)) * 16777619u;
        }
        h = (h ^ static_cast<std::uint32_t>(scene << 4 | track)) * 16777619u;
        slots.changes = h;
        slots.mode =
            static_cast<gui::screens::FxMode>(sh.project().scenes[static_cast<std::size_t>(scene)].routing.fxMode);
        return &slots;
    }

    // fx.meter: a = FxSlot, b = scene, c = track (0-based). The engine meters one slot; the panel asks on every rebind.
    bool meter(const gui::UiCommand& c)
    {
        const int slot = c.a & 3, track = c.c & (base::kTracks - 1);
        const int index = slot < 2 ? engine::fxbank::insertSlot(track, slot)
                                   : (slot == 2 ? engine::fxbank::kSendSlot : engine::fxbank::kMasterSlot);
        if (sh.ctx.engine == nullptr)
            return false;
        if (index != metered &&
            sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxMeteredSlot, static_cast<float>(index)))
            metered = index;
        return true;
    }

    const gui::screens::FxLiveView* fillLive()
    {
        live = {};
        if (sh.ctx.engine == nullptr || metered < 0)
            return nullptr;
        const auto feed = sh.ctx.engine->feed();
        if (feed.fx.meteredSlot != metered)
            return &live; // the engine has not switched yet
        live.valid = true;
        live.in = {feed.fx.inPeak, feed.fx.inPeak};
        live.out = {feed.fx.outPeak, feed.fx.outPeak};
        live.telemetry = {feed.fx.telemetry[0], feed.fx.telemetry[1]};
        live.triggerMask = feed.fx.triggerFlash;
        return &live;
    }

    const gui::screens::FxPresetsView* fillPresets()
    {
        for (int s = 0; s < kSlots; ++s)
        {
            auto& src = presetSources[static_cast<std::size_t>(s)];
            if (src == nullptr)
                src = std::make_unique<FxPresetSource>(
                    sh.bus(), sh.ctx.fxPresetsFolder, s,
                    [this](int& scene, int& track)
                    {
                        scene = sh.scene();
                        track = sh.track();
                    },
                    plugins.presets(s));
            presetsView.slots[static_cast<std::size_t>(s)] = src.get();
        }
        return &presetsView;
    }

    const gui::popups::FxSelectView* fillSelect()
    {
        if (choices[0].empty())
            buildLists();
        const int scene = sh.scene(), track = sh.track();
        for (int s = 0; s < kSlots; ++s)
        {
            const auto& l = lists[static_cast<std::size_t>(kindOf(s))];
            const auto* d = descriptorOf(domain::fxSlotOf(sh.project(), s, scene, track));
            const auto it = std::find(l.begin(), l.end(), d);
            select.current[static_cast<std::size_t>(s)] = it == l.end() ? -1 : static_cast<int>(it - l.begin());
        }
        select.busPage = busPage;
        return &select;
    }

    bool choose(const gui::UiCommand& c)
    {
        if (choices[0].empty())
            buildLists();
        const int slot = c.a & 3, scene = (c.b >> 4) & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
        const auto& l = lists[static_cast<std::size_t>(kindOf(slot))];
        if (c.c < 0 || c.c >= static_cast<int>(l.size()))
            return false;
        const auto type = l[static_cast<std::size_t>(c.c)] == nullptr
                              ? model::EffectType::Off
                              : engine::fxbank::effectTypeOf(l[static_cast<std::size_t>(c.c)]->id);
        domain::selectFxType(sh.bus(), slot, scene, track, type);
        return true;
    }

    static bool resolveDeviceAddress(int scopeVal, int unitIndex, int scene, int track,
                                     domain::ChainAddress& out) noexcept
    {
        if (scopeVal < 0 || scopeVal > 2 || unitIndex < 0)
            return false;
        switch (static_cast<gui::screens::DeviceScope>(scopeVal))
        {
        case gui::screens::DeviceScope::Master:
            if (unitIndex >= base::kMasterChainMax)
                return false;
            out = {domain::ChainTarget::Master, 0, static_cast<std::uint8_t>(unitIndex)};
            return true;
        case gui::screens::DeviceScope::Scene:
            if (unitIndex >= base::kRackChainMax)
                return false;
            out = {domain::ChainTarget::Rack, static_cast<std::uint8_t>(scene & (base::kScenes - 1)),
                   static_cast<std::uint8_t>(unitIndex)};
            return true;
        case gui::screens::DeviceScope::Track:
            if (unitIndex >= base::kTrackChainMax)
                return false;
            out = {domain::ChainTarget::Track, static_cast<std::uint8_t>(track & (base::kTracks - 1)),
                   static_cast<std::uint8_t>(unitIndex)};
            return true;
        }
        return false;
    }

    void fillDeviceScope(int scopeIdx, domain::ChainTarget target, int busIndex, int capacity, int scene,
                         std::uint32_t& h)
    {
        auto& scopeView = deviceChain.scopes[static_cast<std::size_t>(scopeIdx)];
        scopeView = {};
        scopeView.capacity = capacity;
        for (int u = 0; u < base::kTrackChainMax; ++u)
        {
            const auto ui = static_cast<std::size_t>(u);
            auto& dst = scopeView.slots[ui];
            if (u >= capacity)
            {
                dst = {};
                dst.available = false;
                continue;
            }
            dst.available = true;
            const domain::ChainAddress addr {target, static_cast<std::uint8_t>(busIndex), static_cast<std::uint8_t>(u)};
            const auto& s = domain::chainSlotOf(sh.project(), scene, addr);
            dst.bypass = s.bypass;
            h = (h ^ (static_cast<std::uint32_t>(s.type) << 2 | (s.bypass ? 2u : 0u) | (s.sync ? 1u : 0u))) *
                16777619u;
            const auto* d = descriptorOf(s);
            if (d == nullptr || s.type == model::EffectType::Off)
            {
                dst.effect = {};
                dst.name = {};
                dst.pageCount = 1;
                continue;
            }
            dst.effect = d->id;
            if (s.type == model::EffectType::Plugin && ! s.plugin.name.empty())
            {
                devicePluginNames[static_cast<std::size_t>(scopeIdx)][ui] = s.plugin.name;
                dst.name = devicePluginNames[static_cast<std::size_t>(scopeIdx)][ui];
            }
            else
            {
                dst.name = d->name;
            }
            keys.fillSlotPages(target, u, *d, s.sync, dst.page1, dst.page2, dst.pageCount);
            if (fx::isPluginEffect(*d))
            {
                if (target == domain::ChainTarget::Track && u < 2)
                {
                    plugins.columns(u, dst.page1[base::kKnobs - 1], dst.page1);
                    h = (h ^ plugins.changes(u)) * 16777619u;
                }
                else if (target == domain::ChainTarget::Master && u == 0)
                {
                    plugins.columns(3, dst.page1[base::kKnobs - 1], dst.page1);
                    h = (h ^ plugins.changes(3)) * 16777619u;
                }
            }
        }
    }

    const gui::screens::DeviceChainView* fillDeviceChain()
    {
        const int scene = sh.scene();
        const int track = sh.track();
        std::uint32_t h = 2166136261u;
        h = (h ^ static_cast<std::uint32_t>(scene << 4 | track)) * 16777619u;
        fillDeviceScope(0, domain::ChainTarget::Master, 0, base::kMasterChainMax, scene, h);
        fillDeviceScope(1, domain::ChainTarget::Rack, scene, base::kRackChainMax, scene, h);
        fillDeviceScope(2, domain::ChainTarget::Track, track, base::kTrackChainMax, scene, h);
        deviceChain.changes = h;
        return &deviceChain;
    }

    bool toggleDeviceBypass(const gui::UiCommand& c)
    {
        const int scene = sh.scene();
        const int track = sh.track();
        domain::ChainAddress addr {};
        if (! resolveDeviceAddress(c.a, c.b, scene, track, addr))
            return false;
        const auto& cur = domain::chainSlotOf(sh.project(), scene, addr);
        return domain::setChainFxBypass(sh.bus(), scene, addr, ! cur.bypass);
    }

    bool openDeviceSlot(const gui::UiCommand& c)
    {
        domain::ChainAddress addr {};
        if (! resolveDeviceAddress(c.a, c.b, sh.scene(), sh.track(), addr))
            return false;
        if (sh.ctx.host == nullptr)
            return false;
        switch (static_cast<gui::screens::DeviceScope>(c.a))
        {
        case gui::screens::DeviceScope::Track:
            if (c.b == 0)
                return sh.ctx.host->open("track.fx1");
            if (c.b == 1)
                return sh.ctx.host->open("track.fx2");
            return false;
        case gui::screens::DeviceScope::Master:
            busPage = gui::popups::FxSlot::Master;
            return sh.ctx.host->open("mixer.busFx");
        case gui::screens::DeviceScope::Scene:
            busPage = gui::popups::FxSlot::Send;
            return sh.ctx.host->open("mixer.busFx");
        }
        return false;
    }
};
} // namespace

void registerEffects(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<EffectsPart>(sh);
    r.addValues(&part->keys);
    part->plugins.registerWith(r);
    sh.fx = &part->keys;
    r.addView("fx.slots", [part] { return static_cast<const void*>(part->fillSlots()); });
    r.addView("fx.select", [part] { return static_cast<const void*>(part->fillSelect()); });
    r.addView("fx.presets", [part] { return static_cast<const void*>(part->fillPresets()); });
    r.addView("fx.live", [part] { return static_cast<const void*>(part->fillLive()); });
    r.addView("device.chain", [part] { return static_cast<const void*>(part->fillDeviceChain()); });
    r.addCommand("device.toggleBypass", [part](const gui::UiCommand& c) { return part->toggleDeviceBypass(c); });
    r.addCommand("device.openSlot", [part](const gui::UiCommand& c) { return part->openDeviceSlot(c); });
    r.addCommand("fx.meter", [part](const gui::UiCommand& c) { return part->meter(c); });
    r.addCommand("fx.select", [part](const gui::UiCommand& c) { return part->choose(c); });
    r.addCommand("fx.toggleBypass",
                 [part](const gui::UiCommand& c)
                 {
                     const int slot = c.a & 3, scene = c.b & (base::kScenes - 1), track = c.c & (base::kTracks - 1);
                     const bool on = domain::fxSlotOf(part->sh.project(), slot, scene, track).bypass;
                     return domain::setFxBypass(part->sh.bus(), slot, scene, track, ! on);
                 });
    r.addCommand("fx.setMode",
                 [part](const gui::UiCommand& c)
                 {
                     const auto scope = base::Scope::ofScene(base::SceneIndex{c.a & (base::kScenes - 1)});
                     part->sh.bus().execute(std::make_unique<edit::SetParam>(
                         params::ParamId::RoutingFxMode, scope, std::clamp(c.b, 0, 2), edit::Coalesce::No));
                     return true;
                 });
    if (! r.hasCommand("mixer.busPage")) // the MIXER part may own it: SELECT FX then lists SEND unless told
        r.addCommand("mixer.busPage",
                     [part](const gui::UiCommand& c)
                     {
                         part->busPage = c.a == 1 ? gui::popups::FxSlot::Master : gui::popups::FxSlot::Send;
                         return true;
                     });
}
} // namespace app::track
