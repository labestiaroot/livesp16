// EffectsPart Device Slot view, device.* commands, and registerEffects router wiring.
#include "app/views/track/EffectsInternal.h"

#include "app/PluginHost.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/fx/FxModel.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace app::track
{
const gui::screens::DeviceSlotView* EffectsPart::fillDeviceSlot()
{
    const int rack = effectiveRack();
    const int track = effectiveTrack();
    const int scopeInt = static_cast<int>(activeScope);
    domain::ChainAddress addr{};
    if (! resolveDeviceAddress(scopeInt, activeUnit, rack, track, addr))
    {
        activeScope = gui::screens::DeviceScope::Track;
        activeBus = -1;
        activeUnit = 0;
        addr = {domain::ChainTarget::Track, static_cast<std::uint8_t>(effectiveTrack()), 0};
    }
    deviceSlot = {};
    deviceSlot.scope = static_cast<int>(activeScope);
    deviceSlot.rack = rack;
    deviceSlot.bus = effectiveBus(activeScope);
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
    deviceSlot.sidechainTap = static_cast<std::uint8_t>(m.sidechain.tap);
    deviceSlot.afsActive = sh.project().settings.afs.enabled;
    std::uint32_t h = 2166136261u;
    h = (h ^ static_cast<std::uint32_t>(deviceSlot.globalSlot << 8 | rack)) * 16777619u;
    h = (h ^ (static_cast<std::uint32_t>(m.type) << 3 | (m.bypass ? 2u : 0u) | (m.sync ? 1u : 0u))) * 16777619u;
    h = (h ^ static_cast<std::uint32_t>(std::lround(m.params[5] * 1000.0))) * 16777619u;
    if (m.type == model::EffectType::Plugin)
        h = (h ^ plugins.chainChanges(addr, rack)) * 16777619u;
    h = (h ^
         static_cast<std::uint32_t>(deviceSlot.sidechainKind << 11 | static_cast<int>(deviceSlot.sidechainTap) << 9 |
                                    deviceSlot.sidechainIndex << 5 | (deviceSlot.sidechainRack + 1))) *
        16777619u;
    h = (h ^ static_cast<std::uint32_t>(deviceSlot.mode)) * 16777619u;
    h = (h ^ (deviceSlot.afsActive ? 1u : 0u)) * 16777619u;
    deviceSlot.changes = h;
    return &deviceSlot;
}

bool EffectsPart::toggleDeviceBypass(const gui::UiCommand& c)
{
    const bool home = onHomeScreen();
    const int scene = (c.c > 0 && c.c <= base::kScenes) ? (c.c - 1) : (home ? sh.scene() : effectiveRack());
    const int track = home ? sh.track() : effectiveTrack();
    domain::ChainAddress addr{};
    if (! resolveDeviceAddress(c.a, c.b, scene, track, addr))
        return false;
    const auto& cur = domain::chainSlotOf(sh.project(), scene, addr);
    return domain::setChainFxBypass(sh.bus(), scene, addr, ! cur.bypass);
}

bool EffectsPart::selectDeviceFx(const gui::UiCommand& c)
{
    if (choices[0].empty())
        buildLists();
    const int rack = effectiveRack();
    domain::ChainAddress addr{};
    if (! resolveDeviceAddress(c.a, c.b, rack, effectiveTrack(), addr))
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

bool EffectsPart::insertDeviceFx(const gui::UiCommand& c)
{
    if (choices[0].empty())
        buildLists();
    const int rack = effectiveRack();
    domain::ChainAddress addr{};
    if (! resolveDeviceAddress(c.a, c.b, rack, effectiveTrack(), addr))
        return false;
    const auto& l = lists[static_cast<std::size_t>(kindOfTarget(addr.target))];
    if (c.c < 0 || c.c >= static_cast<int>(l.size()) || l[static_cast<std::size_t>(c.c)] == nullptr)
        return false;
    const auto type = engine::fxbank::effectTypeOf(l[static_cast<std::size_t>(c.c)]->id);
    if (sh.ctx.plugins != nullptr)
        sh.ctx.plugins->snapshotChainStates(rack, addr.target, static_cast<int>(addr.busIndex));
    std::string err;
    if (! domain::insertDevice(sh.bus(), rack, addr, type, &err))
    {
        toastError(err);
        return false;
    }
    return true;
}

bool EffectsPart::setDeviceSidechain(const gui::UiCommand& c)
{
    const int rack = effectiveRack();
    domain::ChainAddress addr{};
    if (! resolveDeviceAddress(c.a, c.b, rack, effectiveTrack(), addr))
        return false;
    model::SidechainSource src{};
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

bool EffectsPart::openDeviceSlot(const gui::UiCommand& c)
{
    int scopeVal = c.a;
    int unitIndex = c.b;
    const bool isGlobal = (c.a >= 5 && c.a < domain::kTotalLogicalFxSlots);
    int rack = (c.c > 0 && c.c <= base::kRacks) ? (c.c - 1) : sh.scene();
    int pinnedRack = (c.c > 0 && c.c <= base::kRacks) ? (c.c - 1) : -1;
    int track = sh.track();
    int pinnedBus = -1;
    if (isGlobal)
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
            pinnedRack = decoded.busIndex;
            break;
        case domain::ChainTarget::Track:
            scopeVal = static_cast<int>(gui::screens::DeviceScope::Track);
            track = decoded.busIndex;
            pinnedBus = decoded.busIndex;
            break;
        case domain::ChainTarget::Send:
            scopeVal = static_cast<int>(decoded.busIndex == 1 ? gui::screens::DeviceScope::SendB
                                                              : gui::screens::DeviceScope::SendA);
            break;
        }
    }
    domain::ChainAddress addr{};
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
        setPinnedRack(pinnedRack);
        activeBus = pinnedBus;
        activeUnit = unitIndex;
        return sh.ctx.host->open("device.fx");
    case gui::screens::DeviceScope::Scene:
        // Rack Bus (96..159): open Rack Bus Device Chain, never Send.
        activeScope = gui::screens::DeviceScope::Scene;
        setPinnedRack(pinnedRack);
        activeBus = -1;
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
        setPinnedRack(pinnedRack);
        activeBus = -1;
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
        setPinnedRack(pinnedRack);
        activeBus = -1;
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
        setPinnedRack(pinnedRack);
        activeBus = -1;
        activeUnit = unitIndex;
        return sh.ctx.host->open("device.fx");
    }
    return false;
}

void registerEffects(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<EffectsPart>(sh);
    r.addValues(&part->keys);
    part->plugins.registerWith(r);
    sh.fx = &part->keys;
    r.addView(params::RouteId::FxSlots, [part] { return static_cast<const void*>(part->fillSlots()); });
    r.addView(params::RouteId::FxSelect, [part] { return static_cast<const void*>(part->fillSelect()); });
    r.addView(params::RouteId::FxPresets, [part] { return static_cast<const void*>(part->fillPresets()); });
    r.addView(params::RouteId::FxLive, [part] { return static_cast<const void*>(part->fillLive()); });
    r.addView(params::RouteId::DeviceChain, [part] { return static_cast<const void*>(part->fillDeviceChain()); });
    r.addView(params::RouteId::DeviceMatrix, [part] { return static_cast<const void*>(part->fillDeviceMatrix()); });
    r.addView(params::RouteId::FxDeviceSlot, [part] { return static_cast<const void*>(part->fillDeviceSlot()); });
    r.addCommand("device.matrix.select", [part](const gui::UiCommand& c) { return part->matrixSelect(c); });
    r.addCommand("device.matrix.open", [part](const gui::UiCommand& c) { return part->matrixOpen(c); });
    r.addCommand("device.matrix.toggleBypass", [part](const gui::UiCommand& c) { return part->matrixToggleBypass(c); });
    r.addCommand("device.matrix.move", [part](const gui::UiCommand& c) { return part->matrixMove(c); });
    r.addCommand("device.matrix.setRack", [part](const gui::UiCommand& c) { return part->matrixSetRack(c); });
    r.addCommand("device.matrix.setOutput", [part](const gui::UiCommand& c) { return part->matrixSetOutput(c); });
    r.addCommand("device.toggleBypass", [part](const gui::UiCommand& c) { return part->toggleDeviceBypass(c); });
    r.addCommand("device.select", [part](const gui::UiCommand& c) { return part->selectDeviceFx(c); });
    r.addCommand("device.pluginSelect",
                 [part](const gui::UiCommand& c)
                 {
                     const int rack = part->effectiveRack();
                     domain::ChainAddress addr{};
                     if (! EffectsPart::resolveDeviceAddress(c.a, c.b, rack, part->effectiveTrack(), addr))
                         return false;
                     return part->plugins.chooseChain(rack, addr, c.c);
                 });
    r.addCommand("device.insert", [part](const gui::UiCommand& c) { return part->insertDeviceFx(c); });
    r.addCommand("device.remove",
                 [part](const gui::UiCommand& c)
                 {
                     const int rack = part->effectiveRack();
                     domain::ChainAddress addr{};
                     if (! EffectsPart::resolveDeviceAddress(c.a, c.b, rack, part->effectiveTrack(), addr))
                         return false;
                     if (part->sh.ctx.plugins != nullptr)
                         part->sh.ctx.plugins->snapshotChainStates(rack, addr.target, static_cast<int>(addr.busIndex));
                     return domain::removeDevice(part->sh.bus(), rack, addr);
                 });
    r.addCommand(
        "device.move",
        [part](const gui::UiCommand& c)
        {
            const int rack = part->effectiveRack();
            domain::ChainAddress addr{};
            if (! EffectsPart::resolveDeviceAddress(c.a, c.b, rack, part->effectiveTrack(), addr))
                return false;
            if (part->sh.ctx.plugins != nullptr)
                part->sh.ctx.plugins->snapshotChainStates(rack, addr.target, static_cast<int>(addr.busIndex));
            if (! domain::moveDevice(part->sh.bus(), rack, addr.target, static_cast<int>(addr.busIndex), c.b, c.c))
                return false;
            const int cap = domain::chainCapacity(addr.target);
            if (cap > 0)
                part->activeUnit = std::clamp(c.c, 0, cap - 1);
            return true;
        });
    r.addCommand("device.setScope",
                 [part](const gui::UiCommand& c)
                 {
                     const int scopeInt = std::clamp(c.a, 0, 4);
                     part->activeScope = static_cast<gui::screens::DeviceScope>(scopeInt);
                     part->setPinnedRack(-1);
                     part->activeBus = -1;
                     part->activeUnit = 0;
                     return true;
                 });
    r.addCommand("device.selectUnit",
                 [part](const gui::UiCommand& c)
                 {
                     const int curScene = part->sh.scene();
                     const int rack = (c.c > 0 && c.c <= base::kRacks) ? (c.c - 1) : part->effectiveRack();
                     domain::ChainAddress addr{};
                     if (! EffectsPart::resolveDeviceAddress(c.a, c.b, rack, part->effectiveTrack(), addr))
                         return false;
                     part->activeScope = static_cast<gui::screens::DeviceScope>(c.a);
                     if (c.c > 0 && c.c <= base::kRacks)
                         part->setPinnedRack((part->pinnedRackState() < 0 && rack == curScene) ? -1 : rack);
                     if (part->activeScope != gui::screens::DeviceScope::Track)
                         part->activeBus = -1;
                     part->activeUnit = static_cast<int>(addr.unitIndex);
                     return true;
                 });
    r.addCommand("device.setSidechain", [part](const gui::UiCommand& c) { return part->setDeviceSidechain(c); });
    r.addCommand("device.stepUnit",
                 [part](const gui::UiCommand& c)
                 {
                     domain::ChainAddress addr{};
                     const int rack = part->effectiveRack();
                     if (! EffectsPart::resolveDeviceAddress(static_cast<int>(part->activeScope), 0, rack,
                                                             part->effectiveTrack(), addr))
                         return false;
                     const int cap = domain::chainCapacity(addr.target);
                     if (cap <= 0)
                         return false;
                     part->activeUnit = ((part->activeUnit + c.a) % cap + cap) % cap;
                     return true;
                 });
    r.addCommand("device.openSlot", [part](const gui::UiCommand& c) { return part->openDeviceSlot(c); });
    r.addCommand("device.openDefault",
                 [part](const gui::UiCommand&)
                 {
                     part->activeScope = gui::screens::DeviceScope::Track;
                     part->setPinnedRack(-1);
                     part->activeBus = -1;
                     part->activeUnit = 0;
                     return true;
                 });
    if (! r.hasCommand("devices.open"))
        r.addCommand("devices.open",
                     [part](const gui::UiCommand&)
                     {
                         part->activeScope = gui::screens::DeviceScope::Track;
                         part->setPinnedRack(-1);
                         part->activeBus = -1;
                         part->activeUnit = 0;
                         return part->sh.ctx.host != nullptr && part->sh.ctx.host->open("device.fx");
                     });
    r.addCommand("fx.meter", [part](const gui::UiCommand& c) { return part->meter(c); });
    r.addCommand("fx.select", [part](const gui::UiCommand& c) { return part->choose(c); });
    r.addCommand("fx.type", [part](const gui::UiCommand& c) { return part->setType(c); });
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
                     part->sh.bus().execute(
                         std::make_unique<edit::SetParam>(params::ParamId::RoutingFxMode, base::Scope::project(),
                                                          std::clamp(c.b, 0, 2), edit::Coalesce::No));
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
