// The PLUGIN tracks of the open project in the engine (plan §10.2 / ADR-TWL-05 Multi-Rack): plugin::host::PluginTracks
// driven by the project. Every frame the wanted slots are read from the project (a PLUGIN track with a plug-in id:
// the id and the state's content id, Track::plugin) and only the differences are mounted / unmounted, so a project
// open, undo and the TRACK screens take the same path. All populated Racks 0..15 stay live concurrently across UI
// focus / scene switches.
//
// The binaries come from the scanner (plugin/scan): the first PLUGIN track starts a scan of the CLAP search path
// (in the background in the app; its cache makes later starts quick); slots wait for it. A plug-in that is not
// installed stays unmounted until the next scan (rescan()). States live in the bundle's plugins/ store
// (clap::StateStore); autosave writes the changed ones and records their ids in the project (domain/PluginState, no
// undo step). A project that has no bundle yet keeps them in memory until it has one; a project replaced (OPEN, CREATE
// NEW) takes what was held in memory with it, a save before the next frame writes none of its states, and the next
// frame mounts every slot of the new one afresh. A user SAVE
// writes them first (saveFor, the Document's before-save hook), with the knob turns still queued for the audio thread
// in them (Instance::saveSettledState), so a save right after a knob turn keeps it. A track's BYPASS
// (Track::plugin.bypass) reaches its plug-in without mounting it again.
//
// PRESETS (app/PluginPresets over presetSlot()): a preset loaded on a track replaces its instance with the fresh one
// it was tried on and makes the project name the new state and preset (Track::plugin.preset) as one undo step, the
// state from before recorded first; undo or redo mounts the slot again from the state it names. States a preset load
// names while the project has no bundle (or its store cannot take them) are held in memory, mounted from there, and
// put into the store of the next save.
//
// PLUGIN FX slots (FX1 / FX2 of every track, SEND, MASTER whose effect is PLUGIN with a plug-in: EffectSlot::plugin)
// take the same path through plugin::host::PluginFxSlots (fx()): reconciled from the project every frame, the same
// window, the same store, the same SAVE; their states are recorded with domain::recordFxPluginState. Their PRESETS are
// the tracks' (presetFxSlot): a load replaces the slot's instance and names the new state and preset
// (EffectSlot::plugin.preset) with domain::setFxPluginState, one undo step, the state from before recorded first. A
// preset reference that changes alone mounts the slot again only when it has no state (the preset is its sound then),
// as for a track. Message thread.
//
// RENDER AUDIO hosts its own instances of the plug-ins (domain::render::OfflineRender) from what forRender() gives it:
// this host's libraries, the binaries the slots run, and the states as the user hears them now.
#pragma once

#include "app/PluginPresets.h"
#include "domain/ModelSlots.h"
#include "domain/Render.h"

#include "plugin/clap/DsoRegistry.h"
#include "plugin/host/PluginFxSlots.h"
#include "plugin/host/PluginTracks.h"
#include "plugin/scan/Scanner.h"

#include "base/Limits.h"
#include "engine/fx/FxSlotState.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace edit
{
class CommandBus;
}
namespace model
{
struct Project;
}
namespace engine::bridge
{
class EngineBridge;
}

namespace app
{
class PluginHost
{
public:
    struct Options
    {
        plugin::scan::ScanOptions scan; // probe executable, cache file
        std::vector<std::string> searchPaths = plugin::scan::Scanner::defaultSearchPaths();
        bool background = true;          // scan on a worker thread
        std::uint32_t autosaveMs = 2000; // how often changed states are written
        std::string installFolder;       // shown where to put .clap files
        std::string presetsFolder;       // the user presets' root (<shared>/Presets/Plugins; "" = none can be saved)
        std::size_t rssCeilingMb = 700;  // SP16:LIVE Plane B DDR3 RSS ceiling (<= 700-720 MiB); 0 = disabled
        int maxLivePlugins = 0;          // optional cap on total live CLAP instances (0 = unlimited)
    };
    using BundleDir = std::function<std::filesystem::path()>; // the open project's bundle (empty = none yet)

    // `registry` outlives the engine bridge too: a plug-in released by a message still in the bridge's queues runs
    // its library's code.
    PluginHost(plugin::clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
               edit::CommandBus& bus, BundleDir bundle, Options options);
    ~PluginHost(); // waits for a running scan; releases every plug-in (the engine must no longer render them)
    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;

    // The UI frame: current / queued scene (0-based, −1 = none) from the engine's feed.
    void frame(std::uint32_t nowMs, int currentScene, int queuedScene);
    // Writes the changed states now into the open bundle (autosave; `settle`: with the edits still queued for the
    // audio thread, as at shut-down); the number written.
    int save(bool settle = false);
    // A user SAVE / SAVE AS / CREATE NEW into `bundle` (app::Document's before-save hook): the changed states are
    // written now and their ids recorded in the project, so the chunks the save writes name them. The open bundle's
    // store is written first (a SAVE AS that fails leaves the open file complete); into another bundle every state of
    // that store is then put into that bundle's store too, the ones undo can bring back included (a never-saved
    // project: straight into it). A state that could not be written fails it (the save must not write a project
    // naming a state that is not there); the ones written before it are recorded.
    base::Result<void> saveFor(const std::filesystem::path& bundle);
    void rescan(); // probe the search path again (a plug-in was installed)
    // RENDER AUDIO: what a render of `copy` (a copy of the open project, taken now) needs to host its plug-ins as the
    // user hears them. Every PLUGIN track's and PLUGIN FX slot's state id in `copy` becomes that of the slot's state
    // now, as a save would record it (a live plug-in that changed is saved now; the slot keeps those bytes for the
    // autosave, nothing is written): the render reads those bytes from memory, any other state from the bundle's store.
    // A binary is the one the live slot runs, else the scan's. Use it at once (it refers to this host's scan).
    domain::render::Plugins forRender(model::Project& copy);

    // Before a plug-in leaves its slot for another or none (SELECT PLUGIN, SELECT EFFECT PLUGIN): its live state, with
    // the turns since the last autosave, recorded in the project without an undo step, so the step that replaces it
    // brings them back. (A TRACK TYPE or FX type change does the same by itself: the slot keeps its plug-in.)
    void keepTrackState(int scene, int track);
    void keepFxState(int scene, int slot, int track); // FxSlot order: FX1, FX2, SEND, MASTER
    void keepChainFxState(int scene, const domain::ChainAddress& addr);
    // Before copying a track or scene: capture any live CLAP instrument + FX states (settled, 0 undo step) so clones
    // read the latest edits and stay isolated by content hash.
    void snapshotTrackStates(int scene, int track);
    void snapshotSceneStates(int scene);
    void snapshotChainStates(int scene, domain::ChainTarget target, int busIndex);

    void requestScan() { startScan(); } // SELECT PLUGIN: the first scan, if none ran yet (cheap otherwise)
    std::uint64_t scanGeneration() const noexcept { return scanGeneration_; }        // +1 per finished scan
    const plugin::scan::Scanner* scanner() const noexcept { return scanner_.get(); } // the last finished scan
    const std::string& installFolder() const noexcept { return opt_.installFolder; }

    bool scanned() const noexcept { return scanner_ != nullptr; }
    bool scanning() const noexcept { return worker_.joinable(); }
    plugin::host::PluginTracks& tracks() noexcept { return tracks_; }
    plugin::host::PluginFxSlots& fx() noexcept { return fx_; } // PLUGIN FX slots (engine::fxbank slot order)
    int livePluginCount() const noexcept { return tracks_.liveCount() + fx_.liveCount(); }
    const std::string& lastError() const noexcept { return lastError_; }

    // PRESETS: the library and the slot of (scene, track)'s PLUGIN instrument (null: no live plug-in there). The slot
    // acts on whatever that track holds when it is used: callers check the plug-in is still the one they listed.
    const PluginPresets& presets() const noexcept { return presets_; }
    std::unique_ptr<PresetSlot> presetSlot(int scene, int track);
    // The same for the PLUGIN FX slot `slot` (FxSlot order: FX1, FX2, SEND, MASTER) of `track` (inserts) in `scene`.
    std::unique_ptr<PresetSlot> presetFxSlot(int scene, int slot, int track);
    // And for any unified 174-slot DeviceChain address.
    std::unique_ptr<PresetSlot> presetChainFxSlot(int scene, const domain::ChainAddress& addr);

private:
    struct Mounted
    {
        std::string id, state; // what the slot was mounted from ("" id = nothing)
        bool failed = false;   // the mount failed (retried after the next scan)
        std::uint64_t scan = 0;
        bool bypass = false; // the BYPASS the slot has (a change alone does not mount again)
        std::string preset;  // the preset reference it has (a change alone mounts again only without a state)
    };
    class TrackSlot;
    class FxSlot;
    void startScan();
    void adoptScan();
    // False when the project was replaced (OPEN, CREATE NEW) since the last frame: the slots still hold the one before;
    // its held states are dropped.
    bool sameProject();
    bool canMountPlugin();
    void reconcile();
    // The changed states into store `dir`, their ids into the project (`settle`: Instance::saveSettledState).
    base::Result<int> saveInto(const std::filesystem::path& dir, bool settle); // the first failure, the rest tried
    void reconcileFx(const plugin::clap::StateStore& store);
    void keepFxState(int scene, int engineSlot);
    void keepActiveFxState(int scene, int engineSlot);
    // The bytes of `stateId` while held (put into `store` first when there is one now: then null).
    const std::vector<std::byte>* heldFor(const std::string& stateId, const plugin::clap::StateStore& store);
    void recordFxStates();
    std::filesystem::path storeDir() const;
    // A preset's state: put into the open store (else held); its content id ("" for no state).
    std::string keep(const std::vector<std::byte>& state);
    base::Result<void> commitPreset(int scene, int track, std::vector<std::byte> before,
                                    std::unique_ptr<plugin::clap::Instance> fresh, std::vector<std::byte> after,
                                    std::string ref, std::string_view label, model::PresetMark mark);
    base::Result<void> commitFxPreset(int scene, int engineSlot, std::vector<std::byte> before,
                                      std::unique_ptr<plugin::clap::Instance> fresh, std::vector<std::byte> after,
                                      std::string ref, std::string_view label, model::PresetMark mark);

    edit::CommandBus& bus_;
    plugin::clap::DsoRegistry& registry_;
    BundleDir bundle_;
    Options opt_;
    plugin::host::PluginTracks tracks_;
    PluginPresets presets_;
    std::unordered_map<std::string, std::vector<std::byte>> held_; // content id → state not in a store yet
    std::array<std::array<Mounted, base::kTracks>, base::kScenes> mounted_{};
    plugin::host::PluginFxSlots fx_;
    std::array<std::array<Mounted, engine::fxbank::kFxSlots>, base::kScenes> mountedFx_{};
    std::unique_ptr<plugin::scan::Scanner> scanner_;
    std::uint64_t scanGeneration_ = 0;
    std::thread worker_;
    std::mutex scanMutex_;
    std::unique_ptr<plugin::scan::Scanner> scanned_; // a finished background scan (under scanMutex_)
    std::atomic<bool> scanDone_{false};
    std::uint32_t savedMs_ = 0;
    std::string lastError_;
    std::uint64_t project_; // the bus's generation the slots were reconciled with
};
} // namespace app
