// The PLUGIN tracks of a project (plan §10.2 "Scenes"): which plug-in each (scene, track) holds, and which of them
// are live. Only the current scene's and the queued scene's plug-ins are instances (created, state restored,
// activated, installed into the engine through the bridge); every other slot is stored state. setScenes() moves
// that window: newly needed slots come up at once, slots that leave it are taken down in steps driven by idle()
// (save the state; let the outgoing scene's voices fade — the engine keeps rendering them after a switch — for up
// to kTailWaitMs; detach so the audio thread stops processing; uninstall; release). Message thread.
#pragma once

#include "plugin/adapters/PluginInstrument.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"
#include "plugin/host/PluginRef.h"

#include "base/Limits.h"
#include "base/Result.h"

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace engine::bridge
{
class EngineBridge;
}
namespace plugin::clap
{
class StateStore;
}
namespace plugin::scan
{
class Scanner;
}

namespace plugin::host
{
class PluginTracks
{
public:
    static constexpr std::uint32_t kTailWaitMs = 2000; // how long a leaving slot's voices may ring before it detaches

    PluginTracks(clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                 clap::HostInfo info = {});
    ~PluginTracks(); // releases every live slot (the engine must no longer render them)
    PluginTracks(const PluginTracks&) = delete;
    PluginTracks& operator= (const PluginTracks&) = delete;

    // Puts plug-in `pluginId` of `path` on (scene, track) with `state` (empty = its defaults); live at once when the
    // scene is in the window. Replaces what the slot held.
    base::Result<void> mount(int scene, int track, const std::string& path, const std::string& pluginId,
                             std::span<const std::byte> state = {});
    // A project's slot: the binary from the scanner (resolveBinary), the state from `store` (a missing or damaged
    // state file mounts the plug-in with its defaults and sets lastError()).
    base::Result<void> mount(int scene, int track, const PluginRef& ref, const scan::Scanner& scanner,
                             const clap::StateStore& store);
    void unmount(int scene, int track);
    // What the project stores for the slot (stateFile: the state saveDirty() last wrote, empty = defaults).
    std::optional<PluginRef> ref(int scene, int track) const;
    // Autosave: writes the states changed since they were last written (live plug-ins that marked themselves dirty
    // or were edited, slots taken down since) into `store`. The number written; the first failure stops it.
    base::Result<int> saveDirty(const clap::StateStore& store);
    // The engine's current scene and the queued one (−1 = none).
    void setScenes(int current, int queued);
    // The UI frame: instance pumps, the steps of taking slots down, the bridge's collect.
    void idle(std::uint32_t nowMs);

    bool mounted(int scene, int track) const noexcept;
    bool live(int scene, int track) const noexcept;
    bool busy() const noexcept; // slots still being taken down
    adapters::PluginInstrument* node(int scene, int track) noexcept;
    // The slot's state: the live instance's (saved now) or the stored bytes.
    base::Result<std::vector<std::byte>> state(int scene, int track);
    const std::string& lastError() const noexcept { return lastError_; }

private:
    enum class Phase : std::uint8_t { Empty, Stored, Live, Detaching };
    struct Slot
    {
        Phase phase = Phase::Empty;
        std::string path, pluginId;
        std::vector<std::byte> state;
        std::string stateFile, presetRef; // the project's reference (PluginRef)
        bool bypass = false;
        bool stateUnsaved = false;        // `state` is newer than stateFile
        adapters::PluginInstrument* node = nullptr;
        bool unmountWhenDown = false;
        bool ringOut = true;          // a scene leaving the window: wait for its voices; an unmount: not
        bool downTimed = false;       // downSinceMs is set
        bool detachAsked = false;     // past the ring-out: the audio side was asked to let go
        std::uint32_t downSinceMs = 0;
    };
    static bool valid(int scene, int track) noexcept;
    bool wanted(int scene) const noexcept { return scene == current_ || scene == queued_; }
    void bringUp(int scene, int track);
    void beginDown(int scene, int track, bool ringOut);
    bool stepDown(int scene, int track, std::uint32_t nowMs); // true when finished
    Slot& at(int s, int t) { return slots_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]; }
    const Slot& at(int s, int t) const { return slots_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]; }

    clap::DsoRegistry& registry_;
    engine::bridge::EngineBridge& bridge_;
    double sampleRate_;
    clap::HostInfo info_;
    int current_ = 0, queued_ = -1;
    std::array<std::array<Slot, base::kTracks>, base::kScenes> slots_ {};
    std::string lastError_;
};
} // namespace plugin::host
