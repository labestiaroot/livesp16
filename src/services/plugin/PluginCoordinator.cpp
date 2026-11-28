#include "services/plugin/PluginCoordinator.h"

#include "ProjectIdentity.h"
#include "core/commands/Command.h"
#include "core/model/Project.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <unordered_set>

namespace services::plugin
{
namespace
{
engine::PluginCpuTier toCpuTier(std::string_view s) noexcept
{
    if (s.empty() || s == "S" || s == "s")
        return engine::PluginCpuTier::S;
    if (s == "A" || s == "a")
        return engine::PluginCpuTier::A;
    if (s == "B" || s == "b")
        return engine::PluginCpuTier::B;
    return engine::PluginCpuTier::C; // explicit "C" or any unknown tier fails closed
}

template <class Project> auto& effectAt(Project& p, int scene, int slot)
{
    auto& sc = p.scenes[static_cast<std::size_t>(scene & 15)];
    if (slot < 2 * engine::kTracks)
        return sc.tracks[static_cast<std::size_t>(slot / 2)].insertFx[static_cast<std::size_t>(slot % 2)];
    return slot == 2 * engine::kTracks ? sc.sendFx : sc.masterFx;
}

bool takeIndex(std::string_view& rest, std::string_view prefix, int& out) noexcept
{
    if (! rest.starts_with(prefix))
        return false;
    rest.remove_prefix(prefix.size());
    int value = 0;
    std::size_t i = 0;
    while (i < rest.size() && rest[i] >= '0' && rest[i] <= '9')
    {
        value = value * 10 + (rest[i] - '0');
        ++i;
    }
    if (i == 0 || i >= rest.size() || rest[i] != ']')
        return false;
    rest.remove_prefix(i + 1);
    out = value;
    return true;
}
} // namespace

PluginCoordinator::PluginCoordinator(engine::EngineBridge& bridge, PluginCoordinatorConfig config)
    : bridge_(&bridge), config_(std::move(config)), clap_(bridge, config_.pluginsDir, config_.sampleRate, config_.log),
      lv2_(bridge, ZynCatalog{}, config_.pathResolver, config_.sampleRate, config_.log)
{
    trackSidechain_.fill(-1);
    const auto t0 = std::chrono::steady_clock::now();
    lv2_.scanLv2Paths();
    const juce::File zynDir(config_.pathResolver.zynDataDir());
    if (zynDir.isDirectory())
    {
        const auto catFile = zynDir.getChildFile("zyn-catalog.json");
        const auto pagesFile = zynDir.getChildFile("zyn-ui-pages.json");
        if (catFile.existsAsFile())
            loadZynCatalog(catFile, pagesFile.existsAsFile() ? pagesFile : juce::File{});
    }
    rebuildCatalogue();
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (config_.log)
        config_.log("PLUGIN catalog ready count=" + std::to_string(unifiedCatalogue_.size()) +
                    " lv2_installed=" + std::to_string(lv2_.scannedBundles().size()) +
                    " lv2_catalog=" + std::to_string(lv2_.catalog().plugins().size()) + " clap=" +
                    std::to_string(clap_.catalogue().size()) + " (" + std::to_string(static_cast<long>(ms)) + " ms)");
}

PluginCoordinator::~PluginCoordinator()
{
    unmountAll();
}

void PluginCoordinator::rescan()
{
    const auto t0 = std::chrono::steady_clock::now();
    clap_.rescan();
    lv2_.scanLv2Paths();
    const juce::File zynDir(config_.pathResolver.zynDataDir());
    if (zynDir.isDirectory())
    {
        const auto catFile = zynDir.getChildFile("zyn-catalog.json");
        const auto pagesFile = zynDir.getChildFile("zyn-ui-pages.json");
        if (catFile.existsAsFile())
            loadZynCatalog(catFile, pagesFile.existsAsFile() ? pagesFile : juce::File{});
    }
    rebuildCatalogue();
    ++changes_;
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (config_.log)
        config_.log("PLUGIN rescan count=" + std::to_string(unifiedCatalogue_.size()) +
                    " lv2_installed=" + std::to_string(lv2_.scannedBundles().size()) + " (" +
                    std::to_string(static_cast<long>(ms)) + " ms)");
}

bool PluginCoordinator::loadZynCatalog(const juce::File& catalogJson, const juce::File& pagesJson)
{
    ZynCatalog cat;
    const auto r = cat.loadFromFiles(catalogJson, pagesJson);
    if (! r)
    {
        if (config_.log)
            config_.log("ZynCatalog load failed: " + r.error().message);
        return false;
    }
    lv2_.reloadCatalog(std::move(cat));
    rebuildCatalogue();
    ++changes_;
    return true;
}

void PluginCoordinator::rebuildCatalogue()
{
    unifiedCatalogue_.clear();
    std::unordered_set<std::string> seenLv2Uris;

    // 1. Built-in Tier-S Native Engines first (only engines that are actually linked/available)
    for (const auto& t : tierSNativeCatalogue())
    {
        if (! isTierSEngineAvailable(t.id))
            continue;
        UnifiedPluginEntry e;
        e.id = std::string(t.slug);
        e.name = std::string(t.name);
        e.vendor = std::string(identity::displayName) + " Built-in";
        e.path = std::string(t.slug);
        e.backend = "tier_s";
        e.cpuTier = "S";
        e.allowInRack64 = t.allowInRack64;
        e.trackCompatible = ! t.isEffect;
        e.effectCompatible = t.isEffect;
        unifiedCatalogue_.push_back(std::move(e));
    }

    // 2. Real installed LV2 bundles discovered on LV2_PATH (enriched by ZynCatalog when URI matches)
    std::vector<const Lv2ScannedBundle*> installedLv2;
    installedLv2.reserve(lv2_.scannedBundles().size());
    for (const auto& [uri, sb] : lv2_.scannedBundles())
        installedLv2.push_back(&sb);
    std::sort(installedLv2.begin(), installedLv2.end(),
              [](const Lv2ScannedBundle* a, const Lv2ScannedBundle* b) { return a->name < b->name; });

    for (const auto* sb : installedLv2)
    {
        seenLv2Uris.insert(sb->uri);
        const ZynPluginEntry* z = lv2_.catalog().findByUri(sb->uri);
        UnifiedPluginEntry e;
        e.id = sb->uri;
        e.name = (z != nullptr && ! z->name.empty()) ? z->name : sb->name;
        e.vendor = "LV2";
        e.path = sb->uri;
        e.backend = "lv2";
        e.cpuTier = (z != nullptr && ! z->cpuTier.empty()) ? z->cpuTier : "A";
        e.allowInRack64 = z != nullptr ? z->allowInRack64 : false;
        const std::string& cat = (z != nullptr && ! z->category.empty()) ? z->category : sb->category;
        const bool isMidiFxCategory =
            sb->isMidiFx || (z != nullptr && z->midiFxCapable) || cat == "MidiFX" || cat == "MIDI FX";
        const bool isEffectCategory =
            ! isMidiFxCategory &&
            (sb->isEffect || cat.find("FX") != std::string::npos || cat.find("Effect") != std::string::npos ||
             cat.find("Reverb") != std::string::npos || cat.find("Delay") != std::string::npos ||
             cat.find("Dynamics") != std::string::npos || cat.find("Filter") != std::string::npos ||
             cat.find("Amp") != std::string::npos || cat.find("Utility") != std::string::npos ||
             (z != nullptr && z->hasSidechain));
        e.trackCompatible = ! isMidiFxCategory && (sb->isInstrument || ! isEffectCategory);
        e.effectCompatible = isEffectCategory;
        e.midiFxCapable = isMidiFxCategory;
        e.hasSidechain = ! sb->portLayout.sidechainInPorts.empty() || (z != nullptr && z->hasSidechain);
        unifiedCatalogue_.push_back(std::move(e));
    }

    // 3. Installed CLAP plugins
    for (const auto& c : clap_.catalogue())
    {
        UnifiedPluginEntry e;
        e.id = c.id;
        e.name = c.name;
        e.vendor = c.vendor;
        e.path = c.path;
        e.backend = "clap";
        e.cpuTier = "A";
        e.allowInRack64 = false;
        e.hasCustomScreen = c.hasCustomScreen;
        e.trackCompatible = c.trackCompatible;
        e.effectCompatible = c.effectCompatible;
        unifiedCatalogue_.push_back(std::move(e));
    }

    // 4. Optional uninstalled catalog entries (tests only; disabled in production)
    if (config_.includeUninstalledCatalog)
    {
        for (const auto& z : lv2_.catalog().plugins())
        {
            if (seenLv2Uris.count(z.uri) != 0)
                continue;
            UnifiedPluginEntry e;
            e.id = z.uri;
            e.name = z.name;
            e.vendor = "LV2";
            e.path = z.uri;
            e.backend = z.backend.empty() ? "lv2" : z.backend;
            e.cpuTier = z.cpuTier;
            e.allowInRack64 = z.allowInRack64;
            const bool isMidiFxCategory = z.midiFxCapable || z.category == "MidiFX" || z.category == "MIDI FX";
            const bool isEffectCategory =
                ! isMidiFxCategory &&
                (z.category.find("FX") != std::string::npos || z.category.find("Effect") != std::string::npos ||
                 z.category.find("Reverb") != std::string::npos || z.category.find("Delay") != std::string::npos ||
                 z.category.find("Dynamics") != std::string::npos || z.category.find("Filter") != std::string::npos ||
                 z.category.find("Amp") != std::string::npos || z.category.find("Utility") != std::string::npos ||
                 z.hasSidechain);
            const bool isInstrumentCategory =
                ! isMidiFxCategory && (z.category == "Synth" || z.category == "Drum" || z.category == "Sampler" ||
                                       z.category == "Instrument" || ! isEffectCategory);
            e.trackCompatible = isInstrumentCategory;
            e.effectCompatible = isEffectCategory;
            e.midiFxCapable = isMidiFxCategory;
            e.hasSidechain = z.hasSidechain;
            unifiedCatalogue_.push_back(std::move(e));
        }
    }
}

int PluginCoordinator::activePluginCount() const noexcept
{
    int count = 0;
    for (int s = 0; s < 16; ++s)
    {
        for (int t = 0; t < 16; ++t)
            if (mountedNode(s, t) != nullptr)
                ++count;
        for (int i = 0; i < engine::kPluginFxSlots; ++i)
            if (mountedEffectNode(s, i) != nullptr)
                ++count;
    }
    return count;
}

engine::DspBudgetError PluginCoordinator::validateBudgetForSlot(const core::model::PluginTrack& spec, bool inRackCell,
                                                                bool isPolyphonic,
                                                                bool replacingOccupiedSlot) const noexcept
{
    auto tier = toCpuTier(spec.cpuTier);
    bool allowInRack64 = spec.allowInRack64;
    const std::string lookupKey = ! spec.uri.empty() ? spec.uri : spec.pluginId;
    if (! lookupKey.empty())
    {
        if (const auto* zyn = lv2_.catalog().findByUri(lookupKey))
        {
            const auto catTier = toCpuTier(zyn->cpuTier);
            if (static_cast<int>(catTier) > static_cast<int>(tier))
                tier = catTier;
            allowInRack64 = allowInRack64 && zyn->allowInRack64;
        }
    }
    if (tier == engine::PluginCpuTier::C)
    {
        lastBudgetError_ = engine::DspBudgetError::DspBudgetExceeded;
        return lastBudgetError_;
    }
    if (inRackCell)
    {
        const auto err =
            engine::validateRackCellMachine(engine::TrackMachine::SynthPlugin, isPolyphonic, tier, allowInRack64);
        if (err != engine::DspBudgetError::Ok)
        {
            lastBudgetError_ = err;
            return err;
        }
    }
    const double load = config_.dspLoadPercent ? config_.dspLoadPercent() : 0.0;
    const int effectiveActive = activePluginCount() - (replacingOccupiedSlot ? 1 : 0);
    if (load >= config_.dspCeilingPercent ||
        (effectiveActive >= config_.maxActivePlugins && tier != engine::PluginCpuTier::S))
    {
        lastBudgetError_ = engine::DspBudgetError::DspBudgetExceeded;
        return lastBudgetError_;
    }
    lastBudgetError_ = engine::DspBudgetError::Ok;
    return lastBudgetError_;
}

engine::DspBudgetError PluginCoordinator::validateBudget(const core::model::PluginTrack& spec, bool inRackCell,
                                                         bool isPolyphonic) const noexcept
{
    return validateBudgetForSlot(spec, inRackCell, isPolyphonic, false);
}

bool PluginCoordinator::mount(int scene0, int track0, const core::model::PluginTrack& spec, bool inRackCell)
{
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16)
        return false;
    const ZynPluginEntry* zyn = lv2_.catalog().findByUri(! spec.uri.empty() ? spec.uri : spec.pluginId);
    const bool poly = zyn != nullptr ? (zyn->category.find("Mono") == std::string::npos) : true;
    const bool replacing = mountedNode(scene0, track0) != nullptr;
    if (validateBudgetForSlot(spec, inRackCell, poly, replacing) != engine::DspBudgetError::Ok)
    {
        if (config_.log)
            config_.log("PLUGIN rejected by DspBudgetGovernor: " +
                        std::string(engine::dspBudgetErrorCode(lastBudgetError_)));
        return false;
    }

    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    if (spec.backend == "lv2")
    {
        clap_.unmount(scene0, track0);
        clearNative(scene0, track0, std::nullopt);
        ok = lv2_.mount(scene0, track0, spec);
    }
    else if (spec.backend == "tier_s")
    {
        clap_.unmount(scene0, track0);
        lv2_.unmount(scene0, track0);
        ok = mountNative(scene0, track0, std::nullopt, spec);
    }
    else
    {
        lv2_.unmount(scene0, track0);
        clearNative(scene0, track0, std::nullopt);
        ok = clap_.mount(scene0, track0, spec);
    }

    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const std::string label = ! spec.name.empty() ? spec.name : (! spec.uri.empty() ? spec.uri : spec.pluginId);
    if (ok)
    {
        if (config_.log)
            config_.log("PLUGIN load ok track=S" + std::to_string(scene0 + 1) + "T" + std::to_string(track0 + 1) +
                        " name=" + label + " backend=" + spec.backend + " (" + std::to_string(static_cast<long>(ms)) +
                        " ms)");
        setTrackSidechain(scene0, track0, spec.sidechainSourceTrack);
        for (int u = 0; u < engine::kMidiFxSlots; ++u)
            mountMidiFx(scene0, track0, u, spec.midiFxIds[static_cast<std::size_t>(u)]);
        ++changes_;
    }
    else if (config_.log)
    {
        config_.log("ERR PLUGIN load fail track=S" + std::to_string(scene0 + 1) + "T" + std::to_string(track0 + 1) +
                    " name=" + label + " backend=" + spec.backend);
    }
    return ok;
}

bool PluginCoordinator::mountEffect(int scene0, int slot, const core::model::PluginTrack& spec)
{
    if (scene0 < 0 || scene0 >= 16 || slot < 0 || slot >= engine::kPluginFxSlots)
        return false;
    const bool replacing = mountedEffectNode(scene0, slot) != nullptr;
    if (validateBudgetForSlot(spec, false, false, replacing) != engine::DspBudgetError::Ok)
    {
        if (config_.log)
            config_.log("PLUGIN effect rejected by DspBudgetGovernor: " +
                        std::string(engine::dspBudgetErrorCode(lastBudgetError_)));
        return false;
    }

    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    if (spec.backend == "lv2")
    {
        clearNative(scene0, 0, slot);
        ok = lv2_.mountEffect(scene0, slot, spec);
    }
    else if (spec.backend == "tier_s")
    {
        lv2_.unmountEffect(scene0, slot);
        ok = mountNative(scene0, 0, slot, spec);
    }
    else
    {
        lv2_.unmountEffect(scene0, slot);
        clearNative(scene0, 0, slot);
        ok = clap_.mountEffect(scene0, slot, spec);
    }
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const std::string label = ! spec.name.empty() ? spec.name : (! spec.uri.empty() ? spec.uri : spec.pluginId);
    if (ok)
    {
        if (config_.log)
            config_.log("PLUGIN effect load ok slot=" + std::to_string(slot) + " name=" + label +
                        " backend=" + spec.backend + " (" + std::to_string(static_cast<long>(ms)) + " ms)");
        setEffectSidechain(scene0, slot, spec.sidechainSourceTrack);
        ++changes_;
    }
    else if (config_.log)
    {
        config_.log("ERR PLUGIN effect load fail slot=" + std::to_string(slot) + " name=" + label +
                    " backend=" + spec.backend);
    }
    return ok;
}

bool PluginCoordinator::mountMidiFx(int scene0, int track0, int unit, std::string_view uri)
{
    return lv2_.mountMidiFx(scene0, track0, unit, uri);
}

void PluginCoordinator::postSidechainSwap(engine::SwapSlot slot, int sourceTrack)
{
    if (bridge_ == nullptr)
        return;
    const int normalized = (sourceTrack >= 0 && sourceTrack < engine::kTracks) ? sourceTrack : -1;
    if (! bridge_->ownsObjectSwaps())
    {
        (void)bridge_->post(engine::ObjectSwap{slot, nullptr});
        return;
    }
    auto* cfg = new engine::SidechainConfig{static_cast<std::int8_t>(normalized)};
    if (! bridge_->post(engine::ObjectSwap{slot, cfg}))
        delete cfg;
}

void PluginCoordinator::setTrackSidechain(int scene0, int track0, int sourceTrack)
{
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16)
        return;
    const int normalized = (sourceTrack >= 0 && sourceTrack < engine::kTracks) ? sourceTrack : -1;
    auto& cur = trackSidechain_[idx(scene0, track0)];
    if (cur == normalized)
        return;
    cur = normalized;
    postSidechainSwap(engine::trackSidechainSwap(scene0, track0), normalized);
    ++changes_;
}

void PluginCoordinator::setEffectSidechain(int scene0, int slot, int sourceTrack)
{
    if (scene0 < 0 || scene0 >= 16 || slot < 0 || slot >= engine::kPluginFxSlots)
        return;
    const int normalized = (sourceTrack >= 0 && sourceTrack < engine::kTracks) ? sourceTrack : -1;
    auto& cur = fxSidechain_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + slot)];
    if (cur == normalized)
        return;
    cur = normalized;
    postSidechainSwap(engine::fxSidechainSwap(scene0, slot), normalized);
    ++changes_;
}

bool PluginCoordinator::mountNative(int scene0, int track0, std::optional<int> effectSlot,
                                    const core::model::PluginTrack& spec)
{
    const std::string slug = ! spec.uri.empty() ? spec.uri : spec.pluginId;
    const TierSEngineDescriptor* desc = findTierSEngine(slug);
    if (desc == nullptr)
    {
        if (config_.log)
            config_.log("ERR PLUGIN native mount failed: unknown engine slug=" + slug);
        return false;
    }
    if (! isTierSEngineAvailable(desc->id))
    {
        if (config_.log)
            config_.log("ERR PLUGIN native mount failed: engine unavailable slug=" + slug);
        return false;
    }
    auto owned = createTierSNativeNode(desc->id, config_.sampleRate, spec.presetKey);
    if (! owned)
    {
        if (config_.log)
            config_.log("ERR PLUGIN native mount failed: create returned null slug=" + slug);
        return false;
    }
    auto* raw = owned.get();
    const bool transferOwnership = bridge_ != nullptr && bridge_->ownsObjectSwaps();
    if (transferOwnership)
        raw->retain();
    const auto swap = effectSlot ? engine::pluginFxSwap(scene0, *effectSlot)
                                 : engine::SwapSlot{engine::SwapSlot::TrackPlugin, static_cast<std::uint8_t>(scene0),
                                                    static_cast<std::uint8_t>(track0)};
    if (bridge_ == nullptr || ! bridge_->post(engine::ObjectSwap{swap, raw}))
    {
        if (transferOwnership)
            raw->release();
        return false;
    }
    auto& slot = effectSlot ? nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)]
                            : nativeTracks_[idx(scene0, track0)];
    if (slot.node != nullptr)
        slot.node->release();
    slot.node = owned.release();
    slot.spec = spec;
    if (slot.spec.name.empty())
        slot.spec.name = std::string(desc->name);
    if (slot.spec.uri.empty())
        slot.spec.uri = std::string(desc->slug);
    if (slot.spec.pluginId.empty())
        slot.spec.pluginId = std::string(desc->slug);
    if (slot.spec.path.empty())
        slot.spec.path = std::string(desc->slug);
    slot.spec.backend = "tier_s";
    if (slot.spec.cpuTier.empty())
        slot.spec.cpuTier = "S";
    return true;
}

void PluginCoordinator::clearNative(int scene0, int track0, std::optional<int> effectSlot)
{
    auto& slot = effectSlot ? nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)]
                            : nativeTracks_[idx(scene0, track0)];
    if (slot.node == nullptr)
        return;
    if (bridge_ != nullptr)
    {
        const auto swap = effectSlot
                              ? engine::pluginFxSwap(scene0, *effectSlot)
                              : engine::SwapSlot{engine::SwapSlot::TrackPlugin, static_cast<std::uint8_t>(scene0),
                                                 static_cast<std::uint8_t>(track0)};
        bridge_->post(engine::ObjectSwap{swap, nullptr});
    }
    slot.node->release();
    slot.node = nullptr;
    slot.spec = {};
}

void PluginCoordinator::unmount(int scene0, int track0)
{
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16)
        return;
    clap_.unmount(scene0, track0);
    lv2_.unmount(scene0, track0);
    clearNative(scene0, track0, std::nullopt);
    for (int u = 0; u < engine::kMidiFxSlots; ++u)
        lv2_.unmountMidiFx(scene0, track0, u);
    setTrackSidechain(scene0, track0, -1);
    ++changes_;
}

void PluginCoordinator::unmountEffect(int scene0, int slot)
{
    if (scene0 < 0 || scene0 >= 16 || slot < 0 || slot >= engine::kPluginFxSlots)
        return;
    lv2_.unmountEffect(scene0, slot);
    clearNative(scene0, 0, slot);
    setEffectSidechain(scene0, slot, -1);
    ++changes_;
}

void PluginCoordinator::unmountAll()
{
    clap_.unmountAll();
    lv2_.unmountAll();
    for (int s = 0; s < 16; ++s)
    {
        for (int t = 0; t < 16; ++t)
            clearNative(s, t, std::nullopt);
        for (int i = 0; i < engine::kPluginFxSlots; ++i)
            clearNative(s, 0, i);
    }
}

void PluginCoordinator::detachFromEngine() noexcept
{
    bridge_ = nullptr;
    clap_.detachFromEngine();
    lv2_.detachFromEngine();
}

core::audio::PluginAudioNode* PluginCoordinator::mountedNode(int scene0, int track0) const noexcept
{
    if (auto* n = clap_.mounted(scene0, track0))
        return n;
    if (auto* n = lv2_.mounted(scene0, track0))
        return n;
    return nativeTracks_[idx(scene0, track0)].node;
}

core::audio::PluginAudioNode* PluginCoordinator::mountedEffectNode(int scene0, int slot) const noexcept
{
    if (auto* n = clap_.mountedEffect(scene0, slot))
        return n;
    if (auto* n = lv2_.mountedEffect(scene0, slot))
        return n;
    if (scene0 >= 0 && scene0 < 16 && slot >= 0 && slot < engine::kPluginFxSlots)
        return nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + slot)].node;
    return nullptr;
}

core::audio::PluginAudioNode* PluginCoordinator::mountedMidiFxNode(int scene0, int track0, int unit) const noexcept
{
    return lv2_.mountedMidiFx(scene0, track0, unit);
}

const core::model::PluginTrack& PluginCoordinator::mountedSpec(int scene0, int track0,
                                                               std::optional<int> effectSlot) const noexcept
{
    if (effectSlot)
    {
        if (clap_.mountedEffect(scene0, *effectSlot) != nullptr)
            return clap_.mountedSpec(scene0, track0, effectSlot);
        if (lv2_.mountedEffect(scene0, *effectSlot) != nullptr)
            return lv2_.mountedSpec(scene0, track0, effectSlot);
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
            return nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].spec;
    }
    if (clap_.mounted(scene0, track0) != nullptr)
        return clap_.mountedSpec(scene0, track0);
    if (lv2_.mounted(scene0, track0) != nullptr)
        return lv2_.mountedSpec(scene0, track0);
    return nativeTracks_[idx(scene0, track0)].spec;
}

std::string PluginCoordinator::loadedBackend(int scene0, int track0, std::optional<int> effectSlot) const noexcept
{
    if (effectSlot)
    {
        if (clap_.mountedEffect(scene0, *effectSlot))
            return "clap";
        if (lv2_.mountedEffect(scene0, *effectSlot))
            return "lv2";
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots &&
            nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node)
            return "tier_s";
        return {};
    }
    if (clap_.mounted(scene0, track0))
        return "clap";
    if (lv2_.mounted(scene0, track0))
        return "lv2";
    if (nativeTracks_[idx(scene0, track0)].node)
        return "tier_s";
    return {};
}

std::string PluginCoordinator::loadedName(int scene0, int track0, std::optional<int> effectSlot) const noexcept
{
    if (effectSlot)
    {
        if (auto* c = clap_.mountedEffect(scene0, *effectSlot))
            return c->name();
        if (auto* l = lv2_.mountedEffect(scene0, *effectSlot))
            return l->name();
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
        {
            const auto& slot = nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)];
            if (! slot.spec.name.empty())
                return slot.spec.name;
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(slot.node))
                return std::string(n->engineName());
        }
        return {};
    }
    if (auto* c = clap_.mounted(scene0, track0))
        return c->name();
    if (auto* l = lv2_.mounted(scene0, track0))
        return l->name();
    const auto& slot = nativeTracks_[idx(scene0, track0)];
    if (! slot.spec.name.empty())
        return slot.spec.name;
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(slot.node))
        return std::string(n->engineName());
    return {};
}

std::string PluginCoordinator::loadedVendor(int scene0, int track0, std::optional<int> effectSlot) const noexcept
{
    if (effectSlot)
    {
        if (auto* c = clap_.mountedEffect(scene0, *effectSlot))
            return c->vendor();
        if (lv2_.mountedEffect(scene0, *effectSlot))
            return "LV2";
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots &&
            nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node != nullptr)
            return std::string(identity::displayName) + " Tier-S";
        return {};
    }
    if (auto* c = clap_.mounted(scene0, track0))
        return c->vendor();
    if (lv2_.mounted(scene0, track0))
        return "LV2";
    return nativeTracks_[idx(scene0, track0)].node ? std::string(identity::displayName) + " Tier-S" : std::string{};
}

std::string PluginCoordinator::loadedId(int scene0, int track0, std::optional<int> effectSlot) const noexcept
{
    if (effectSlot)
    {
        if (auto* c = clap_.mountedEffect(scene0, *effectSlot))
            return c->id();
        if (auto* l = lv2_.mountedEffect(scene0, *effectSlot))
            return l->uri();
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
        {
            const auto& slot = nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)];
            if (! slot.spec.uri.empty())
                return slot.spec.uri;
            if (! slot.spec.pluginId.empty())
                return slot.spec.pluginId;
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(slot.node))
                return std::string(n->engineSlug());
        }
        return {};
    }
    if (auto* c = clap_.mounted(scene0, track0))
        return c->id();
    if (auto* l = lv2_.mounted(scene0, track0))
        return l->uri();
    const auto& slot = nativeTracks_[idx(scene0, track0)];
    if (! slot.spec.uri.empty())
        return slot.spec.uri;
    if (! slot.spec.pluginId.empty())
        return slot.spec.pluginId;
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(slot.node))
        return std::string(n->engineSlug());
    return {};
}

std::string PluginCoordinator::loadedPath(int scene0, int track0, std::optional<int> effectSlot) const noexcept
{
    if (effectSlot)
    {
        if (auto* c = clap_.mountedEffect(scene0, *effectSlot))
            return c->absPath();
        if (auto* l = lv2_.mountedEffect(scene0, *effectSlot))
            return l->soPath();
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
        {
            const auto& slot = nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)];
            if (! slot.spec.path.empty())
                return slot.spec.path;
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(slot.node))
                return std::string(n->engineSlug());
        }
        return {};
    }
    if (auto* c = clap_.mounted(scene0, track0))
        return c->absPath();
    if (auto* l = lv2_.mounted(scene0, track0))
        return l->soPath();
    const auto& slot = nativeTracks_[idx(scene0, track0)];
    if (! slot.spec.path.empty())
        return slot.spec.path;
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(slot.node))
        return std::string(n->engineSlug());
    return {};
}

bool PluginCoordinator::bypass(int scene0, int track0, std::optional<int> effectSlot) const noexcept
{
    if (effectSlot)
    {
        if (auto* c = clap_.mountedEffect(scene0, *effectSlot))
            return c->bypassed();
        if (auto* l = lv2_.mountedEffect(scene0, *effectSlot))
            return l->bypassed();
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(
                    nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node))
                return n->bypassed();
        return false;
    }
    if (auto* c = clap_.mounted(scene0, track0))
        return c->bypassed();
    if (auto* l = lv2_.mounted(scene0, track0))
        return l->bypassed();
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(nativeTracks_[idx(scene0, track0)].node))
        return n->bypassed();
    return false;
}

void PluginCoordinator::setBypass(int scene0, int track0, bool on, std::optional<int> effectSlot)
{
    if (effectSlot)
    {
        if (auto* c = clap_.mountedEffect(scene0, *effectSlot))
            c->setBypassed(on);
        if (auto* l = lv2_.mountedEffect(scene0, *effectSlot))
            l->setBypassed(on);
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(
                    nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node))
                n->setBypassed(on);
        return;
    }
    if (auto* c = clap_.mounted(scene0, track0))
        c->setBypassed(on);
    if (auto* l = lv2_.mounted(scene0, track0))
        l->setBypassed(on);
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(nativeTracks_[idx(scene0, track0)].node))
        n->setBypassed(on);
}

int PluginCoordinator::pageCount(int scene0, int track0, std::optional<int> effectSlot) const noexcept
{
    if (effectSlot)
    {
        if (auto* c = clap_.mountedEffect(scene0, *effectSlot))
            return c->pageCount();
        if (auto* l = lv2_.mountedEffect(scene0, *effectSlot))
            return l->pageCount();
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(
                    nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node))
                return n->pageCount();
        return 1;
    }
    if (auto* c = clap_.mounted(scene0, track0))
        return c->pageCount();
    if (auto* l = lv2_.mounted(scene0, track0))
        return l->pageCount();
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(nativeTracks_[idx(scene0, track0)].node))
        return n->pageCount();
    return 1;
}

int PluginCoordinator::currentPage(int scene0, int track0, std::optional<int> effectSlot) const noexcept
{
    if (effectSlot)
    {
        if (auto* c = clap_.mountedEffect(scene0, *effectSlot))
            return c->currentPage();
        if (auto* l = lv2_.mountedEffect(scene0, *effectSlot))
            return l->currentPage();
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(
                    nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node))
                return n->currentPage();
        return 0;
    }
    if (auto* c = clap_.mounted(scene0, track0))
        return c->currentPage();
    if (auto* l = lv2_.mounted(scene0, track0))
        return l->currentPage();
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(nativeTracks_[idx(scene0, track0)].node))
        return n->currentPage();
    return 0;
}

void PluginCoordinator::setPage(int scene0, int track0, int page, std::optional<int> effectSlot) noexcept
{
    if (effectSlot)
    {
        if (auto* c = clap_.mountedEffect(scene0, *effectSlot))
            c->setPage(page);
        if (auto* l = lv2_.mountedEffect(scene0, *effectSlot))
            l->setPage(page);
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(
                    nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node))
                n->setPage(page);
        return;
    }
    if (auto* c = clap_.mounted(scene0, track0))
        c->setPage(page);
    if (auto* l = lv2_.mounted(scene0, track0))
        l->setPage(page);
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(nativeTracks_[idx(scene0, track0)].node))
        n->setPage(page);
}

bool PluginCoordinator::readKnobs(int scene0, int track0, std::array<UnifiedKnobReadout, 6>& out, char outTab[24],
                                  std::optional<int> effectSlot) const noexcept
{
    out = {};
    if (outTab != nullptr)
        outTab[0] = '\0';
    if (auto* c = effectSlot ? clap_.mountedEffect(scene0, *effectSlot) : clap_.mounted(scene0, track0))
    {
        std::array<KnobReadout, 6> tmp{};
        const bool ok = c->readKnobs(tmp, outTab);
        for (std::size_t i = 0; i < 6; ++i)
        {
            out[i].active = tmp[i].active;
            out[i].stepped = tmp[i].stepped;
            out[i].bipolar = tmp[i].bipolar;
            out[i].paramId = tmp[i].paramId;
            out[i].norm = tmp[i].norm;
            std::memcpy(out[i].label, tmp[i].label, sizeof(out[i].label));
            std::memcpy(out[i].valueText, tmp[i].valueText, sizeof(out[i].valueText));
        }
        return ok;
    }
    if (auto* l = effectSlot ? lv2_.mountedEffect(scene0, *effectSlot) : lv2_.mounted(scene0, track0))
    {
        std::array<Lv2KnobReadout, 6> tmp{};
        const bool ok = l->readKnobs(tmp, outTab);
        for (std::size_t i = 0; i < 6; ++i)
        {
            out[i].active = tmp[i].active;
            out[i].stepped = tmp[i].stepped;
            out[i].bipolar = tmp[i].bipolar;
            out[i].paramId = tmp[i].portIndex >= 0 ? static_cast<std::uint32_t>(tmp[i].portIndex) : 0u;
            out[i].norm = tmp[i].norm;
            std::memcpy(out[i].label, tmp[i].label, sizeof(out[i].label));
            std::memcpy(out[i].valueText, tmp[i].valueText, sizeof(out[i].valueText));
        }
        return ok;
    }
    TierSParamNodeBase* nativeNode = nullptr;
    if (effectSlot)
    {
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
            nativeNode = dynamic_cast<TierSParamNodeBase*>(
                nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node);
    }
    else
    {
        nativeNode = dynamic_cast<TierSParamNodeBase*>(nativeTracks_[idx(scene0, track0)].node);
    }
    if (nativeNode != nullptr)
    {
        const int base = nativeNode->currentPage() * 6;
        const char* tabName = nullptr;
        bool any = false;
        for (int col = 0; col < 6; ++col)
        {
            const int pIdx = base + col;
            const auto* sp = nativeNode->paramSpec(pIdx);
            if (sp == nullptr)
                continue;
            any = true;
            if (tabName == nullptr && sp->group != nullptr && sp->group[0] != '\0')
                tabName = sp->group;
            auto& dst = out[static_cast<std::size_t>(col)];
            dst.active = true;
            dst.stepped = sp->stepped;
            dst.bipolar = sp->minValue < 0.0f && sp->maxValue > 0.0f;
            dst.paramId = static_cast<std::uint32_t>(pIdx);
            dst.norm = nativeNode->paramNorm(pIdx);
            std::snprintf(dst.label, sizeof(dst.label), "%s", sp->label != nullptr ? sp->label : "");
            nativeNode->formatParamValue(pIdx, dst.valueText, sizeof(dst.valueText));
        }
        if (outTab != nullptr)
        {
            const std::string_view fallback = nativeNode->engineName();
            if (tabName != nullptr)
                std::snprintf(outTab, 24, "%s", tabName);
            else
                std::snprintf(outTab, 24, "%.*s", static_cast<int>(fallback.size()), fallback.data());
        }
        return any;
    }
    return false;
}

bool PluginCoordinator::turnKnob(int scene0, int track0, int col0, int detents, bool fine,
                                 std::optional<int> effectSlot) noexcept
{
    if (auto* c = effectSlot ? clap_.mountedEffect(scene0, *effectSlot) : clap_.mounted(scene0, track0))
        return c->turnKnob(col0, detents, fine);
    if (auto* l = effectSlot ? lv2_.mountedEffect(scene0, *effectSlot) : lv2_.mounted(scene0, track0))
        return l->turnKnob(col0, detents, fine);
    if (effectSlot)
    {
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(
                    nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node))
                return n->turnKnob(col0, detents, fine);
        return false;
    }
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(nativeTracks_[idx(scene0, track0)].node))
        return n->turnKnob(col0, detents, fine);
    return false;
}

bool PluginCoordinator::pushKnob(int scene0, int track0, int col0, std::optional<int> effectSlot) noexcept
{
    if (auto* c = effectSlot ? clap_.mountedEffect(scene0, *effectSlot) : clap_.mounted(scene0, track0))
        return c->pushKnob(col0);
    if (auto* l = effectSlot ? lv2_.mountedEffect(scene0, *effectSlot) : lv2_.mounted(scene0, track0))
        return l->pushKnob(col0);
    if (effectSlot)
    {
        if (scene0 >= 0 && scene0 < 16 && *effectSlot >= 0 && *effectSlot < engine::kPluginFxSlots)
            if (auto* n = dynamic_cast<TierSParamNodeBase*>(
                    nativeEffects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].node))
                return n->pushKnob(col0);
        return false;
    }
    if (auto* n = dynamic_cast<TierSParamNodeBase*>(nativeTracks_[idx(scene0, track0)].node))
        return n->pushKnob(col0);
    return false;
}

std::string PluginCoordinator::saveStateBase64(int scene0, int track0, std::optional<int> effectSlot) const
{
    if (auto* c = effectSlot ? clap_.mountedEffect(scene0, *effectSlot) : clap_.mounted(scene0, track0))
        return c->saveStateBase64();
    if (auto* l = effectSlot ? lv2_.mountedEffect(scene0, *effectSlot) : lv2_.mounted(scene0, track0))
        return l->saveStateBase64();
    return {};
}

bool PluginCoordinator::recallPreset(int scene0, int track0, std::optional<int> effectSlot,
                                     const core::model::PluginTrack& spec)
{
    if (scene0 < 0 || scene0 >= 16)
        return false;
    if (effectSlot && (*effectSlot < 0 || *effectSlot >= engine::kPluginFxSlots))
        return false;
    if (! effectSlot && (track0 < 0 || track0 >= 16))
        return false;
    const ZynPluginEntry* zyn = lv2_.catalog().findByUri(! spec.uri.empty() ? spec.uri : spec.pluginId);
    const bool poly = ! effectSlot && (zyn != nullptr ? (zyn->category.find("Mono") == std::string::npos) : true);
    const bool replacing =
        effectSlot ? (mountedEffectNode(scene0, *effectSlot) != nullptr) : (mountedNode(scene0, track0) != nullptr);
    if (validateBudgetForSlot(spec, false, poly, replacing) != engine::DspBudgetError::Ok)
    {
        if (config_.log)
            config_.log("PLUGIN preset recall rejected by DspBudgetGovernor: " +
                        std::string(engine::dspBudgetErrorCode(lastBudgetError_)));
        return false;
    }
    if (spec.backend == "lv2")
        return effectSlot ? lv2_.mountEffect(scene0, *effectSlot, spec) : lv2_.mount(scene0, track0, spec);
    if (spec.backend == "tier_s")
        return mountNative(scene0, track0, effectSlot, spec);
    return clap_.recallPreset(scene0, track0, effectSlot, spec);
}

bool PluginCoordinator::moveTrackPlugins(const core::TrackSwap& swap)
{
    bool moved = clap_.moveTrackPlugins(swap);
    moved = lv2_.moveTrackPlugins(swap) || moved;

    const int s = swap.scene & 15;
    const int a = swap.first & 15;
    const int b = swap.second & 15;
    if (nativeTracks_[idx(s, a)].node != nullptr || nativeTracks_[idx(s, b)].node != nullptr)
    {
        std::swap(nativeTracks_[idx(s, a)], nativeTracks_[idx(s, b)]);
        moved = true;
    }
    for (int unit = 0; unit < 2; ++unit)
    {
        const auto fa = static_cast<std::size_t>(s * engine::kPluginFxSlots + 2 * a + unit);
        const auto fb = static_cast<std::size_t>(s * engine::kPluginFxSlots + 2 * b + unit);
        if (nativeEffects_[fa].node != nullptr || nativeEffects_[fb].node != nullptr)
        {
            std::swap(nativeEffects_[fa], nativeEffects_[fb]);
            moved = true;
        }
        std::swap(fxSidechain_[fa], fxSidechain_[fb]);
    }
    std::swap(trackSidechain_[idx(s, a)], trackSidechain_[idx(s, b)]);
    if (moved)
        ++changes_;
    return moved;
}

void PluginCoordinator::syncNativeTrack(const core::model::Project& project, int s, int t, bool fresh)
{
    const auto& tr = project.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
    if (tr.mode == core::model::TrackMode::Plugin && tr.plugin.backend == "tier_s")
    {
        auto& slot = nativeTracks_[idx(s, t)];
        if (fresh || slot.node == nullptr || slot.spec != tr.plugin)
        {
            if (validateBudgetForSlot(tr.plugin, false, true, slot.node != nullptr) != engine::DspBudgetError::Ok)
            {
                clearNative(s, t, std::nullopt);
                return;
            }
            mountNative(s, t, std::nullopt, tr.plugin);
        }
    }
    else
        clearNative(s, t, std::nullopt);
}

void PluginCoordinator::syncNativeEffect(const core::model::Project& project, int s, int slot, bool fresh)
{
    const auto& fx = effectAt(project, s, slot);
    auto& current = nativeEffects_[static_cast<std::size_t>(s * engine::kPluginFxSlots + slot)];
    if (fx.type == core::model::EffectType::Plugin && fx.plugin.backend == "tier_s")
    {
        if (fresh || current.node == nullptr || current.spec != fx.plugin)
        {
            if (validateBudgetForSlot(fx.plugin, false, false, current.node != nullptr) != engine::DspBudgetError::Ok)
            {
                clearNative(s, 0, slot);
                return;
            }
            mountNative(s, 0, slot, fx.plugin);
        }
    }
    else
        clearNative(s, 0, slot);
}

void PluginCoordinator::syncTrackSlot(const core::model::Project& project, int s, int t, bool fresh)
{
    const auto& tr = project.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
    const bool hasSpec = ! tr.plugin.path.empty() || ! tr.plugin.uri.empty() || ! tr.plugin.pluginId.empty();
    if (tr.mode != core::model::TrackMode::Plugin || ! hasSpec)
    {
        unmount(s, t);
        return;
    }
    if (! fresh && mountedNode(s, t) != nullptr && mountedSpec(s, t) == tr.plugin)
    {
        setTrackSidechain(s, t, tr.plugin.sidechainSourceTrack);
        return;
    }
    if (! mount(s, t, tr.plugin))
        unmount(s, t);
}

void PluginCoordinator::syncEffectSlot(const core::model::Project& project, int s, int slot, bool fresh)
{
    const auto& fx = effectAt(project, s, slot);
    const bool hasSpec = ! fx.plugin.path.empty() || ! fx.plugin.uri.empty() || ! fx.plugin.pluginId.empty();
    if (fx.type != core::model::EffectType::Plugin || ! hasSpec)
    {
        clap_.mountEffect(s, slot, core::model::PluginTrack{});
        unmountEffect(s, slot);
        return;
    }
    if (! fresh && mountedEffectNode(s, slot) != nullptr && mountedSpec(s, 0, slot) == fx.plugin)
    {
        setEffectSidechain(s, slot, fx.plugin.sidechainSourceTrack);
        return;
    }
    if (! mountEffect(s, slot, fx.plugin))
    {
        clap_.mountEffect(s, slot, core::model::PluginTrack{});
        unmountEffect(s, slot);
    }
}

void PluginCoordinator::syncFromProject(const core::model::Project& project)
{
    unmountAll();
    for (int s = 0; s < 16; ++s)
    {
        for (int i = 0; i < engine::kPluginFxSlots; ++i)
            syncEffectSlot(project, s, i, true);
        for (int t = 0; t < 16; ++t)
            syncTrackSlot(project, s, t, true);
    }
}

void PluginCoordinator::syncChanges(const core::ChangeSet& changes, const core::model::Project& project)
{
    for (const auto& path : changes.paths())
    {
        if (path.empty() || path == "project")
        {
            syncFromProject(project);
            return;
        }
        std::string_view rest(path);
        int s = 0, t = 0, unit = 0;
        if (! takeIndex(rest, "scene[", s))
            continue;
        if (rest.empty())
        {
            for (int i = 0; i < engine::kPluginFxSlots; ++i)
                syncEffectSlot(project, s, i, true);
            for (int track = 0; track < 16; ++track)
                syncTrackSlot(project, s, track, true);
            continue;
        }
        if (rest == ".sendFx" || rest == ".masterFx")
        {
            const int slot = 2 * engine::kTracks + (rest == ".masterFx" ? 1 : 0);
            syncEffectSlot(project, s, slot, false);
            continue;
        }
        if (! takeIndex(rest, ".track[", t))
            continue;
        if (takeIndex(rest, ".insertFx[", unit) && unit < 2)
        {
            const int slot = 2 * t + unit;
            syncEffectSlot(project, s, slot, false);
            continue;
        }
        if (rest.empty())
        {
            for (int u = 0; u < 2; ++u)
                syncEffectSlot(project, s, 2 * t + u, false);
        }
        else if (rest != ".plugin" && rest != ".mode")
            continue;
        syncTrackSlot(project, s, t, false);
    }
}

void PluginCoordinator::snapshotStates(core::model::Project& project) const
{
    clap_.snapshotStates(project);
    lv2_.snapshotStates(project);
}

void PluginCoordinator::pollMainThread()
{
    clap_.pollMainThread();
    lv2_.pollMainThread();
}

std::uint32_t PluginCoordinator::changes() const noexcept
{
    return changes_ + clap_.changes() + lv2_.changes();
}
} // namespace services::plugin
