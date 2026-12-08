#include "app/SampleHost.h"

#include "app/EngineHost.h"
#include "base/Limits.h"
#include "base/Log.h"
#include "domain/SliceEdits.h"
#include "dsp/SampleBuffer.h"
#include "engine/bridge/EngineBridge.h"

#include <algorithm>

namespace app
{
namespace lib = services::library;

SampleHost::SampleHost(const base::threads::ThreadMap& threads, std::filesystem::path library,
                       std::function<std::filesystem::path()> bundle)
    : library_(std::move(library)), bundle_(std::move(bundle)),
      sliceSettings_(static_cast<std::size_t>(base::kScenes * base::kTracks)),
      slicesSent_(static_cast<std::size_t>(base::kScenes * base::kTracks)),
      slicesValid_(static_cast<std::size_t>(base::kScenes * base::kTracks), false),
      liveOverrides_(static_cast<std::size_t>(base::kScenes * base::kTracks))
{
    workers_ = std::make_unique<lib::Workers>(threads);
    streamer_ = std::make_unique<lib::DiskStreamer>(threads);
    pool_ = std::make_unique<lib::SamplePool>(*workers_);
    lib::SampleRoots roots;
    roots.library = library_;
    tracks_ = std::make_unique<lib::TrackSamples>(*pool_, roots);
    pool_->onReplaced = [t = tracks_.get()](const dsp::SampleBuffer* o, const dsp::SampleBuffer* n)
    { t->replace(o, n); };
    browser_ = std::make_unique<lib::SampleLibrary>(*workers_);
    if (! library_.empty())
        if (auto r = browser_->setRoot(library_); ! r)
            APP_LOG_WARN("samples", "library %s: %s", library_.string().c_str(), r.error().message.c_str());
    preview_ = std::make_unique<lib::PreviewService>(*pool_, *workers_, base::kEngineRate);
}

SampleHost::~SampleHost()
{
    detach();
    streamer_.reset();
    preview_.reset(); // its own buffers, before the pool
    tracks_.reset();  // the slots' references back to the pool, then the pool frees what nobody holds
    pool_.reset();
    workers_.reset();
    for (const auto* b : ownedLiveBuffers_)
        if (b != nullptr && b->refs.load(std::memory_order_acquire) == 0)
            dsp::freeSampleBuffer(b);
}

void SampleHost::attach(EngineHost& engine)
{
    engine_ = &engine;
    pendingInstall_.reset();
    tracks_->onInstalled = [this](base::SceneIndex s, base::TrackIndex t, const dsp::SampleBuffer* buffer)
    {
        const auto at = static_cast<std::size_t>(s.value() * base::kTracks + t.value());
        liveOverrides_[at].reset();
        if (engine_ != nullptr)
        {
            if (engine_->bridge().installSample(s.value(), t.value(), buffer))
                pendingInstall_.reset(at);
            else
            {
                pendingInstall_.set(at);
                APP_LOG_WARN("samples", "scene %d track %d: the engine's queue is full, the sample waits for a re-sync",
                             s.value() + 1, t.value() + 1);
            }
        }
        installSlices(s.value(), t.value()); // the table follows the new frame count
    };
    preview_->onPlay = [this](const dsp::SampleBuffer* b) {
        return engine_ != nullptr && engine_->bridge().installPreview(b);
    };
    engine.sync().setSampleHook(
        [this](const model::Project& p, int scene, int track)
        {
            auto roots = tracks_->roots();
            roots.bundle = bundle_ ? bundle_() : std::filesystem::path {};
            tracks_->setRoots(std::move(roots));
            tracks_->sync(p, base::SceneIndex(scene), base::TrackIndex(track), base::kEngineRate,
                          [](base::SceneIndex s, base::TrackIndex t, base::Result<lib::SampleHandle> r,
                             const lib::LoadInfo&)
                          {
                              if (! r)
                                  APP_LOG_WARN("samples", "scene %d track %d: %s", s.value() + 1, t.value() + 1,
                                               r.error().message.c_str());
                          });
            const auto at = static_cast<std::size_t>((scene & (base::kScenes - 1)) * base::kTracks +
                                                     (track & (base::kTracks - 1)));
            sliceSettings_[at] = p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
                                     .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))]
                                     .slices;
            installSlices(scene, track);
        });
}

void SampleHost::installSlices(int scene, int track)
{
    if (engine_ == nullptr)
        return;
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto at = static_cast<std::size_t>(scene * base::kTracks + track);
    const auto* buffer = currentSample(scene, track);
    const auto table = domain::slice::buildTable(sliceSettings_[at], buffer != nullptr ? buffer->frames : 0);
    if (slicesValid_[at] && slicesSent_[at].slices == table.slices && slicesSent_[at].window == table.window &&
        slicesSent_[at].frames == table.frames && slicesSent_[at].points == table.points)
        return;
    if (! engine_->bridge().install(engine::bridge::InstallKind::SliceMap, scene, track,
                                    std::make_unique<model::slice::SliceTable>(table)))
    {
        slicesValid_[at] = false; // the next sync posts it again
        return;
    }
    slicesSent_[at] = table;
    slicesValid_[at] = true;
}

void SampleHost::installLiveBuffer(int scene, int track, const dsp::SampleBuffer* buffer)
{
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto at = static_cast<std::size_t>(scene * base::kTracks + track);
    liveOverrides_[at] = lib::SampleHandle::retain(buffer);
    if (engine_ != nullptr)
    {
        if (engine_->bridge().installSample(scene, track, buffer))
            pendingInstall_.reset(at);
        else
        {
            pendingInstall_.set(at);
            APP_LOG_WARN("samples", "scene %d track %d: the engine's queue is full, live buffer waits", scene + 1,
                         track + 1);
        }
        installSlices(scene, track);
    }
}

void SampleHost::adoptAndInstallLiveBuffer(int scene, int track, dsp::SampleBuffer* buffer)
{
    if (buffer == nullptr)
        return;
    ownedLiveBuffers_.push_back(buffer);
    installLiveBuffer(scene, track, buffer);
}

void SampleHost::clearLiveBuffer(int scene, int track)
{
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto at = static_cast<std::size_t>(scene * base::kTracks + track);
    if (! liveOverrides_[at])
        return;
    liveOverrides_[at].reset();
    if (engine_ != nullptr)
    {
        const auto* fallback = tracks_->current(base::SceneIndex(scene), base::TrackIndex(track));
        if (engine_->bridge().installSample(scene, track, fallback))
            pendingInstall_.reset(at);
        else
        {
            pendingInstall_.set(at);
            APP_LOG_WARN("samples", "scene %d track %d: the engine's queue is full, fallback waits", scene + 1,
                         track + 1);
        }
        installSlices(scene, track);
    }
}

const dsp::SampleBuffer* SampleHost::currentSample(int scene, int track) const noexcept
{
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto at = static_cast<std::size_t>(scene * base::kTracks + track);
    if (liveOverrides_[at])
        return liveOverrides_[at].get();
    return tracks_->current(base::SceneIndex(scene), base::TrackIndex(track));
}

void SampleHost::detach()
{
    pendingInstall_.reset();
    std::fill(slicesValid_.begin(), slicesValid_.end(), false); // another engine starts without tables
    for (auto& h : liveOverrides_)
        h.reset();
    if (engine_ != nullptr)
        engine_->sync().setSampleHook({});
    if (tracks_)
        tracks_->onInstalled = {};
    if (preview_)
    {
        preview_->stop();
        preview_->onPlay = {};
    }
    engine_ = nullptr;
}

bool SampleHost::setVolumes(std::vector<lib::Location> volumes, const model::Project* project)
{
    if (! browser_->setRemovable(std::move(volumes)))
        return false;
    auto roots = browser_->roots();
    roots.bundle = tracks_->roots().bundle;
    tracks_->setRoots(std::move(roots));
    std::string names;
    for (const auto& l : browser_->locations())
        names += (names.empty() ? "" : ", ") + l.alias + " = " + l.root.string();
    APP_LOG_INFO("samples", "locations: %s", names.c_str());
    if (project != nullptr)
        tracks_->retryFailed(*project, base::kEngineRate);
    return true;
}

void SampleHost::frame()
{
    workers_->pump();
    preview_->tick();
    pool_->collect();
    if (engine_ != nullptr && pendingInstall_.any())
    {
        for (std::size_t idx = 0; idx < pendingInstall_.size(); ++idx)
        {
            if (! pendingInstall_.test(idx))
                continue;
            const int s = static_cast<int>(idx / base::kTracks);
            const int t = static_cast<int>(idx % base::kTracks);
            if (engine_->bridge().installSample(s, t, currentSample(s, t)))
            {
                pendingInstall_.reset(idx);
                installSlices(s, t);
            }
        }
    }
    std::erase_if(ownedLiveBuffers_, [](const dsp::SampleBuffer* b) {
        if (b == nullptr)
            return true;
        if (b->refs.load(std::memory_order_acquire) != 0)
            return false;
        dsp::freeSampleBuffer(b);
        return true;
    });
}
} // namespace app
