// The PLUGIN tracks of the open project in the engine (plan §10.2): plugin::host::PluginTracks driven by the project.
// Every frame the wanted slots are read from the project (a PLUGIN track with a plug-in id: the id and the state's
// content id, Track::plugin) and only the differences are mounted / unmounted, so a project open, undo and the
// TRACK screens take the same path. The engine's current and queued scene (UiFeed) move PluginTracks' live window.
//
// The binaries come from the scanner (plugin/scan): the first PLUGIN track starts a scan of the CLAP search path
// (in the background in the app; its cache makes later starts quick); slots wait for it. A plug-in that is not
// installed stays unmounted until the next scan (rescan()). States live in the bundle's plugins/ store
// (clap::StateStore); autosave writes the changed ones and records their ids in the project (domain/PluginState, no
// undo step). A project that has no bundle yet keeps them in memory until it has one. Message thread.
#pragma once

#include "plugin/clap/DsoRegistry.h"
#include "plugin/host/PluginTracks.h"
#include "plugin/scan/Scanner.h"

#include "base/Limits.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace edit
{
class CommandBus;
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
        plugin::scan::ScanOptions scan;                                      // probe executable, cache file
        std::vector<std::string> searchPaths = plugin::scan::Scanner::defaultSearchPaths();
        bool background = true;                                              // scan on a worker thread
        std::uint32_t autosaveMs = 2000;                                     // how often changed states are written
        std::string installFolder;                                           // shown where to put .clap files
    };
    using BundleDir = std::function<std::filesystem::path()>; // the open project's bundle (empty = none yet)

    // `registry` outlives the engine bridge too: a plug-in released by a message still in the bridge's queues runs
    // its library's code.
    PluginHost(plugin::clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
               edit::CommandBus& bus, BundleDir bundle, Options options);
    ~PluginHost(); // waits for a running scan; releases every plug-in (the engine must no longer render them)
    PluginHost(const PluginHost&) = delete;
    PluginHost& operator= (const PluginHost&) = delete;

    // The UI frame: current / queued scene (0-based, −1 = none) from the engine's feed.
    void frame(std::uint32_t nowMs, int currentScene, int queuedScene);
    // Writes the changed states now (shutdown, before a save); the number written.
    int save();
    void rescan(); // probe the search path again (a plug-in was installed)

    void requestScan() { startScan(); } // SELECT PLUGIN: the first scan, if none ran yet (cheap otherwise)
    std::uint64_t scanGeneration() const noexcept { return scanGeneration_; } // +1 per finished scan
    const plugin::scan::Scanner* scanner() const noexcept { return scanner_.get(); } // the last finished scan
    const std::string& installFolder() const noexcept { return opt_.installFolder; }

    bool scanned() const noexcept { return scanner_ != nullptr; }
    bool scanning() const noexcept { return worker_.joinable(); }
    plugin::host::PluginTracks& tracks() noexcept { return tracks_; }
    const std::string& lastError() const noexcept { return lastError_; }

private:
    struct Mounted
    {
        std::string id, state; // what the slot was mounted from ("" id = nothing)
        bool failed = false;   // the mount failed (retried after the next scan)
        std::uint64_t scan = 0;
    };
    void startScan();
    void adoptScan();
    void reconcile();
    std::filesystem::path storeDir() const;

    edit::CommandBus& bus_;
    BundleDir bundle_;
    Options opt_;
    plugin::host::PluginTracks tracks_;
    std::array<std::array<Mounted, base::kTracks>, base::kScenes> mounted_ {};
    std::unique_ptr<plugin::scan::Scanner> scanner_;
    std::uint64_t scanGeneration_ = 0;
    std::thread worker_;
    std::mutex scanMutex_;
    std::unique_ptr<plugin::scan::Scanner> scanned_; // a finished background scan (under scanMutex_)
    std::atomic<bool> scanDone_ {false};
    std::uint32_t savedMs_ = 0;
    std::string lastError_;
};
} // namespace app
