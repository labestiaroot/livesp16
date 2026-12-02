#include "plugin/host/OfflinePlugins.h"

#include "plugin/clap/Presets.h"

#include "base/Log.h"
#include "engine/bridge/EngineBridge.h"

namespace plugin::host
{
namespace
{
constexpr const char* kTag = "clap-render";
}

OfflinePlugins::OfflinePlugins(clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                               clap::HostInfo info)
    : registry_(registry), bridge_(bridge), sampleRate_(sampleRate), info_(std::move(info))
{
}

OfflinePlugins::~OfflinePlugins()
{
    for (auto* n : instruments_)
        n->release();
    for (auto* n : effects_)
        n->release();
}

base::Result<std::unique_ptr<clap::Instance>> OfflinePlugins::make(const std::string& path, const std::string& pluginId,
                                                                   clap::Role role, std::span<const std::byte> state,
                                                                   const std::string& presetRef)
{
    auto made = clap::Instance::create(registry_, path, pluginId, role, info_);
    if (! made)
        return made.error();
    auto& inst = *made.value();
    std::uint32_t kind = 0;
    std::string location, key;
    if (! state.empty())
    {
        if (auto r = inst.loadState(state); ! r)
            APP_LOG_WARN(kTag, "%s: state not restored: %s", pluginId.c_str(), r.error().message.c_str());
    }
    else if (! presetRef.empty() && clap::parsePresetRef(presetRef, kind, location, key))
    {
        // No state (a plug-in that cannot save one): the preset it came from, as PluginTracks::bringUp loads it.
        if (auto r = inst.loadPreset(kind, location, key); ! r)
            APP_LOG_WARN(kTag, "%s: preset %s not loaded: %s", pluginId.c_str(), presetRef.c_str(),
                         r.error().message.c_str());
    }
    // Before activate (CLAP lets it be set at any time on the main thread; a plug-in may size its work by it).
    if (inst.setOfflineRender(true))
        ++offline_;
    if (auto r = inst.activate(sampleRate_); ! r)
        return r.error();
    inst.clearDirty();
    return made;
}

base::Result<void> OfflinePlugins::addInstrument(int scene, int track, const std::string& path,
                                                 const std::string& pluginId, std::span<const std::byte> state,
                                                 bool bypass, const std::string& presetRef)
{
    auto made = make(path, pluginId, clap::Role::Instrument, state, presetRef);
    if (! made)
        return made.error();
    auto* node = new adapters::PluginInstrument(std::move(made.value()));
    node->setBypass(bypass); // before the install: the engine never renders it un-bypassed
    if (! node->installInto(bridge_, scene, track))
    {
        node->release();
        return base::Result<void>::failure("The engine is busy", pluginId);
    }
    instruments_.push_back(node);
    return {};
}

base::Result<void> OfflinePlugins::addEffect(int scene, int slot, const std::string& path, const std::string& pluginId,
                                             std::span<const std::byte> state, const std::string& presetRef)
{
    auto made = make(path, pluginId, clap::Role::Effect, state, presetRef);
    if (! made)
        return made.error();
    auto* node = new adapters::PluginEffect(std::move(made.value()));
    if (! node->installInto(bridge_, scene, slot))
    {
        node->release();
        return base::Result<void>::failure("The engine is busy", pluginId);
    }
    effects_.push_back(node);
    return {};
}

void OfflinePlugins::idle(std::uint32_t nowMs)
{
    for (auto* n : instruments_)
    {
        n->instance().idle(nowMs);
        n->instance().attach(); // dropped from the engine's fades: playable again (a no-op otherwise, or mid-restart)
    }
    for (auto* n : effects_)
    {
        n->instance().idle(nowMs);
        n->refresh(); // a restart may have changed its latency
    }
}
} // namespace plugin::host
