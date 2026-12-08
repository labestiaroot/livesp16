// The samples in the application (plan §8, LIB-012/013): the library's workers, sample pool and per-track slots, wired
// between the model and the engine. domain::EngineSync's sample hook asks for a (scene, track) whenever the model's
// choice may have changed (a project open, a track's sample, a scene copy); TrackSamples loads it on a worker and, on
// the message thread, the new buffer goes to EngineBridge::installSample (the engine takes its own reference; the old
// buffer plays until then). Roots: $Lib = the data root (its Samples/, Recordings/, RenderedAudio/), $Bundle = the open project's bundle (asked for per sync).
//
// The engine's slice maps follow too (SLC-003/004/010): a track's slice table is built from its slice settings
// (cached at each sync) and the frame count of the buffer it plays, and installed when either changes.
//
// Lifetime: create before the EngineHost and destroy after it (the pool must outlive the engine's references);
// detach() before the engine goes. Message thread only.
#pragma once

#include "base/Limits.h"
#include "model/SliceTable.h"
#include "model/Track.h"
#include "services/library/DiskStreamer.h"
#include "services/library/PreviewService.h"
#include "services/library/SampleLibrary.h"
#include "services/library/SamplePool.h"
#include "services/library/TrackSamples.h"
#include "services/library/Workers.h"

#include <bitset>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace app
{
class EngineHost;

class SampleHost
{
public:
    SampleHost(const base::threads::ThreadMap& threads, std::filesystem::path library,
               std::function<std::filesystem::path()> bundle);
    ~SampleHost();
    SampleHost(const SampleHost&) = delete;
    SampleHost& operator= (const SampleHost&) = delete;

    // Installs loaded buffers into this engine and becomes its sync's sample hook.
    void attach(EngineHost& engine);
    void detach(); // before the engine goes: nothing reaches it any more
    // Once per UI frame: completed loads are delivered (and installed), unreferenced buffers beyond the cache freed.
    void frame();
    // Live overdub / layer undo buffer overrides (message thread): installs an immutable buffer onto (scene, track)
    // without touching TrackSamples' file path, or clears it back to TrackSamples::current().
    void installLiveBuffer(int scene, int track, const dsp::SampleBuffer* buffer);
    // Adopts ownership of a buffer allocated with dsp::allocateSampleBuffer (freed in frame() / ~SampleHost() once
    // dsp::SampleBuffer::refs reaches 0) and installs it onto (scene, track).
    void adoptAndInstallLiveBuffer(int scene, int track, dsp::SampleBuffer* buffer);
    void clearLiveBuffer(int scene, int track);
    const dsp::SampleBuffer* currentSample(int scene, int track) const noexcept;
    // The platform's volumes as BROWSE locations and sample roots (app/SampleVolumes: the internal disk, sticks).
    // When the list changed, the project's tracks whose sample was missing are loaded again. True when it changed.
    bool setVolumes(std::vector<services::library::Location> volumes, const model::Project* project);

    services::library::TrackSamples& tracks() noexcept { return *tracks_; }
    services::library::SamplePool& pool() noexcept { return *pool_; }
    services::library::Workers& workers() noexcept { return *workers_; }
    services::library::DiskStreamer& streamer() noexcept { return *streamer_; }
    // BROWSE: the library tree ($Lib = the data root) and the preview feed (installed into the attached engine's
    // preview voice).
    services::library::SampleLibrary& library() noexcept { return *browser_; }
    services::library::PreviewService& preview() noexcept { return *preview_; }

private:
    void installSlices(int scene, int track);

    std::filesystem::path library_;
    std::function<std::filesystem::path()> bundle_;
    std::unique_ptr<services::library::Workers> workers_;
    std::unique_ptr<services::library::DiskStreamer> streamer_;
    std::unique_ptr<services::library::SamplePool> pool_;
    std::unique_ptr<services::library::TrackSamples> tracks_;
    std::unique_ptr<services::library::SampleLibrary> browser_;
    std::unique_ptr<services::library::PreviewService> preview_;
    EngineHost* engine_ = nullptr;
    // Per scene × track (scene · kTracks + track): the slice settings of the last sync and the table last installed.
    std::vector<model::SliceSettings> sliceSettings_;
    std::vector<model::slice::SliceTable> slicesSent_;
    std::vector<bool> slicesValid_;
    std::vector<services::library::SampleHandle> liveOverrides_;
    std::vector<const dsp::SampleBuffer*> ownedLiveBuffers_;
    std::bitset<base::kScenes * base::kTracks> pendingInstall_ {};
};
} // namespace app
