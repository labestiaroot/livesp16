// The PLUGIN FX slots of a project (plan §10.2 / ADR-TWL-05 Multi-Rack): which plug-in each (scene, FX slot) hosts,
// and which of them are live. Under concurrent Multi-Rack, every populated Track (0..95) and Rack (96..159) slot
// across Racks 0..15 stays live (created, state restored, activated as Role::Effect, wrapped in adapters::PluginEffect
// and installed through the bridge, InstallKind::FxPlugin) so UI focus / scene switches never unmount active CLAP FX.
// Send A (160..163), Send B (164..167), and Master (168..173) are project-global when setGlobalSlotsShared(true) is
// enabled (mounted once globally at canonical scene 0 and mirrored to Engine::fxPlugins_[0..15] without duplicating
// CLAP instances or clobbering across scene switches). Explicit unmount() / replace() takes a slot down atomically;
// saveDirty() writes changed states into a clap::StateStore. A live slot also has the effect panel's handles: its
// remote-control pages (the encoders) and its screen (EDITOR).
//
// PRESETS (app/PluginPresets): replace() puts the fresh instance a preset was tried on in place of the live one, as
// PluginTracks::replace does for an instrument. A slot without a state but with a preset reference (a plug-in that
// cannot save its state) loads that preset when it comes up.
//
// Slot index: engine::fxbank 174-slot logical order (0..95 Track[0..15]x6, 96..159 RackBus[0..15]x4,
// 160..163 Send A x4, 164..167 Send B x4, 168..173 Master x6). The slot's MIX and BYPASS are the model's, through the
// engine (fx/effects/Plugin.h); not kept here. Message thread.
#pragma once

#include "plugin/adapters/PluginEffect.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"
#include "plugin/host/PluginRef.h"

#include "base/Limits.h"
#include "base/Result.h"
#include "engine/fx/FxSlotState.h"

#include <cstddef>
#include <cstdint>
#include <memory>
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
class PluginFxSlots
{
public:
    static constexpr int kSlots = engine::fxbank::kFxSlots;

    PluginFxSlots(clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                  clap::HostInfo info = {});
    ~PluginFxSlots(); // releases every live slot (the engine must no longer run them)
    PluginFxSlots(const PluginFxSlots&) = delete;
    PluginFxSlots& operator=(const PluginFxSlots&) = delete;

    // Puts effect `pluginId` of `path` in (scene, slot) with `state` (empty = its defaults); live at once when the
    // scene is in the window. Replaces what the slot held. Fails (the slot unchanged) when it cannot be created as an
    // audio effect.
    base::Result<void> mount(int scene, int slot, const std::string& path, const std::string& pluginId,
                             std::span<const std::byte> state = {});
    // A project's slot: the binary from the scanner (resolveBinary), the state from `store` (else `held`, the bytes of
    // a state the project named before it had a store to put them in; a missing or damaged state file mounts the
    // plug-in with its defaults and sets lastError()), its preset reference.
    base::Result<void> mount(int scene, int slot, const PluginRef& ref, const scan::Scanner& scanner,
                             const clap::StateStore& store, const std::vector<std::byte>* held = nullptr);
    // A preset load: `fresh`, an inited, inactive instance of the slot's plug-in holding `state` (stored as
    // `stateFile`, "" = not yet), takes the live instance's place, which comes down as for an unmount; a slot whose
    // scene is not live keeps the state only. False when the slot holds no plug-in or another one.
    base::Result<void> replace(int scene, int slot, std::unique_ptr<clap::Instance> fresh, std::vector<std::byte> state,
                               const std::string& stateFile, const std::string& presetRef);
    // The project's preset reference of the slot changed alone (its state did not): kept for ref().
    void setPresetRef(int scene, int slot, const std::string& presetRef);
    void unmount(int scene, int slot);
    // What the project stores for the slot (stateFile: the state saveDirty() last wrote, empty = defaults).
    std::optional<PluginRef> ref(int scene, int slot) const;
    // Autosave: writes the states changed since they were last written (live plug-ins that marked themselves dirty,
    // slots taken down since) into `store`. The number written; the first failure stops it. A live state taken while
    // host edits were still queued for the audio thread is written and stays dirty, so the next autosave writes it
    // again with them; `settle` (a user SAVE) saves it with them now (Instance::saveSettledState).
    base::Result<int> saveDirty(const clap::StateStore& store, bool settle = false);
    // The engine's current scene and the queued one (−1 = none).
    void setScenes(int current, int queued);
    // The UI frame: instance pumps, the encoders' gesture timeouts, uninstalls the bridge's queue refused. (The
    // bridge's collect() is the caller's: PluginTracks::idle runs it.)
    void idle(std::uint32_t nowMs);

    // Enables canonical project-global addressing for Send A/B & Master (scene 0) and RackBus (rack index).
    void setGlobalSlotsShared(bool shared) noexcept { globalSlotsShared_ = shared; }
    bool globalSlotsShared() const noexcept { return globalSlotsShared_; }

    bool mounted(int scene, int slot) const noexcept;
    bool live(int scene, int slot) const noexcept;
    bool failed(int scene, int slot) const noexcept; // its bring-up gave up (logged; lastError())
    bool busy() const noexcept; // uninstalls still waiting for the bridge
    int liveCount() const noexcept; // slots currently holding a live or detaching instance
    adapters::PluginEffect* node(int scene, int slot) noexcept;
    // The live slot's encoder pages and screen (null while it is not live). Valid until the slot is taken down: compare
    // generation() before using one kept from an earlier frame.
    clap::RemoteControls* controls(int scene, int slot) noexcept;
    clap::PluginScreen* screen(int scene, int slot) noexcept;
    std::uint64_t generation(int scene, int slot) const noexcept; // bumps whenever the slot's live instance changes
    // The slot's state: the live instance's (saved now, with the edits still queued) or the stored bytes.
    base::Result<std::vector<std::byte>> state(int scene, int slot);
    // What a save would record for the slot now, without writing it: PluginTracks::stateNow.
    base::Result<std::vector<std::byte>> stateNow(int scene, int slot);
    const std::string& lastError() const noexcept { return lastError_; }
    std::uint64_t busyRetries() const noexcept { return busyRetries_; }
    bool transientBusy(int scene, int slot) const noexcept
    {
        if (! valid(scene, slot))
            return false;
        const Slot& s = at(resolveScene(scene, slot), slot);
        return s.busyTries > 0 && ! s.failed;
    }

private:
    enum class Phase : std::uint8_t
    {
        Empty,
        Stored,
        Live,
        Down
    }; // Down: the uninstall waits for the bridge's queue
    struct Slot
    {
        Phase phase = Phase::Empty;
        std::string path, pluginId;
        std::vector<std::byte> state;
        std::string stateFile, presetRef; // the project's reference (PluginRef)
        bool stateUnsaved = false;        // `state` is newer than stateFile
        bool unmountWhenDown = false;
        bool failed = false;         // bringUp() gave up (logged): not retried until the slot is mounted again
        std::uint16_t busyTries = 0; // bringUp()s the engine's install queue refused in a row
        std::uint16_t busyBackoff = 0; // frames to wait before retrying transient bridge backpressure
        adapters::PluginEffect* node = nullptr;
        std::unique_ptr<clap::Instance> waiting; // replace(): the instance bringUp() takes instead of creating one
        std::unique_ptr<clap::RemoteControls> controls;
        std::unique_ptr<clap::PluginScreen> screen;
        std::uint64_t generation = 0;
        std::uint16_t installedMask = 0; // scenes in Engine::fxPlugins_ holding a ref to `node`
    };
    static bool valid(int scene, int slot) noexcept;
    int resolveScene(int scene, int slot) const noexcept;
    bool isSharedGlobalSlot(int scene, int slot) const noexcept;
    base::Result<void> place(int scene, int slot, const std::string& path, const std::string& pluginId,
                             std::span<const std::byte> state, const std::string& presetRef);
    bool wanted(int scene) const noexcept { return scene >= 0 && scene < base::kScenes; }
    void bringUp(int scene, int slot);
    void beginDown(int scene, int slot);
    bool stepDown(int scene, int slot); // true when finished
    void reset(Slot& s);                // back to Empty, the generation kept
    Slot& at(int scene, int slot) { return slots_[static_cast<std::size_t>(scene * kSlots + slot)]; }
    const Slot& at(int scene, int slot) const { return slots_[static_cast<std::size_t>(scene * kSlots + slot)]; }

    clap::DsoRegistry& registry_;
    engine::bridge::EngineBridge& bridge_;
    double sampleRate_;
    clap::HostInfo info_;
    int current_ = 0, queued_ = -1;
    bool globalSlotsShared_ = false;
    std::vector<Slot> slots_; // kScenes × kSlots
    std::string lastError_;
    std::uint64_t busyRetries_ = 0;
};
} // namespace plugin::host
