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
    int busPageIdx = 0; // 0 = Send A, 1 = Master, 2 = Send B
    gui::screens::FxLiveView live;
    gui::screens::DeviceChainView deviceChain;
    gui::screens::DeviceSlotView deviceSlot;
    std::array<std::array<std::string, base::kTrackChainMax>, 5> devicePluginNames;
    // PRESETS of the four slots (FxPresetSource; a PLUGIN slot's through the plug-in's source).
    std::array<std::unique_ptr<FxPresetSource>, kSlots> presetSources;
    gui::screens::FxPresetsView presetsView;
    int metered = -1;         // logical slot (0..173) currently metered, -1 = none
    int meteredPhysical = -1; // physical sparse slot (0..461), -1 = none
    int meteredRack = 0;
    bool meteredNonFocused = false;
    gui::screens::DeviceScope activeScope = gui::screens::DeviceScope::Track;
    int activeRack = -1; // -1 = follow sh.scene()
    int activeBus = 0;
    int activeUnit = 0;

    void toastError(const std::string& err)
    {
        if (err.empty())
            return;
        sh.toast(err);
        if (sh.ctx.host != nullptr)
            sh.ctx.host->state().notice.set(err);
    }

    static int kindOf(int slot) noexcept { return slot < 2 ? 0 : slot - 1; }
    static int kindOfTarget(domain::ChainTarget t) noexcept
    {
        switch (t)
        {
        case domain::ChainTarget::Track:
        case domain::ChainTarget::Rack: return 0;
        case domain::ChainTarget::Send: return 1;
        case domain::ChainTarget::Master: return 2;
        }
        return 0;
    }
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

    void fillChainSlotView(FxSlotView& v, const domain::ChainAddress& addr, int scene)
    {
        v = {};
        const auto& s = domain::chainSlotOf(sh.project(), scene, addr);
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
                keys.knobKey(addr, *d, d->params[static_cast<std::size_t>(n)], s.sync);
        const int count = std::min<int>(static_cast<int>(d->options.size()), base::kKnobs);
        for (int i = 0; i < count; ++i)
        {
            auto& o = v.options[static_cast<std::size_t>(i)];
            o.key = keys.optionKey(addr, d->options[static_cast<std::size_t>(i)]);
            const auto* spec = keys.spec(o.key);
            if (spec == nullptr)
                continue;
            o.cell = i;
            o.control = spec->kind == gui::ColumnSpec::Kind::Bool ? FxOptionView::Control::Toggle
                        : spec->maxValue <= 3                     ? FxOptionView::Control::Segmented
                                                                  : FxOptionView::Control::Selector;
        }
        if (const auto* mix = keys.spec(v.columns[base::kKnobs - 1]))
        {
            const int tr = addr.target == domain::ChainTarget::Track ? static_cast<int>(addr.busIndex) : 0;
            const std::uint16_t scope = gui::UiState::packTrackScope(scene, tr);
            const float now = keys.get(v.columns[base::kKnobs - 1], scope);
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
        const domain::ChainAddress sendBAddr {domain::ChainTarget::Send, 1, 0};
        fillChainSlotView(slots.sendB, sendBAddr, scene);
        const auto& sb = domain::chainSlotOf(sh.project(), scene, sendBAddr);
        h = (h ^ (static_cast<std::uint32_t>(sb.type) << 2 | (sb.bypass ? 2u : 0u) | (sb.sync ? 1u : 0u))) * 16777619u;
        h = (h ^ static_cast<std::uint32_t>(scene << 4 | track)) * 16777619u;
        slots.busPage = busPageIdx;
        slots.changes = h;
        slots.mode = static_cast<gui::screens::FxMode>(sh.project().routing.fxMode);
        return &slots;
    }

    // fx.meter: a = FxSlot (0..3) or global logical slot (0..173), b = rack/scene (0..15, <0 = current), c = track (0..15).
    // Resolves (rack, logicalSlot) to the 462-slot sparse physical index so Track & Rack FX on non-focused Racks
    // as well as Send A (160..163), Send B (164..167), and Master (168..173) meter cleanly.
    bool meter(const gui::UiCommand& c)
    {
        if (sh.ctx.engine == nullptr)
            return false;
        auto& fx = sh.ctx.engine->engine().fx();
        const auto clearNonFocused = [&]() {
            if (meteredNonFocused && meteredPhysical >= 0 && meteredPhysical < engine::fxbank::kSparseFxSlots)
                fx.physicalSlot(meteredPhysical).setMetered(false);
            meteredNonFocused = false;
        };
        if (c.a < 0)
        {
            clearNonFocused();
            if (metered >= 0)
                sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxMeteredSlot, -1.0f);
            metered = -1;
            meteredPhysical = -1;
            meteredRack = 0;
            return true;
        }

        int rack = (c.b >= 0 && c.b < base::kRacks) ? c.b : sh.scene();
        int logical = -1;
        if (c.a <= 3)
        {
            const int slot = c.a;
            const int track = c.c & (base::kTracks - 1);
            logical = slot < 2 ? engine::fxbank::insertSlot(track, slot)
                               : (slot == 2 ? engine::fxbank::kSendASlotBase : engine::fxbank::kMasterSlotBase);
        }
        else if (c.a < engine::fxbank::kFxSlots)
        {
            logical = c.a;
            if (domain::isRackBusFxSlot(logical))
                rack = (logical - engine::fxbank::kRackSlotBase) / engine::fxbank::kRackUnits;
        }
        else
        {
            return false;
        }

        int phys = -1;
        if (logical < engine::fxbank::kRackSlotBase)
        {
            const int track = logical / engine::fxbank::kInsertUnits;
            const int unit = logical % engine::fxbank::kInsertUnits;
            phys = fx.insertSlotForRack(rack, track, unit);
        }
        else if (logical < engine::fxbank::kSendASlotBase)
        {
            const int rel = logical - engine::fxbank::kRackSlotBase;
            phys = engine::fxbank::sparseRackSlot(rel / engine::fxbank::kRackUnits, rel % engine::fxbank::kRackUnits);
        }
        else if (logical < engine::fxbank::kSendBSlotBase)
        {
            phys = engine::fxbank::sparseSendASlot(logical - engine::fxbank::kSendASlotBase);
        }
        else if (logical < engine::fxbank::kMasterSlotBase)
        {
            phys = engine::fxbank::sparseSendBSlot(logical - engine::fxbank::kSendBSlotBase);
        }
        else
        {
            phys = engine::fxbank::sparseMasterSlot(logical - engine::fxbank::kMasterSlotBase);
        }

        const bool isTrackSlot = logical < engine::fxbank::kRackSlotBase;
        const bool nonFocusedTrack = isTrackSlot && rack != fx.focusedRack();
        if (nonFocusedTrack)
        {
            if (meteredNonFocused && meteredPhysical >= 0 && meteredPhysical != phys &&
                meteredPhysical < engine::fxbank::kSparseFxSlots)
                fx.physicalSlot(meteredPhysical).setMetered(false);
            if (! meteredNonFocused && metered >= 0)
                sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxMeteredSlot, -1.0f);
            if (phys >= 0 && phys < engine::fxbank::kSparseFxSlots)
                fx.physicalSlot(phys).setMetered(true);
            metered = logical;
            meteredPhysical = phys;
            meteredRack = rack;
            meteredNonFocused = true;
            return true;
        }

        const bool wasNonFocused = meteredNonFocused;
        clearNonFocused();
        if (logical != metered || wasNonFocused || phys != meteredPhysical)
        {
            if (! sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxMeteredSlot, static_cast<float>(logical)))
                return false;
        }
        metered = logical;
        meteredPhysical = phys;
        meteredRack = rack;
        return true;
    }

    const gui::screens::FxLiveView* fillLive()
    {
        live = {};
        if (sh.ctx.engine == nullptr || metered < 0)
            return nullptr;
        const auto feed = sh.ctx.engine->feed();
        if (meteredNonFocused)
        {
            if (meteredPhysical < 0 || meteredPhysical >= engine::fxbank::kSparseFxSlots)
                return &live;
            const auto& proc = sh.ctx.engine->engine().fx().physicalSlot(meteredPhysical);
            live.valid = true;
            live.in = {proc.inPeak(), proc.inPeak()};
            live.out = {proc.outPeak(), proc.outPeak()};
            live.telemetry = {proc.telemetry(0), proc.telemetry(1)};
            live.triggerMask = feed.fx.triggerFlash;
            return &live;
        }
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
        std::string err;
        if (! domain::selectFxType(sh.bus(), slot, scene, track, type, &err))
        {
            if (! err.empty())
            {
                toastError(err);
                return false;
            }
        }
        return true;
    }

    static bool resolveDeviceAddress(int scopeVal, int unitIndex, int scene, int track,
                                     domain::ChainAddress& out) noexcept
    {
        if (scopeVal < 0 || scopeVal > 4 || unitIndex < 0)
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
        case gui::screens::DeviceScope::SendA:
            if (unitIndex >= base::kSendChainMax)
                return false;
            out = {domain::ChainTarget::Send, 0, static_cast<std::uint8_t>(unitIndex)};
            return true;
        case gui::screens::DeviceScope::SendB:
            if (unitIndex >= base::kSendChainMax)
                return false;
            out = {domain::ChainTarget::Send, 1, static_cast<std::uint8_t>(unitIndex)};
            return true;
        }
        return false;
    }

    void fillDeviceScopeView(gui::screens::DeviceChainScopeView& scopeView, int pluginCacheIdx,
                             domain::ChainTarget target, int busIndex, int capacity, int scene, std::uint32_t& h)
    {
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
                devicePluginNames[static_cast<std::size_t>(pluginCacheIdx)][ui] = s.plugin.name;
                dst.name = devicePluginNames[static_cast<std::size_t>(pluginCacheIdx)][ui];
            }
            else
            {
                dst.name = d->name;
            }
            keys.fillSlotPages(target, busIndex, u, *d, s.sync, dst.page1, dst.page2, dst.pageCount);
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
        fillDeviceScopeView(deviceChain.scopes[0], 0, domain::ChainTarget::Master, 0, base::kMasterChainMax, scene, h);
        fillDeviceScopeView(deviceChain.scopes[1], 1, domain::ChainTarget::Rack, scene, base::kRackChainMax, scene, h);
        fillDeviceScopeView(deviceChain.scopes[2], 2, domain::ChainTarget::Track, track, base::kTrackChainMax, scene, h);
        fillDeviceScopeView(deviceChain.sendA, 3, domain::ChainTarget::Send, 0, base::kSendChainMax, scene, h);
        fillDeviceScopeView(deviceChain.sendB, 4, domain::ChainTarget::Send, 1, base::kSendChainMax, scene, h);
        deviceChain.changes = h;
        return &deviceChain;
    }

    const gui::screens::DeviceSlotView* fillDeviceSlot()
    {
        const int rack = (activeRack >= 0 && activeRack < base::kRacks) ? activeRack : sh.scene();
        const int track = (activeScope == gui::screens::DeviceScope::Track && activeBus >= 0 && activeBus < base::kTracks)
                              ? activeBus
                              : sh.track();
        const int scopeInt = static_cast<int>(activeScope);
        domain::ChainAddress addr {};
        if (! resolveDeviceAddress(scopeInt, activeUnit, rack, track, addr))
        {
            activeScope = gui::screens::DeviceScope::Track;
            activeUnit = 0;
            addr = {domain::ChainTarget::Track, static_cast<std::uint8_t>(track), 0};
        }
        deviceSlot = {};
        deviceSlot.scope = static_cast<int>(activeScope);
        deviceSlot.rack = rack;
        deviceSlot.bus = static_cast<int>(addr.busIndex);
        deviceSlot.unit = static_cast<int>(addr.unitIndex);
        deviceSlot.capacity = domain::chainCapacity(addr.target);
        deviceSlot.globalSlot = domain::toGlobalFxSlot(addr);
        deviceSlot.mode = static_cast<gui::screens::FxMode>(sh.project().routing.fxMode);
        if (addr.target == domain::ChainTarget::Send)
            deviceSlot.activeInMode = deviceSlot.mode != gui::screens::FxMode::Master;
        else if (addr.target == domain::ChainTarget::Master)
            deviceSlot.activeInMode = deviceSlot.mode != gui::screens::FxMode::Send;
        else
            deviceSlot.activeInMode = true;
        fillChainSlotView(deviceSlot.slot, addr, rack);
        const auto& m = domain::chainSlotOf(sh.project(), rack, addr);
        deviceSlot.sidechainKind = static_cast<int>(m.sidechain.kind);
        deviceSlot.sidechainIndex = static_cast<int>(m.sidechain.index);
        deviceSlot.sidechainRack = static_cast<int>(m.sidechain.rack);
        std::uint32_t h = 2166136261u;
        h = (h ^ static_cast<std::uint32_t>(deviceSlot.globalSlot << 8 | rack)) * 16777619u;
        h = (h ^ (static_cast<std::uint32_t>(m.type) << 3 | (m.bypass ? 2u : 0u) | (m.sync ? 1u : 0u))) * 16777619u;
        h = (h ^ static_cast<std::uint32_t>(deviceSlot.sidechainKind << 12 | deviceSlot.sidechainIndex << 4 |
                                           (deviceSlot.sidechainRack + 1))) *
            16777619u;
        h = (h ^ static_cast<std::uint32_t>(deviceSlot.mode)) * 16777619u;
        deviceSlot.changes = h;
        return &deviceSlot;
    }

    bool toggleDeviceBypass(const gui::UiCommand& c)
    {
        const int scene = (c.c > 0 && c.c <= base::kScenes) ? (c.c - 1) : sh.scene();
        const int track = sh.track();
        domain::ChainAddress addr {};
        if (! resolveDeviceAddress(c.a, c.b, scene, track, addr))
            return false;
        const auto& cur = domain::chainSlotOf(sh.project(), scene, addr);
        return domain::setChainFxBypass(sh.bus(), scene, addr, ! cur.bypass);
    }

    bool selectDeviceFx(const gui::UiCommand& c)
    {
        if (choices[0].empty())
            buildLists();
        const int rack = (activeRack >= 0 && activeRack < base::kRacks) ? activeRack : sh.scene();
        domain::ChainAddress addr {};
        if (! resolveDeviceAddress(c.a, c.b, rack, sh.track(), addr))
            return false;
        const auto& l = lists[static_cast<std::size_t>(kindOfTarget(addr.target))];
        if (c.c < 0 || c.c >= static_cast<int>(l.size()))
            return false;
        const auto type = l[static_cast<std::size_t>(c.c)] == nullptr
                              ? model::EffectType::Off
                              : engine::fxbank::effectTypeOf(l[static_cast<std::size_t>(c.c)]->id);
        std::string err;
        if (! domain::selectChainFxType(sh.bus(), rack, addr, type, &err))
        {
            if (! err.empty())
            {
                toastError(err);
                return false;
            }
        }
        return true;
    }

    bool insertDeviceFx(const gui::UiCommand& c)
    {
        if (choices[0].empty())
            buildLists();
        const int rack = (activeRack >= 0 && activeRack < base::kRacks) ? activeRack : sh.scene();
        domain::ChainAddress addr {};
        if (! resolveDeviceAddress(c.a, c.b, rack, sh.track(), addr))
            return false;
        const auto& l = lists[static_cast<std::size_t>(kindOfTarget(addr.target))];
        if (c.c < 0 || c.c >= static_cast<int>(l.size()) || l[static_cast<std::size_t>(c.c)] == nullptr)
            return false;
        const auto type = engine::fxbank::effectTypeOf(l[static_cast<std::size_t>(c.c)]->id);
        std::string err;
        if (! domain::insertDevice(sh.bus(), rack, addr, type, &err))
        {
            toastError(err);
            return false;
        }
        return true;
    }

    bool setDeviceSidechain(const gui::UiCommand& c)
    {
        const int rack = (activeRack >= 0 && activeRack < base::kRacks) ? activeRack : sh.scene();
        domain::ChainAddress addr {};
        if (! resolveDeviceAddress(c.a, c.b, rack, sh.track(), addr))
            return false;
        model::SidechainSource src {};
        src.kind = static_cast<model::BusKind>(c.c & 0x7);
        src.index = static_cast<std::uint8_t>((c.c >> 4) & (base::kTracks - 1));
        src.tap = static_cast<model::SidechainTap>((c.c >> 8) & 0x3);
        const int encodedRack = (c.c >> 12) & 0x1F;
        src.rack = static_cast<std::int8_t>(encodedRack == 0 ? -1 : encodedRack - 1);
        std::string err;
        if (! domain::setDeviceSidechain(sh.bus(), rack, addr, src, &err))
        {
            toastError(err);
            return false;
        }
        return true;
    }

    bool openDeviceSlot(const gui::UiCommand& c)
    {
        int scopeVal = c.a;
        int unitIndex = c.b;
        int rack = (c.c > 0 && c.c <= base::kRacks) ? (c.c - 1) : sh.scene();
        int track = sh.track();
        if (c.a >= 5 && c.a < domain::kTotalLogicalFxSlots)
        {
            const auto decoded = domain::fromGlobalFxSlot(c.a);
            unitIndex = decoded.unitIndex;
            switch (decoded.target)
            {
            case domain::ChainTarget::Master:
                scopeVal = static_cast<int>(gui::screens::DeviceScope::Master);
                break;
            case domain::ChainTarget::Rack:
                scopeVal = static_cast<int>(gui::screens::DeviceScope::Scene);
                rack = decoded.busIndex;
                break;
            case domain::ChainTarget::Track:
                scopeVal = static_cast<int>(gui::screens::DeviceScope::Track);
                track = decoded.busIndex;
                break;
            case domain::ChainTarget::Send:
                scopeVal = static_cast<int>(decoded.busIndex == 1 ? gui::screens::DeviceScope::SendB
                                                                  : gui::screens::DeviceScope::SendA);
                break;
            }
        }
        domain::ChainAddress addr {};
        if (! resolveDeviceAddress(scopeVal, unitIndex, rack, track, addr))
            return false;
        if (sh.ctx.host == nullptr)
            return false;
        const auto scope = static_cast<gui::screens::DeviceScope>(scopeVal);
        switch (scope)
        {
        case gui::screens::DeviceScope::Track:
            if (unitIndex == 0)
                return sh.ctx.host->open("track.fx1");
            if (unitIndex == 1)
                return sh.ctx.host->open("track.fx2");
            activeScope = scope;
            activeRack = rack;
            activeBus = track;
            activeUnit = unitIndex;
            return sh.ctx.host->open("device.fx");
        case gui::screens::DeviceScope::Scene:
            // Rack Bus (96..159): open Rack Bus Device Chain, never Send.
            activeScope = gui::screens::DeviceScope::Scene;
            activeRack = rack;
            activeBus = rack;
            activeUnit = unitIndex;
            return sh.ctx.host->open("device.fx");
        case gui::screens::DeviceScope::SendA:
            if (unitIndex == 0)
            {
                busPage = gui::popups::FxSlot::Send;
                busPageIdx = 0;
                sh.ctx.host->command({"mixer.busPage", 0});
                return sh.ctx.host->open("mixer.busFx");
            }
            activeScope = scope;
            activeRack = rack;
            activeBus = 0;
            activeUnit = unitIndex;
            return sh.ctx.host->open("device.fx");
        case gui::screens::DeviceScope::SendB:
            if (unitIndex == 0)
            {
                busPage = gui::popups::FxSlot::Send;
                busPageIdx = 2;
                sh.ctx.host->command({"mixer.busPage", 2});
                return sh.ctx.host->open("mixer.busFx");
            }
            activeScope = scope;
            activeRack = rack;
            activeBus = 1;
            activeUnit = unitIndex;
            return sh.ctx.host->open("device.fx");
        case gui::screens::DeviceScope::Master:
            if (unitIndex == 0)
            {
                busPage = gui::popups::FxSlot::Master;
                busPageIdx = 1;
                sh.ctx.host->command({"mixer.busPage", 1});
                return sh.ctx.host->open("mixer.busFx");
            }
            activeScope = scope;
            activeRack = rack;
            activeBus = 0;
            activeUnit = unitIndex;
            return sh.ctx.host->open("device.fx");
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
    r.addView("fx.deviceSlot", [part] { return static_cast<const void*>(part->fillDeviceSlot()); });
    r.addCommand("device.toggleBypass", [part](const gui::UiCommand& c) { return part->toggleDeviceBypass(c); });
    r.addCommand("device.select", [part](const gui::UiCommand& c) { return part->selectDeviceFx(c); });
    r.addCommand("device.insert", [part](const gui::UiCommand& c) { return part->insertDeviceFx(c); });
    r.addCommand("device.remove",
                 [part](const gui::UiCommand& c)
                 {
                     const int rack = (part->activeRack >= 0 && part->activeRack < base::kRacks) ? part->activeRack
                                                                                                  : part->sh.scene();
                     domain::ChainAddress addr {};
                     if (! EffectsPart::resolveDeviceAddress(c.a, c.b, rack, part->sh.track(), addr))
                         return false;
                     return domain::removeDevice(part->sh.bus(), rack, addr);
                 });
    r.addCommand("device.move",
                 [part](const gui::UiCommand& c)
                 {
                     const int rack = (part->activeRack >= 0 && part->activeRack < base::kRacks) ? part->activeRack
                                                                                                  : part->sh.scene();
                     domain::ChainAddress addr {};
                     if (! EffectsPart::resolveDeviceAddress(c.a, c.b, rack, part->sh.track(), addr))
                         return false;
                     return domain::moveDevice(part->sh.bus(), rack, addr.target, static_cast<int>(addr.busIndex), c.b,
                                               c.c);
                 });
    r.addCommand("device.setSidechain", [part](const gui::UiCommand& c) { return part->setDeviceSidechain(c); });
    r.addCommand("device.stepUnit",
                 [part](const gui::UiCommand& c)
                 {
                     domain::ChainAddress addr {};
                     const int rack = (part->activeRack >= 0 && part->activeRack < base::kRacks) ? part->activeRack
                                                                                                  : part->sh.scene();
                     if (! EffectsPart::resolveDeviceAddress(static_cast<int>(part->activeScope), 0, rack,
                                                             part->sh.track(), addr))
                         return false;
                     const int cap = domain::chainCapacity(addr.target);
                     if (cap <= 0)
                         return false;
                     part->activeUnit = ((part->activeUnit + c.a) % cap + cap) % cap;
                     return true;
                 });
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
                     part->sh.bus().execute(std::make_unique<edit::SetParam>(
                         params::ParamId::RoutingFxMode, base::Scope::project(), std::clamp(c.b, 0, 2),
                         edit::Coalesce::No));
                     return true;
                 });
    if (! r.hasCommand("mixer.busPage")) // the MIXER part may own it: SELECT FX then lists SEND unless told
        r.addCommand("mixer.busPage",
                     [part](const gui::UiCommand& c)
                     {
                         part->busPageIdx = std::clamp(c.a, 0, 2);
                         part->busPage = c.a == 1 ? gui::popups::FxSlot::Master : gui::popups::FxSlot::Send;
                         return true;
                     });
}
} // namespace app::track
