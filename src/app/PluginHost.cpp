#include "app/PluginHost.h"

#include "app/Document.h"
#include "app/Telemetry.h"
#include "base/Log.h"
#include "base/Sha256.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/FxEdits.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "model/PluginStates.h"
#include "model/Project.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginRef.h"

#include <map>
#include <optional>
#include <set>

namespace app
{
namespace
{
std::unique_ptr<plugin::scan::Scanner> runScan(const plugin::scan::ScanOptions& options,
                                               const std::vector<std::string>& dirs)
{
    auto s = std::make_unique<plugin::scan::Scanner>(options);
    if (! options.cacheFile.empty())
        (void)s->loadCache(); // a missing or stale cache only costs probes
    s->scanAll(dirs);
    if (! options.cacheFile.empty())
        if (auto saved = s->saveCache(); ! saved)
            APP_LOG_WARN("plugin", "scan cache: %s", saved.error().message.c_str());
    return s;
}

int canonicalFxScene(int scene, int engineSlot) noexcept
{
    if (engineSlot >= engine::fxbank::kSendASlotBase)
        return 0; // Send A (160..163), Send B (164..167), Master (168..173) are project-global
    if (engineSlot >= engine::fxbank::kRackSlotBase)
        return (engineSlot - engine::fxbank::kRackSlotBase) / engine::fxbank::kRackUnits;
    return scene;
}

bool isCanonicalFxEntry(int scene, int engineSlot) noexcept
{
    return canonicalFxScene(scene, engineSlot) == scene;
}
} // namespace

PluginHost::PluginHost(plugin::clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                       edit::CommandBus& bus, BundleDir bundle, Options options)
    : bus_(bus), registry_(registry), bundle_(std::move(bundle)), opt_(std::move(options)),
      tracks_(registry, bridge, sampleRate), presets_(opt_.presetsFolder), fx_(registry, bridge, sampleRate),
      project_(bus.generation())
{
    fx_.setGlobalSlotsShared(true);
    if (opt_.sessionFolder.empty()) // tools and tests without one: a folder of this process in the temp directory
        opt_.sessionFolder = (std::filesystem::path(base::os::tempDirectory()) /
                              ("livesp16-plugin-session-" + std::to_string(base::os::processId())))
                                 .string();
}

bool PluginHost::canMountPlugin()
{
    if (opt_.maxLivePlugins > 0 && livePluginCount() >= opt_.maxLivePlugins)
    {
        lastError_ = "Live plug-in slot limit reached";
        APP_LOG_WARN("plugin", "%s (%d/%d live)", lastError_.c_str(), livePluginCount(), opt_.maxLivePlugins);
        return false;
    }
    if (opt_.rssCeilingMb > 0)
    {
        const std::uint64_t rssKb = app::readRssKb();
        const std::uint64_t limitKb = static_cast<std::uint64_t>(opt_.rssCeilingMb) * 1024u;
        if (rssKb > 0 && rssKb >= limitKb)
        {
            lastError_ = "Memory ceiling reached (DDR3 guard)";
            APP_LOG_WARN("plugin", "%s: %llu KiB >= %llu KiB", lastError_.c_str(),
                         static_cast<unsigned long long>(rssKb), static_cast<unsigned long long>(limitKb));
            return false;
        }
    }
    return true;
}

bool PluginHost::sameProject()
{
    if (bus_.generation() == project_)
        return true;
    held_.clear(); // the project before's (never saved): it went with it
    return false;
}

PluginHost::~PluginHost()
{
    if (worker_.joinable())
        worker_.join();
}

std::filesystem::path PluginHost::bundleStore() const
{
    const auto b = bundle_ ? bundle_() : std::filesystem::path{};
    return b.empty() ? b : b / "plugins";
}

plugin::clap::StateStore PluginHost::store() const
{
    std::vector<std::string> below;
    if (const auto b = bundleStore(); ! b.empty())
        below.push_back(b.string()); // a state the session does not have yet (it adopts them at the next frame)
    return plugin::clap::StateStore(opt_.sessionFolder, std::move(below));
}

void PluginHost::adoptSession()
{
    std::set<std::string> named;
    model::forEachPluginState(bus_.project(), [&named](const std::string& id) { named.insert(id); });
    const plugin::clap::StateStore session(opt_.sessionFolder);
    std::error_code ec;
    for (const auto& id : session.ids()) // the project before's (its unsaved states went with it)
        if (! named.contains(id))
            std::filesystem::remove(session.pathOf(id), ec);
    const auto all = store();
    for (const auto& id : named)
    {
        if (std::filesystem::exists(session.pathOf(id), ec))
            continue;
        auto bytes = all.get(id);
        if (! bytes) // nowhere, or damaged: a slot naming it mounts with its defaults either way
        {
            APP_LOG_WARN("plugin", "state %s: %s", id.c_str(), bytes.error().message.c_str());
            continue;
        }
        if (auto put = session.put(bytes.value()); ! put)
            APP_LOG_WARN("plugin", "state %s into the session: %s", id.c_str(), put.error().message.c_str());
    }
}

services::store::Folder PluginHost::companions(const model::Project& project) const
{
    services::store::Folder out {"plugins", {}};
    const auto all = store();
    std::set<std::string> seen;
    model::forEachPluginState(project,
                              [&](const std::string& id)
                              {
                                  if (! seen.insert(id).second)
                                      return;
                                  const auto file = plugin::clap::StateStore::fileNameOf(id);
                                  if (file.empty())
                                      return;
                                  if (auto path = all.locate(id); ! path.empty())
                                      out.files.emplace_back(file, std::move(path));
                                  else
                                      APP_LOG_WARN("plugin", "state %s is nowhere: not saved (defaults)", id.c_str());
                              });
    return out;
}

void PluginHost::attach(Document& document)
{
    document.setBeforeSave([this](const std::filesystem::path& bundle) { return saveFor(bundle); });
    document.setCompanions([this](const model::Project& project) { return companions(project); });
}

void PluginHost::detach(Document& document)
{
    document.setBeforeSave({});
    document.setCompanions({});
}

void PluginHost::startScan()
{
    if (scanner_ != nullptr || worker_.joinable())
        return;
    std::string joined;
    for (std::size_t i = 0; i < opt_.searchPaths.size(); ++i)
    {
        if (i > 0)
            joined += ", ";
        joined += opt_.searchPaths[i];
    }
    APP_LOG_INFO("plugin", "scanning %zu CLAP folder(s): %s", opt_.searchPaths.size(),
                 joined.empty() ? "(none)" : joined.c_str());
    if (! opt_.background)
    {
        scanner_ = runScan(opt_.scan, opt_.searchPaths);
        ++scanGeneration_;
        return;
    }
    scanDone_ = false;
    worker_ = std::thread(
        [this, options = opt_.scan, dirs = opt_.searchPaths]
        {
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
    const auto store = this->store();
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
                    if (m.id == track.plugin.id) // TRACK TYPE changed: it keeps the plug-in, with its state of now
                        keepTrackState(s, t);
                    tracks_.unmount(s, t);
                    m = {};
                }
                continue;
            }
            const bool same =
                m.id == track.plugin.id && m.state == track.plugin.state && (! m.failed || m.scan == scanGeneration_);
            if (same && ! m.failed && m.preset != track.plugin.preset && ! track.plugin.state.empty())
            {
                tracks_.setPresetRef(s, t, track.plugin.preset); // the preset reference alone: the state is the sound
                m.preset = track.plugin.preset;
            }
            if (same && (m.failed || m.preset == track.plugin.preset)) // (else: no state, so its preset is the sound)
            {
                if (! m.failed && m.bypass != track.plugin.bypass) // BYPASS alone: the live plug-in stays
                {
                    tracks_.setBypass(s, t, track.plugin.bypass);
                    m.bypass = track.plugin.bypass;
                }
                continue;
            }
            if (scanner_ == nullptr)
                startScan(); // in the background: the slot waits for it
            if (scanner_ == nullptr)
                continue;
            if ((m.id.empty() || m.failed) && ! canMountPlugin())
            {
                m = {track.plugin.id, track.plugin.state, true, scanGeneration_, track.plugin.bypass,
                     track.plugin.preset};
                continue;
            }
            plugin::host::PluginRef ref;
            ref.pluginId = track.plugin.id;
            ref.stateFile = track.plugin.state;
            ref.presetRef = track.plugin.preset;
            ref.bypass = track.plugin.bypass;
            const auto* held = heldFor(track.plugin.state, store);
            auto r = tracks_.mount(s, t, ref, *scanner_, store, held);
            m = {track.plugin.id, track.plugin.state, ! r, scanGeneration_, track.plugin.bypass, track.plugin.preset};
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
    reconcileFx(store);
}

void PluginHost::reconcileFx(const plugin::clap::StateStore& store)
{
    const auto& project = bus_.project();
    for (int s = 0; s < base::kScenes; ++s)
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
        {
            if (! isCanonicalFxEntry(s, e))
                continue;
            const auto addr = domain::fromGlobalFxSlot(e);
            const auto& fx = domain::chainSlotOf(project, s, addr);
            const bool wanted = fx.type == model::EffectType::Plugin && ! fx.plugin.id.empty();
            auto& m = mountedFx_[static_cast<std::size_t>(s)][static_cast<std::size_t>(e)];
            if (! wanted)
            {
                if (! m.id.empty())
                {
                    if (m.id == fx.plugin.id) // the slot changed type: it keeps the plug-in, with its state of now
                        keepFxState(s, e);
                    fx_.unmount(s, e);
                    m = {};
                }
                continue;
            }
            const bool same =
                m.id == fx.plugin.id && m.state == fx.plugin.state && (! m.failed || m.scan == scanGeneration_);
            if (same && ! m.failed && m.preset != fx.plugin.preset && ! fx.plugin.state.empty())
            {
                fx_.setPresetRef(s, e, fx.plugin.preset); // the preset reference alone: the state is the sound
                m.preset = fx.plugin.preset;
            }
            if (same && (m.failed || m.preset == fx.plugin.preset)) // (else: no state, so its preset is the sound)
                continue;
            if (scanner_ == nullptr)
                startScan(); // in the background: the slot waits for it
            if (scanner_ == nullptr)
                continue;
            if ((m.id.empty() || m.failed) && ! canMountPlugin())
            {
                m = {fx.plugin.id, fx.plugin.state, true, scanGeneration_, false, fx.plugin.preset};
                continue;
            }
            plugin::host::PluginRef ref;
            ref.pluginId = fx.plugin.id;
            ref.pathHint = fx.plugin.path;
            ref.stateFile = fx.plugin.state;
            ref.presetRef = fx.plugin.preset;
            auto r = fx_.mount(s, e, ref, *scanner_, store, heldFor(fx.plugin.state, store));
            // An FX slot's BYPASS is the slot's own (the engine's), not the mount's.
            m = {fx.plugin.id, fx.plugin.state, ! r, scanGeneration_, false, fx.plugin.preset};
            if (! r)
            {
                fx_.unmount(s, e);
                lastError_ = r.error().message;
                APP_LOG_WARN("plugin", "scene %d FX slot %d: %s: %s", s + 1, e, fx.plugin.id.c_str(),
                             lastError_.c_str());
            }
        }
}

void PluginHost::keepFxState(int scene, int engineSlot)
{
    if (scene < 0 || scene >= base::kScenes || engineSlot < 0 || engineSlot >= engine::fxbank::kFxSlots)
        return;
    scene = canonicalFxScene(scene, engineSlot);
    if (! fx_.live(scene, engineSlot))
        return; // stored state is what the project already names
    // With the edits still queued (the slot may run it no more).
    auto st = fx_.state(scene, engineSlot);
    if (! st || st.value().empty())
        return;
    if (const auto id = keep(st.value()); ! id.empty()) // into the store, else held until the first save
    {
        mountedFx_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(engineSlot)].state = id;
        domain::recordChainFxPluginState(bus_, scene, domain::fromGlobalFxSlot(engineSlot), id);
    }
}

void PluginHost::keepActiveFxState(int scene, int engineSlot)
{
    if (scene < 0 || scene >= base::kScenes || engineSlot < 0 || engineSlot >= engine::fxbank::kFxSlots)
        return;
    scene = canonicalFxScene(scene, engineSlot);
    const auto addr = domain::fromGlobalFxSlot(engineSlot);
    const auto& m = mountedFx_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(engineSlot)];
    const auto& fx = domain::chainSlotOf(bus_.project(), scene, addr);
    if (! m.id.empty() && ! m.failed && fx.type == model::EffectType::Plugin && fx.plugin.id == m.id)
        keepFxState(scene, engineSlot);
}

void PluginHost::keepFxState(int scene, int slot, int track)
{
    if (scene < 0 || scene >= base::kScenes || slot < 0 || slot > 3)
        return;
    keepActiveFxState(scene, domain::fxEngineSlot(slot, track));
}

void PluginHost::keepChainFxState(int scene, const domain::ChainAddress& addr)
{
    if (scene < 0 || scene >= base::kScenes || ! domain::isValidChainAddress(addr))
        return;
    keepActiveFxState(scene, domain::toGlobalFxSlot(addr));
}

void PluginHost::keepTrackState(int scene, int track)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks || ! tracks_.live(scene, track))
        return; // stored state is what the project already names
    auto& m = mounted_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
    const auto& plugin =
        bus_.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    if (m.id.empty() || m.failed || plugin.id != m.id)
        return;
    auto st = tracks_.state(scene, track); // with the edits still queued
    if (! st || st.value().empty())
        return;
    if (const auto id = keep(st.value()); ! id.empty()) // into the store, else held until the first save
    {
        m.state = id;
        domain::plugins::recordPluginState(bus_, scene, track, id);
    }
}

void PluginHost::snapshotTrackStates(int scene, int track)
{
    if (! sameProject() || scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return;
    keepTrackState(scene, track);
    for (int u = 0; u < base::kTrackChainMax; ++u)
        keepActiveFxState(scene, engine::fxbank::insertSlot(track, u));
}

void PluginHost::snapshotSceneStates(int scene)
{
    if (! sameProject() || scene < 0 || scene >= base::kScenes)
        return;
    for (int t = 0; t < base::kTracks; ++t)
        keepTrackState(scene, t);
    for (int e = 0; e < engine::fxbank::kRackSlotBase; ++e)
        keepActiveFxState(scene, e);
    for (int u = 0; u < engine::fxbank::kRackUnits; ++u)
        keepActiveFxState(scene, engine::fxbank::rackSlot(scene, u));
    for (int e = engine::fxbank::kSendASlotBase; e < engine::fxbank::kFxSlots; ++e)
        keepActiveFxState(0, e);
}

void PluginHost::snapshotChainStates(int scene, domain::ChainTarget target, int busIndex)
{
    if (! sameProject() || scene < 0 || scene >= base::kScenes)
        return;
    const int cap = domain::chainCapacity(target);
    for (int u = 0; u < cap; ++u)
    {
        const domain::ChainAddress addr {target, static_cast<std::uint8_t>(busIndex), static_cast<std::uint8_t>(u)};
        const int e = domain::toGlobalFxSlot(addr);
        if (e >= 0)
            keepActiveFxState(scene, e);
    }
}

const std::vector<std::byte>* PluginHost::heldFor(const std::string& stateId, const plugin::clap::StateStore& store)
{
    const auto h = held_.find(stateId);
    if (h == held_.end())
        return nullptr;
    if (store.put(h->second))
    {
        held_.erase(h); // the store takes it now
        return nullptr;
    }
    return &h->second;
}

void PluginHost::recordFxStates()
{
    for (int s = 0; s < base::kScenes; ++s)
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
        {
            if (! isCanonicalFxEntry(s, e))
                continue;
            auto& m = mountedFx_[static_cast<std::size_t>(s)][static_cast<std::size_t>(e)];
            if (m.id.empty() || m.failed)
                continue;
            const auto ref = fx_.ref(s, e);
            if (! ref || ref->stateFile.empty() || ref->stateFile == m.state)
                continue;
            const auto addr = domain::fromGlobalFxSlot(e);
            // The project changed since the last frame (a save right after CREATE NEW / OPEN): not this slot's now.
            const auto& fx = domain::chainSlotOf(bus_.project(), s, addr);
            if (fx.type != model::EffectType::Plugin || fx.plugin.id != m.id)
                continue;
            m.state = ref->stateFile; // before the project changes: not a reason to mount again
            domain::recordChainFxPluginState(bus_, s, addr, ref->stateFile);
        }
}

int PluginHost::save(bool settle)
{
    const auto written = saveInto(settle);
    return written ? written.value() : 0; // (logged; the next autosave tries again)
}

base::Result<int> PluginHost::saveInto(bool settle)
{
    if (! sameProject())
        return 0; // OPEN / CREATE NEW since the last frame: the slots hold the project before's states, not this one's
    const auto store = this->store();
    std::optional<base::Error> failed;              // the first state that could not be written
    for (auto h = held_.begin(); h != held_.end();) // the states the store could not take when they were named
    {
        auto put = store.put(h->second);
        if (! put && ! failed)
            failed = put.error();
        h = put ? held_.erase(h) : std::next(h);
    }
    auto written = tracks_.saveDirty(store, settle);
    if (! written)
    {
        lastError_ = written.error().message;
        APP_LOG_WARN("plugin", "saving states: %s", lastError_.c_str());
        failed = failed ? failed : written.error();
    }
    auto writtenFx = fx_.saveDirty(store, settle);
    if (! writtenFx)
    {
        lastError_ = writtenFx.error().message;
        APP_LOG_WARN("plugin", "saving FX states: %s", lastError_.c_str());
        failed = failed ? failed : writtenFx.error();
    }
    recordFxStates();
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            if (m.id.empty() || m.failed)
                continue;
            const auto ref = tracks_.ref(s, t);
            if (! ref || ref->stateFile.empty() || ref->stateFile == m.state)
                continue;
            const auto& track = bus_.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
            // The project changed since the last frame (a save right after CREATE NEW / OPEN): not this slot's now.
            if (track.type != model::TrackType::Plugin || track.plugin.id != m.id)
                continue;
            m.state = ref->stateFile; // before the project changes: not a reason to mount again
            domain::plugins::recordPluginState(bus_, s, t, ref->stateFile);
        }
    if (failed) // (the ones written are recorded)
        return *failed;
    return (written ? written.value() : 0) + (writtenFx ? writtenFx.value() : 0);
}

base::Result<void> PluginHost::saveFor(const std::filesystem::path& bundle)
{
    (void) bundle; // the save takes the states the project names from the session (companions())
    if (auto written = saveInto(true); ! written)
        return written.error();
    return {};
}

// ---- PRESETS ----
class PluginHost::TrackSlot final : public PresetSlot
{
public:
    TrackSlot(PluginHost& host, int scene, int track) : host_(host), scene_(scene), track_(track) {}
    plugin::clap::Instance* instance() override
    {
        auto& t = host_.tracks_;
        auto* node = t.live(scene_, track_) ? t.node(scene_, track_) : nullptr;
        return node != nullptr ? &node->instance() : nullptr;
    }
    std::string presetRef() const override
    {
        return host_.bus_.project()
            .scenes[static_cast<std::size_t>(scene_)]
            .tracks[static_cast<std::size_t>(track_)]
            .plugin.preset;
    }
    const model::PluginInstrument& model() const
    {
        return host_.bus_.project()
            .scenes[static_cast<std::size_t>(scene_)]
            .tracks[static_cast<std::size_t>(track_)]
            .plugin;
    }
    model::PresetMark mark() const override { return model().mark; }
    std::string stateId() const override { return model().state; }
    std::string pluginName() const override { return model().name; }
    base::Result<void> commit(std::vector<std::byte> before, std::unique_ptr<plugin::clap::Instance> fresh,
                              std::vector<std::byte> after, std::string ref, std::string_view label,
                              model::PresetMark mark) override
    {
        return host_.commitPreset(scene_, track_, std::move(before), std::move(fresh), std::move(after), std::move(ref),
                                  label, std::move(mark));
    }
    base::Result<void> saved(std::vector<std::byte> state, model::PresetMark mark, std::string_view label) override
    {
        mark.snapshot = host_.keep(state);
        if (! mark.snapshot.empty())
        {
            domain::plugins::recordPluginState(host_.bus_, scene_, track_, mark.snapshot);
            auto& m = host_.mounted_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(track_)];
            m.state = mark.snapshot; // the slot holds it: the record does not mount it again
        }
        if (domain::plugins::setTrackPresetMarkResult(host_.bus_, scene_, track_, mark, label) ==
            domain::plugins::PresetResult::EmptyPlugin)
            return base::Result<void>::failure("No plug-in on track");
        return {};
    }
    void rename(model::PresetMark mark, std::string_view label) override
    {
        if (domain::plugins::setTrackPresetMarkResult(host_.bus_, scene_, track_, mark, label) ==
            domain::plugins::PresetResult::EmptyPlugin)
            APP_LOG_WARN("plugin", "preset mark rename skipped: no plug-in on scene %d track %d", scene_, track_);
    }

private:
    PluginHost& host_;
    int scene_, track_;
};

// An FX slot's plug-in (scene, engine slot e; addressed via ChainAddress).
class PluginHost::FxSlot final : public PresetSlot
{
public:
    FxSlot(PluginHost& host, int scene, int engineSlot)
        : host_(host), scene_(scene), e_(engineSlot), addr_(domain::fromGlobalFxSlot(engineSlot))
    {
    }
    plugin::clap::Instance* instance() override
    {
        auto& fx = host_.fx_;
        auto* node = fx.live(scene_, e_) ? fx.node(scene_, e_) : nullptr;
        return node != nullptr ? &node->instance() : nullptr;
    }
    std::string presetRef() const override
    {
        return domain::chainSlotOf(host_.bus_.project(), scene_, addr_).plugin.preset;
    }
    const model::PluginFx& model() const
    {
        return domain::chainSlotOf(host_.bus_.project(), scene_, addr_).plugin;
    }
    model::PresetMark mark() const override { return model().mark; }
    std::string stateId() const override { return model().state; }
    std::string pluginName() const override { return model().name; }
    std::string chip() const override
    {
        return addr_.target == domain::ChainTarget::Send
                   ? "SEND"
                   : (addr_.target == domain::ChainTarget::Master ? "MST" : std::string());
    }
    base::Result<void> commit(std::vector<std::byte> before, std::unique_ptr<plugin::clap::Instance> fresh,
                              std::vector<std::byte> after, std::string ref, std::string_view label,
                              model::PresetMark mark) override
    {
        return host_.commitFxPreset(scene_, e_, std::move(before), std::move(fresh), std::move(after), std::move(ref),
                                    label, std::move(mark));
    }
    base::Result<void> saved(std::vector<std::byte> state, model::PresetMark mark, std::string_view label) override
    {
        mark.snapshot = host_.keep(state);
        if (! mark.snapshot.empty())
        {
            domain::recordChainFxPluginState(host_.bus_, scene_, addr_, mark.snapshot);
            auto& m = host_.mountedFx_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(e_)];
            m.state = mark.snapshot;
        }
        domain::setChainFxPluginMark(host_.bus_, scene_, addr_, mark, label);
        return {};
    }
    void rename(model::PresetMark mark, std::string_view label) override
    {
        domain::setChainFxPluginMark(host_.bus_, scene_, addr_, mark, label);
    }

private:
    PluginHost& host_;
    int scene_, e_;
    domain::ChainAddress addr_;
};

std::unique_ptr<PresetSlot> PluginHost::presetFxSlot(int scene, int slot, int track)
{
    if (scene < 0 || scene >= base::kScenes)
        return nullptr;
    const int e = domain::fxEngineSlot(slot, track);
    const int sc = canonicalFxScene(scene, e);
    if (! fx_.live(sc, e))
        return nullptr;
    return std::make_unique<FxSlot>(*this, sc, e);
}

std::unique_ptr<PresetSlot> PluginHost::presetChainFxSlot(int scene, const domain::ChainAddress& addr)
{
    if (scene < 0 || scene >= base::kScenes || ! domain::isValidChainAddress(addr))
        return nullptr;
    const int e = domain::toGlobalFxSlot(addr);
    const int sc = canonicalFxScene(scene, e);
    if (! fx_.live(sc, e))
        return nullptr;
    return std::make_unique<FxSlot>(*this, sc, e);
}

base::Result<void> PluginHost::commitFxPreset(int scene, int engineSlot, std::vector<std::byte> before,
                                              std::unique_ptr<plugin::clap::Instance> fresh,
                                              std::vector<std::byte> after, std::string ref, std::string_view label,
                                              model::PresetMark mark)
{
    using R = base::Result<void>;
    auto& m = mountedFx_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(engineSlot)];
    const auto addr = domain::fromGlobalFxSlot(engineSlot);
    const auto& fx = domain::chainSlotOf(bus_.project(), scene, addr);
    if (m.id.empty() || m.failed || fx.type != model::EffectType::Plugin || fx.plugin.id != m.id ||
        ! fx_.live(scene, engineSlot) || fresh == nullptr || fresh->info().id != m.id)
        return R::failure("The plug-in changed");
    const std::string beforeId = keep(before), afterId = keep(after);
    // The state from before, recorded first (no undo step): the preset's undo step brings it back.
    if (! beforeId.empty())
        domain::recordChainFxPluginState(bus_, scene, addr, beforeId);
    const std::string stored = ! afterId.empty() && held_.count(afterId) == 0 ? afterId : std::string{};
    if (auto r = fx_.replace(scene, engineSlot, std::move(fresh), std::move(after), stored, ref); ! r)
        return r;
    m.state = afterId; // the slot holds it now: the change below does not mount it again
    m.preset = ref;
    mark.snapshot = afterId;
    domain::setChainFxPluginState(bus_, scene, addr, afterId, ref, label, &mark);
    return {};
}

std::unique_ptr<PresetSlot> PluginHost::presetSlot(int scene, int track)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks || ! tracks_.live(scene, track))
        return nullptr;
    return std::make_unique<TrackSlot>(*this, scene, track);
}

std::string PluginHost::keep(const std::vector<std::byte>& state)
{
    if (state.empty())
        return {};
    const std::string id = base::Sha256::contentId(state);
    auto put = store().put(state);
    if (put)
        return id;
    APP_LOG_WARN("plugin", "preset state: %s (kept in memory)", put.error().message.c_str());
    held_.emplace(id, state);
    return id;
}

base::Result<void> PluginHost::commitPreset(int scene, int track, std::vector<std::byte> before,
                                            std::unique_ptr<plugin::clap::Instance> fresh, std::vector<std::byte> after,
                                            std::string ref, std::string_view label, model::PresetMark mark)
{
    using R = base::Result<void>;
    auto& m = mounted_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
    const auto& plugin =
        bus_.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    if (m.id.empty() || m.failed || plugin.id != m.id || ! tracks_.live(scene, track) || fresh == nullptr ||
        fresh->info().id != m.id)
        return R::failure("The plug-in changed");
    const std::string beforeId = keep(before), afterId = keep(after);
    // The state from before, recorded first (no undo step): the preset's undo step brings it back.
    if (! beforeId.empty())
        domain::plugins::recordPluginState(bus_, scene, track, beforeId);
    const std::string stored = ! afterId.empty() && held_.count(afterId) == 0 ? afterId : std::string{};
    if (auto r = tracks_.replace(scene, track, std::move(fresh), std::move(after), stored, ref); ! r)
        return r;
    m.state = afterId; // the slot holds it now: the change below does not mount it again
    m.preset = ref;
    mark.snapshot = afterId;
    if (domain::plugins::setTrackPresetResult(bus_, scene, track, afterId, ref, label, &mark) ==
        domain::plugins::PresetResult::EmptyPlugin)
        return R::failure("No plug-in on track");
    return {};
}

domain::render::Plugins PluginHost::forRender(model::Project& copy)
{
    auto bytes = std::make_shared<std::map<std::string, std::vector<std::byte>>>();
    struct Running
    {
        std::string id, hint, path; // a mounted slot: plug-in id, the project's path hint, the binary it runs
    };
    std::vector<Running> running;
    // The slot's state now into the copy (by its content id), its bytes into memory; a slot on its defaults, or whose
    // plug-in could not save, keeps the project's id.
    const auto take = [&](std::string& stateId, base::Result<std::vector<std::byte>> now)
    {
        if (! now || now.value().empty())
            return;
        stateId = base::Sha256::contentId(now.value());
        bytes->insert_or_assign(stateId, std::move(now.value()));
    };
    // Only a slot mounted from what the project names (a project changed since the last frame keeps its own, and one
    // replaced since then has none mounted yet).
    const bool same = sameProject();
    const auto current = [same](const Mounted& m, const std::string& id, const std::string& state)
    { return same && ! m.failed && ! id.empty() && m.id == id && m.state == state; };
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& track = copy.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
            const auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            if (track.type != model::TrackType::Plugin || ! current(m, track.plugin.id, track.plugin.state))
                continue;
            take(track.plugin.state, tracks_.stateNow(s, t));
            if (const auto ref = tracks_.ref(s, t))
                running.push_back({ref->pluginId, {}, ref->pathHint});
        }
    for (int s = 0; s < base::kScenes; ++s)
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
        {
            if (! isCanonicalFxEntry(s, e))
                continue;
            const auto addr = domain::fromGlobalFxSlot(e);
            auto& fx = domain::mutableChainSlotOf(copy, s, addr); // the caller's copy
            const auto& m = mountedFx_[static_cast<std::size_t>(s)][static_cast<std::size_t>(e)];
            if (fx.type != model::EffectType::Plugin || ! current(m, fx.plugin.id, fx.plugin.state))
                continue;
            take(fx.plugin.state, fx_.stateNow(s, e));
            if (const auto ref = fx_.ref(s, e))
                running.push_back({ref->pluginId, fx.plugin.path, ref->pathHint});
        }

    // The states held in memory (a project without a bundle yet, a store that could not take them): a slot naming one
    // that is not mounted from it yet (an undo since the last frame) renders it too, as live it would.
    if (same)
        for (const auto& [id, held] : held_)
            bytes->emplace(id, held);

    domain::render::Plugins out;
    out.registry = &registry_;
    out.binary = [running = std::move(running),
                  scanner = scanner_.get()](const plugin::host::PluginRef& ref) -> base::Result<std::string>
    {
        // What the live slot runs (a newer scan does not mount it again), the same hint first.
        const Running* any = nullptr;
        for (const auto& r : running)
            if (r.id == ref.pluginId)
            {
                if (r.hint == ref.pathHint)
                    return r.path;
                any = any != nullptr ? any : &r;
            }
        if (scanner != nullptr)
            return plugin::host::resolveBinary(ref, *scanner);
        if (any != nullptr)
            return any->path;
        return base::Result<std::string>::failure("The plug-ins are not scanned yet", ref.pluginId);
    };
    out.state = [bytes, store = store()](const std::string& id) -> base::Result<std::vector<std::byte>>
    {
        if (const auto it = bytes->find(id); it != bytes->end())
            return it->second;
        return store.get(id);
    };
    return out;
}

void PluginHost::frame(std::uint32_t nowMs, int currentScene, int queuedScene)
{
    if (! sameProject())
    {
        // OPEN / CREATE NEW: every slot comes down without its state (the project before's, edits it had included),
        // even one that names the same plug-in and state; reconcile() mounts the new project's afresh.
        for (int s = 0; s < base::kScenes; ++s)
        {
            for (int t = 0; t < base::kTracks; ++t)
                if (auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]; ! m.id.empty())
                {
                    tracks_.unmount(s, t);
                    m = {};
                }
            for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
                if (auto& m = mountedFx_[static_cast<std::size_t>(s)][static_cast<std::size_t>(e)]; ! m.id.empty())
                {
                    fx_.unmount(s, e);
                    m = {};
                }
        }
        project_ = bus_.generation();
        adopted_ = false;
    }
    if (! adopted_) // the first frame, and after OPEN / CREATE NEW
    {
        adoptSession();
        adopted_ = true;
    }
    adoptScan();
    tracks_.setScenes(currentScene, queuedScene);
    fx_.setScenes(currentScene, queuedScene);
    reconcile();
    fx_.idle(nowMs);
    tracks_.idle(nowMs); // and the bridge's collect
    if (nowMs - savedMs_ >= opt_.autosaveMs)
    {
        savedMs_ = nowMs;
        save();
    }
}
} // namespace app
