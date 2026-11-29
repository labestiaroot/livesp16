#include "app/PluginHost.h"

#include "base/Log.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginRef.h"

namespace app
{
namespace
{
std::unique_ptr<plugin::scan::Scanner> runScan(const plugin::scan::ScanOptions& options,
                                               const std::vector<std::string>& dirs)
{
    auto s = std::make_unique<plugin::scan::Scanner>(options);
    if (! options.cacheFile.empty())
        (void) s->loadCache(); // a missing or stale cache only costs probes
    s->scanAll(dirs);
    if (! options.cacheFile.empty())
        if (auto saved = s->saveCache(); ! saved)
            APP_LOG_WARN("plugin", "scan cache: %s", saved.error().message.c_str());
    return s;
}
} // namespace

PluginHost::PluginHost(plugin::clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                       edit::CommandBus& bus, BundleDir bundle, Options options)
    : bus_(bus), bundle_(std::move(bundle)), opt_(std::move(options)), tracks_(registry, bridge, sampleRate)
{
}

PluginHost::~PluginHost()
{
    if (worker_.joinable())
        worker_.join();
}

std::filesystem::path PluginHost::storeDir() const
{
    const auto b = bundle_ ? bundle_() : std::filesystem::path {};
    return b.empty() ? b : b / "plugins";
}

void PluginHost::startScan()
{
    if (scanner_ != nullptr || worker_.joinable())
        return;
    APP_LOG_INFO("plugin", "scanning %zu CLAP folder(s)", opt_.searchPaths.size());
    if (! opt_.background)
    {
        scanner_ = runScan(opt_.scan, opt_.searchPaths);
        ++scanGeneration_;
        return;
    }
    scanDone_ = false;
    worker_ = std::thread([this, options = opt_.scan, dirs = opt_.searchPaths] {
        auto s = runScan(options, dirs);
        const std::lock_guard lock(scanMutex_);
        scanned_ = std::move(s);
        scanDone_ = true;
    });
}

void PluginHost::adoptScan()
{
    if (! worker_.joinable() || ! scanDone_)
        return;
    worker_.join();
    const std::lock_guard lock(scanMutex_);
    scanner_ = std::move(scanned_);
    ++scanGeneration_;
    std::size_t usable = 0;
    for (const auto& f : scanner_->files())
        usable += f.blocked.empty() ? f.plugins.size() : 0;
    APP_LOG_INFO("plugin", "scan: %zu binaries, %zu plug-ins usable", scanner_->files().size(), usable);
}

void PluginHost::rescan()
{
    if (worker_.joinable())
        return; // one is running
    scanner_.reset();
    startScan();
}

void PluginHost::reconcile()
{
    const auto& project = bus_.project();
    const auto dir = storeDir();
    const plugin::clap::StateStore store(dir.string());
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& track = project.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
            const bool wanted = track.type == model::TrackType::Plugin && ! track.plugin.id.empty();
            auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            if (! wanted)
            {
                if (! m.id.empty())
                {
                    tracks_.unmount(s, t);
                    m = {};
                }
                continue;
            }
            if (m.id == track.plugin.id && m.state == track.plugin.state && (! m.failed || m.scan == scanGeneration_))
                continue;
            if (scanner_ == nullptr)
                startScan(); // in the background: the slot waits for it
            if (scanner_ == nullptr)
                continue;
            plugin::host::PluginRef ref;
            ref.pluginId = track.plugin.id;
            ref.stateFile = track.plugin.state;
            auto r = tracks_.mount(s, t, ref, *scanner_, store);
            m = {track.plugin.id, track.plugin.state, ! r, scanGeneration_};
            if (! r)
            {
                tracks_.unmount(s, t);
                lastError_ = r.error().message;
                APP_LOG_WARN("plugin", "scene %d track %d: %s: %s", s + 1, t + 1, track.plugin.id.c_str(),
                             lastError_.c_str());
            }
            else if (! tracks_.lastError().empty() && ! track.plugin.state.empty())
                APP_LOG_WARN("plugin", "scene %d track %d: state %s: %s", s + 1, t + 1, track.plugin.state.c_str(),
                             tracks_.lastError().c_str());
        }
}

int PluginHost::save()
{
    const auto dir = storeDir();
    if (dir.empty())
        return 0; // no bundle yet: the states stay in memory
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const plugin::clap::StateStore store(dir.string());
    auto written = tracks_.saveDirty(store);
    if (! written)
    {
        lastError_ = written.error().message;
        APP_LOG_WARN("plugin", "saving states: %s", lastError_.c_str());
    }
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            if (m.id.empty() || m.failed)
                continue;
            const auto ref = tracks_.ref(s, t);
            if (! ref || ref->stateFile.empty() || ref->stateFile == m.state)
                continue;
            m.state = ref->stateFile; // before the project changes: not a reason to mount again
            domain::plugins::recordPluginState(bus_, s, t, ref->stateFile);
        }
    return written ? written.value() : 0;
}

void PluginHost::frame(std::uint32_t nowMs, int currentScene, int queuedScene)
{
    adoptScan();
    tracks_.setScenes(currentScene, queuedScene);
    reconcile();
    tracks_.idle(nowMs);
    if (nowMs - savedMs_ >= opt_.autosaveMs)
    {
        savedMs_ = nowMs;
        save();
    }
}
} // namespace app
