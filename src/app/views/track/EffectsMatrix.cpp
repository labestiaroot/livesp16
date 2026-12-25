// EffectsPart Device Chain and Device Matrix view builders and matrix.* commands.
#include "app/views/track/EffectsInternal.h"

#include "app/ExtAudioHost.h"
#include "app/PluginHost.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "fx/effects/Plugin.h"
#include "gui/widgets/EffectIcon.h"
#include "params/Params.h"

#include <algorithm>
#include <memory>

namespace app::track
{
void EffectsPart::fillDeviceScopeView(gui::screens::DeviceChainScopeView& scopeView, int pluginCacheIdx,
                                      domain::ChainTarget target, int busIndex, int capacity, int scene,
                                      std::uint32_t& h)
{
    const auto cacheIdx = static_cast<std::size_t>(pluginCacheIdx);
    scopeView.capacity = capacity;
    for (int u = 0; u < base::kTrackChainMax; ++u)
    {
        const auto ui = static_cast<std::size_t>(u);
        auto& dst = scopeView.slots[ui];
        auto& pageCache = deviceSlotPageCache[cacheIdx][ui];
        if (u >= capacity)
        {
            dst = {};
            dst.available = false;
            pageCache = {};
            continue;
        }
        dst.available = true;
        const domain::ChainAddress addr{target, static_cast<std::uint8_t>(busIndex), static_cast<std::uint8_t>(u)};
        const auto& s = domain::chainSlotOf(sh.project(), scene, addr);
        dst.bypass = s.bypass;
        dst.sidechain = s.sidechain.isActive();
        h = (h ^ (static_cast<std::uint32_t>(s.type) << 3 | (s.bypass ? 4u : 0u) | (s.sync ? 2u : 0u) |
                  (dst.sidechain ? 1u : 0u))) *
            16777619u;
        const auto* d = descriptorOf(s);
        if (d == nullptr || s.type == model::EffectType::Off)
        {
            dst = {};
            dst.available = true;
            dst.bypass = s.bypass;
            dst.sidechain = false;
            dst.pageCount = 1;
            pageCache = {};
            continue;
        }
        dst.effect = d->id;
        dst.icon = gui::iconIdFor(d->id);
        h = (h ^ static_cast<std::uint32_t>(dst.icon.size())) * 16777619u;
        if (s.type == model::EffectType::Plugin && ! s.plugin.name.empty())
        {
            auto& nameCache = devicePluginNames[cacheIdx][ui];
            nameCache.set(s.plugin.name);
            dst.name = nameCache.view();
        }
        else
        {
            dst.name = d->name;
        }
        const bool isPlugin = fx::isPluginEffect(*d);
        if (isPlugin || pageCache.target != target || pageCache.busIndex != busIndex || pageCache.desc != d ||
            pageCache.sync != s.sync)
        {
            keys.fillSlotPages(target, busIndex, u, *d, s.sync, dst.page1, dst.page2, dst.pageCount);
            pageCache = {target, busIndex, d, s.sync};
        }
        if (isPlugin)
        {
            plugins.chainColumns(addr, scene, dst.page1[base::kKnobs - 1], dst.page1);
            h = (h ^ plugins.chainChanges(addr, scene)) * 16777619u;
        }
    }
}

const gui::screens::DeviceChainView* EffectsPart::fillDeviceChain()
{
    const bool devTarget = useDeviceTarget();
    const int scene = devTarget ? effectiveRack() : sh.scene();
    const int track = devTarget ? effectiveTrack() : sh.track();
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

void EffectsPart::fillMatrixSlot(gui::screens::DeviceMatrixSlot& dst, const model::EffectSlot& s,
                                 std::uint32_t& h) const noexcept
{
    dst = {};
    dst.available = true;
    dst.bypass = s.bypass;
    dst.isPlugin = (s.type == model::EffectType::Plugin);
    dst.sidechain = s.sidechain.isActive();
    h = (h ^ (static_cast<std::uint32_t>(s.type) << 3 | (s.bypass ? 4u : 0u) | (s.sync ? 2u : 0u) |
              (dst.sidechain ? 1u : 0u))) *
        16777619u;
    const auto* d = descriptorOf(s);
    if (d == nullptr || s.type == model::EffectType::Off)
    {
        dst.occupied = false;
        return;
    }
    dst.occupied = true;
    dst.effect.set(d->id);
    if (s.type == model::EffectType::Plugin && ! s.plugin.name.empty())
        dst.name.set(s.plugin.name);
    else
        dst.name.set(d->name);
}

const gui::screens::DeviceMatrixView* EffectsPart::fillDeviceMatrix() noexcept
{
    const auto& proj = sh.project();
    const int selRack = effectiveMatrixRack();
    std::uint32_t h = 2166136261u;
    h = (h ^ static_cast<std::uint32_t>(selRack)) * 16777619u;

    deviceMatrix = {};
    deviceMatrix.hasRackTrackInfo = true;
    deviceMatrix.selectedRack = selRack;
    deviceMatrix.activeChains = domain::activeTrackFxChainCount(proj);
    deviceMatrix.maxChains = base::kMaxActiveTrackChains;

    const auto& selScene = proj.scenes[static_cast<std::size_t>(selRack)];
    bool selAnySolo = false;
    for (const auto& tr : selScene.tracks)
        selAnySolo |= tr.solo;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const auto& tr = selScene.tracks[ti];
        for (int u = 0; u < base::kTrackChainMax; ++u)
            fillMatrixSlot(deviceMatrix.tracks[ti][static_cast<std::size_t>(u)], tr.chainSlot(u), h);

        auto& outRow = deviceMatrix.trackOutputs[ti];
        outRow.output = static_cast<std::uint8_t>(
            std::clamp(static_cast<int>(tr.output), 0, static_cast<int>(model::OutputAssign::Mono8)));
        outRow.colour = static_cast<std::uint8_t>((tr.colour & (base::kTracks - 1)) + 1);
        outRow.isThru = (tr.type == model::TrackType::Thru);
        outRow.thruBypass = tr.thruBypass;
        outRow.muted = domain::effectiveTrackMuted(tr.mute, tr.solo, selAnySolo);
        outRow.soloed = tr.solo;
        outRow.hasContent = tr.type != model::TrackType::Sample ||
                            (! tr.playback.sample.empty() && proj.sample(tr.playback.sample) != nullptr);
        if (! tr.name.empty())
            outRow.name.set(tr.name);
        else if (tr.type == model::TrackType::Sample && ! tr.playback.sample.empty())
        {
            if (const auto* ref = proj.sample(tr.playback.sample); ref != nullptr && ! ref->name.empty())
                outRow.name.set(ref->name);
            else
                outRow.name.format("T%02d", t + 1);
        }
        else
            outRow.name.format("T%02d", t + 1);
        h = (h ^ (static_cast<std::uint32_t>(outRow.output) << 9 | static_cast<std::uint32_t>(outRow.colour) << 4 |
                  (outRow.hasContent ? 8u : 0u) | (outRow.muted ? 4u : 0u) | (outRow.soloed ? 2u : 0u) |
                  (outRow.thruBypass ? 1u : 0u))) *
            16777619u;
        for (const char ch : outRow.name.view())
            h = (h ^ static_cast<std::uint32_t>(static_cast<unsigned char>(ch))) * 16777619u;
    }

    int totalDevs = 0;
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        const auto& sc = proj.scenes[ri];
        const auto& rb = sc.bus;
        bool rackHasTrackContent = false;
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& tr = sc.tracks[static_cast<std::size_t>(t)];
            if (tr.type != model::TrackType::Sample ||
                (! tr.playback.sample.empty() && proj.sample(tr.playback.sample) != nullptr))
                rackHasTrackContent = true;
            for (int u = 0; u < base::kTrackChainMax; ++u)
            {
                const auto& fx = tr.chainSlot(u);
                if (fx.type != model::EffectType::Off && ! fx.bypass)
                    ++totalDevs;
            }
        }
        int rackBusDevs = 0;
        for (int u = 0; u < base::kRackChainMax; ++u)
        {
            const auto& fx = rb.chainSlot(u);
            fillMatrixSlot(deviceMatrix.racks[ri][static_cast<std::size_t>(u)], fx, h);
            if (fx.type != model::EffectType::Off && ! fx.bypass)
            {
                ++rackBusDevs;
                ++totalDevs;
            }
        }
        auto& rackOut = deviceMatrix.rackOutputs[ri];
        rackOut.output = static_cast<std::uint8_t>(
            std::clamp(static_cast<int>(rb.output), 0, static_cast<int>(model::OutputAssign::Mono8)));
        rackOut.hasContent = ! rb.name.empty() || ! sc.name.empty() || rackHasTrackContent || rackBusDevs > 0;
        if (! rb.name.empty())
            rackOut.name.set(rb.name);
        else if (! sc.name.empty())
            rackOut.name.set(sc.name);
        else
            rackOut.name.format("R%02d", r + 1);
        h = (h ^ static_cast<std::uint32_t>(rackOut.output)) * 16777619u;
    }

    for (int u = 0; u < base::kSendChainMax; ++u)
    {
        const auto& sA = proj.sendChainSlot(u);
        fillMatrixSlot(deviceMatrix.sendA[static_cast<std::size_t>(u)], sA, h);
        if (sA.type != model::EffectType::Off && ! sA.bypass)
            ++totalDevs;
        const auto& sB = proj.sendBChainSlot(u);
        fillMatrixSlot(deviceMatrix.sendB[static_cast<std::size_t>(u)], sB, h);
        if (sB.type != model::EffectType::Off && ! sB.bypass)
            ++totalDevs;
    }
    for (int u = 0; u < base::kMasterChainMax; ++u)
    {
        const auto& m = proj.masterChainSlot(u);
        fillMatrixSlot(deviceMatrix.master[static_cast<std::size_t>(u)], m, h);
        if (m.type != model::EffectType::Off && ! m.bypass)
            ++totalDevs;
    }
    deviceMatrix.totalActiveDevices = totalDevs;

    const auto& afs = proj.settings.afs;
    deviceMatrix.afs.active = afs.enabled;
    deviceMatrix.afs.targetKind = static_cast<std::uint8_t>(std::clamp(static_cast<int>(afs.targetKind), 0, 2));
    deviceMatrix.afs.rack = std::clamp(afs.targetRack, 0, base::kRacks - 1);
    deviceMatrix.afs.track =
        (afs.targetKind == model::AfsTargetKind::Track && afs.sendTrack >= 0 && afs.sendTrack < base::kTracks)
            ? afs.sendTrack
            : -1;
    deviceMatrix.afs.postFx = (afs.routeMode != model::AfsRouteMode::Pre);
    h = (h ^ static_cast<std::uint32_t>((deviceMatrix.afs.active ? 1u : 0u) |
                                        (static_cast<std::uint32_t>(deviceMatrix.afs.targetKind) << 1) |
                                        (static_cast<std::uint32_t>(deviceMatrix.afs.rack) << 3) |
                                        (static_cast<std::uint32_t>(deviceMatrix.afs.track + 1) << 8))) *
        16777619u;

    bool hasUsbOutputs = false;
    if (sh.ctx.extAudio != nullptr)
    {
        if (const auto st = sh.ctx.extAudio->status();
            st && st->state == audio::DeviceState::Running && st->outputs > 0)
            hasUsbOutputs = true;
    }
    deviceMatrix.hasUsbOutputs = hasUsbOutputs;
    deviceMatrix.assignMode = static_cast<std::uint8_t>(std::clamp(static_cast<int>(proj.routing.assignMode), 0, 1));
    deviceMatrix.headphoneSource = static_cast<std::uint8_t>(std::clamp(proj.routing.headphoneSource, 0, 12));
    deviceMatrix.fxMode = static_cast<std::uint8_t>(std::clamp(static_cast<int>(proj.routing.fxMode), 0, 2));
    deviceMatrix.sendAOutput = static_cast<std::uint8_t>(
        std::clamp(static_cast<int>(proj.settings.sendAOutput), 0, static_cast<int>(model::OutputAssign::Out78)));
    deviceMatrix.sendBOutput = static_cast<std::uint8_t>(
        std::clamp(static_cast<int>(proj.settings.sendBOutput), 0, static_cast<int>(model::OutputAssign::Out78)));
    h = (h ^ static_cast<std::uint32_t>(deviceMatrix.assignMode | (deviceMatrix.headphoneSource << 2) |
                                        (deviceMatrix.fxMode << 8) | (deviceMatrix.hasUsbOutputs ? (1u << 11) : 0u) |
                                        (static_cast<std::uint32_t>(deviceMatrix.sendAOutput) << 12) |
                                        (static_cast<std::uint32_t>(deviceMatrix.sendBOutput) << 16))) *
        16777619u;

    deviceMatrix.targetScope = activeScope;
    deviceMatrix.targetRack = effectiveRack();
    deviceMatrix.targetBus = effectiveBus(activeScope);
    deviceMatrix.targetUnit = activeUnit;
    h = (h ^ static_cast<std::uint32_t>(static_cast<int>(activeScope) | (deviceMatrix.targetRack << 3) |
                                        (deviceMatrix.targetBus << 8) | (activeUnit << 13))) *
        16777619u;

    deviceMatrix.changes = h;
    return &deviceMatrix;
}

// Strict bounds validation for device.matrix.* commands (THREAT-MODEL-PR-D2):
// rejects out-of-range scope/rack/track/slot without bitmask wrapping or silent wrong-slot mutation.
bool EffectsPart::resolveMatrixTarget(int scopeVal, int busOrRack, int unitIndex, int& outRack,
                                      domain::ChainAddress& outAddr) const noexcept
{
    if (scopeVal < 0 || scopeVal > 4 || unitIndex < 0)
        return false;
    switch (static_cast<gui::screens::DeviceScope>(scopeVal))
    {
    case gui::screens::DeviceScope::Master:
        if (unitIndex >= base::kMasterChainMax)
            return false;
        outRack = effectiveMatrixRack();
        outAddr = {domain::ChainTarget::Master, 0, static_cast<std::uint8_t>(unitIndex)};
        return true;
    case gui::screens::DeviceScope::Scene:
        if (busOrRack < 0 || busOrRack >= base::kRacks || unitIndex >= base::kRackChainMax)
            return false;
        outRack = busOrRack;
        outAddr = {domain::ChainTarget::Rack, static_cast<std::uint8_t>(busOrRack),
                   static_cast<std::uint8_t>(unitIndex)};
        return true;
    case gui::screens::DeviceScope::Track:
        if (busOrRack < 0 || busOrRack >= base::kTracks || unitIndex >= base::kTrackChainMax)
            return false;
        outRack = (sh.ctx.host != nullptr && ! useDeviceTarget()) ? std::clamp(sh.scene(), 0, base::kRacks - 1)
                                                                  : effectiveMatrixRack();
        outAddr = {domain::ChainTarget::Track, static_cast<std::uint8_t>(busOrRack),
                   static_cast<std::uint8_t>(unitIndex)};
        return true;
    case gui::screens::DeviceScope::SendA:
        if (unitIndex >= base::kSendChainMax)
            return false;
        outRack = effectiveMatrixRack();
        outAddr = {domain::ChainTarget::Send, 0, static_cast<std::uint8_t>(unitIndex)};
        return true;
    case gui::screens::DeviceScope::SendB:
        if (unitIndex >= base::kSendChainMax)
            return false;
        outRack = effectiveMatrixRack();
        outAddr = {domain::ChainTarget::Send, 1, static_cast<std::uint8_t>(unitIndex)};
        return true;
    }
    return false;
}

bool EffectsPart::matrixSelect(const gui::UiCommand& c) noexcept
{
    int rack = 0;
    domain::ChainAddress addr{};
    if (! resolveMatrixTarget(c.a, c.b, c.c, rack, addr))
        return false;
    return useDeviceTarget(static_cast<gui::screens::DeviceScope>(c.a), rack, static_cast<int>(addr.busIndex),
                           static_cast<int>(addr.unitIndex), "device.matrix");
}

bool EffectsPart::matrixOpen(const gui::UiCommand& c)
{
    int rack = 0;
    domain::ChainAddress addr{};
    if (! resolveMatrixTarget(c.a, c.b, c.c, rack, addr))
        return false;
    if (! useDeviceTarget(static_cast<gui::screens::DeviceScope>(c.a), rack, static_cast<int>(addr.busIndex),
                          static_cast<int>(addr.unitIndex), "device.matrix"))
        return false;
    if (sh.ctx.host == nullptr)
        return false;
    const auto& slot = domain::chainSlotOf(sh.project(), rack, addr);
    if (slot.type == model::EffectType::Off)
        return sh.ctx.host->open("fx.select");
    return sh.ctx.host->open("device.fx");
}

bool EffectsPart::matrixToggleBypass(const gui::UiCommand& c)
{
    int rack = 0;
    domain::ChainAddress addr{};
    if (! resolveMatrixTarget(c.a, c.b, c.c, rack, addr))
        return false;
    const auto& cur = domain::chainSlotOf(sh.project(), rack, addr);
    if (cur.type == model::EffectType::Off)
        return false;
    return domain::setChainFxBypass(sh.bus(), rack, addr, ! cur.bypass);
}

bool EffectsPart::matrixMove(const gui::UiCommand& c)
{
    int scopeVal = -1;
    int busVal = 0;
    if (c.a >= 0 && c.a <= 4)
    {
        scopeVal = c.a;
        const auto sc = static_cast<gui::screens::DeviceScope>(scopeVal);
        busVal = (sc == gui::screens::DeviceScope::Track)
                     ? effectiveTrack()
                     : (sc == gui::screens::DeviceScope::Scene ? effectiveRack() : 0);
    }
    else if (c.a >= base::kTracks)
    {
        scopeVal = c.a % base::kTracks;
        busVal = (c.a / base::kTracks) - 1;
        if (scopeVal > 4 || busVal < 0 || busVal >= base::kTracks)
            return false;
    }
    else
        return false;

    int rackFrom = 0, rackTo = 0;
    domain::ChainAddress fromAddr{}, toAddr{};
    if (! resolveMatrixTarget(scopeVal, busVal, c.b, rackFrom, fromAddr) ||
        ! resolveMatrixTarget(scopeVal, busVal, c.c, rackTo, toAddr))
        return false;
    if (c.b == c.c)
        return false;
    if (sh.ctx.plugins != nullptr)
        sh.ctx.plugins->snapshotChainStates(rackFrom, fromAddr.target, static_cast<int>(fromAddr.busIndex));
    if (! domain::moveDevice(sh.bus(), rackFrom, fromAddr.target, static_cast<int>(fromAddr.busIndex), c.b, c.c))
        return false;
    activeUnit = c.c;
    return true;
}

bool EffectsPart::matrixSetRack(const gui::UiCommand& c) noexcept
{
    setPinnedRack(std::clamp(c.a, 0, base::kRacks - 1));
    return true;
}

bool EffectsPart::matrixSetOutput(const gui::UiCommand& c)
{
    constexpr int kMaxOutput = static_cast<int>(model::OutputAssign::Mono8);
    if ((c.a != 0 && c.a != 1 && c.a != 2) || c.c < 0 || c.c > kMaxOutput)
        return false;
    if (c.a == 0)
    {
        if (c.b < 0 || c.b >= base::kRacks)
            return false;
        model::RackBus next = sh.project().scenes[static_cast<std::size_t>(c.b)].bus;
        next.output = static_cast<model::OutputAssign>(c.c);
        return sh.bus().execute(std::make_unique<edit::SetRackBus>(c.b, std::move(next), edit::Coalesce::No));
    }
    if (c.a == 2)
    {
        constexpr int kMaxSendOut = static_cast<int>(model::OutputAssign::Out78);
        if ((c.b != 0 && c.b != 1) || c.c > kMaxSendOut)
            return false;
        const auto pid = c.b == 0 ? params::ParamId::ProjectSendAOutput : params::ParamId::ProjectSendBOutput;
        return sh.bus().execute(std::make_unique<edit::SetParam>(pid, base::Scope::project(), static_cast<double>(c.c),
                                                                 edit::Coalesce::No));
    }
    if (c.b < 0 || c.b >= base::kTracks)
        return false;
    const int rack = effectiveMatrixRack();
    const auto scope = base::Scope::ofTrack(base::SceneIndex{rack}, base::TrackIndex{c.b});
    return sh.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::TrackOutput, scope,
                                                             static_cast<double>(c.c), edit::Coalesce::No));
}
} // namespace app::track
