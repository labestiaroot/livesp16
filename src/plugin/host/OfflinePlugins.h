// The CLAP plug-ins of one offline render (RENDER AUDIO; v1's offline engine hosted its own the same way): each PLUGIN
// track's instrument and PLUGIN FX slot's effect the render plays, created from the live host's DsoRegistry (one init
// per library), its state restored, clap.render set to offline where the plug-in has it (it may take its time and must
// not drop work), activated and installed into the render engine's bridge at once. There is no scene window as in
// PluginTracks: a render plays few scenes, and the engine renders only its current scene's plug-ins (and the fades).
//
// Threads: the render's thread creates the instances, so it is their main thread; the render's engine blocks run on it
// marked real-time, which makes it their audio thread inside a block (Instance::onAudioThread), and start_processing
// names it too. idle() between blocks is the main-thread pump (on_main_thread, restarts, timers on the render's clock,
// latency); it also re-attaches an instrument the engine dropped from its fades, which plays again when its scene comes
// back.
//
// Released with the render, the engine stopped: its bridge drops the engine's references, this object its own. The last
// one deletes the instance, whose destructor stops a plug-in still processing on this thread (the one that processed
// it), then deactivates and destroys it, as CLAP orders it. Message thread (the render's).
#pragma once

#include "plugin/adapters/PluginEffect.h"
#include "plugin/adapters/PluginInstrument.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"

#include "base/Result.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace engine::bridge
{
class EngineBridge;
}

namespace plugin::host
{
class OfflinePlugins
{
public:
    // `registry` outlives the engine's bridge too: a plug-in it still holds runs its library's code when released.
    OfflinePlugins(clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                   clap::HostInfo info = {});
    ~OfflinePlugins(); // the host's references (the engine's go with its bridge)
    OfflinePlugins(const OfflinePlugins&) = delete;
    OfflinePlugins& operator= (const OfflinePlugins&) = delete;

    // (scene, track)'s instrument, (scene, FX slot)'s effect (engine::fxbank order): plug-in `pluginId` of `path`,
    // `state` restored (empty = its defaults, or the preset `presetRef` names when it has one, as the live host loads a
    // plug-in that cannot save its state; a state or preset it rejects leaves its defaults and is logged), installed.
    // Fails with the reason the render reports (not loadable, not an effect, cannot start its audio, the engine busy).
    base::Result<void> addInstrument(int scene, int track, const std::string& path, const std::string& pluginId,
                                     std::span<const std::byte> state, bool bypass, const std::string& presetRef = {});
    base::Result<void> addEffect(int scene, int slot, const std::string& path, const std::string& pluginId,
                                 std::span<const std::byte> state, const std::string& presetRef = {});
    // Between blocks: every instance's main-thread pump; `nowMs` is the render's clock (the audio rendered so far).
    void idle(std::uint32_t nowMs);

    std::size_t size() const noexcept { return instruments_.size() + effects_.size(); }
    std::size_t offline() const noexcept { return offline_; } // instances that took clap.render's offline mode

private:
    base::Result<std::unique_ptr<clap::Instance>> make(const std::string& path, const std::string& pluginId,
                                                       clap::Role role, std::span<const std::byte> state,
                                                       const std::string& presetRef);

    clap::DsoRegistry& registry_;
    engine::bridge::EngineBridge& bridge_;
    double sampleRate_;
    clap::HostInfo info_;
    std::vector<adapters::PluginInstrument*> instruments_; // one reference each (the engine holds its own)
    std::vector<adapters::PluginEffect*> effects_;
    std::size_t offline_ = 0;
};
} // namespace plugin::host
