#include "plugin/host/PluginFxSlots.h"

#include "plugin/clap/Presets.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/scan/Scanner.h"

#include "base/Log.h"
#include "engine/bridge/EngineBridge.h"

namespace plugin::host
{
namespace
{
constexpr const char* kTag = "clap-fx";
constexpr std::uint16_t kBusyTries = 300; // frames (5 s at 60 fps)
}

PluginFxSlots::PluginFxSlots(clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                             clap::HostInfo info)
    : registry_(registry), bridge_(bridge), sampleRate_(sampleRate), info_(std::move(info)),
      slots_(static_cast<std::size_t>(base::kScenes * kSlots))
{
}

PluginFxSlots::~PluginFxSlots()
{
    for (auto& s : slots_)
    {
        s.controls.reset();
        s.screen.reset();
        if (s.node != nullptr)
        {
            s.node->release(); // the engine's reference, if any, goes with the bridge
            s.node = nullptr;
        }
    }
}

bool PluginFxSlots::valid(int scene, int slot) noexcept
{
    return scene >= 0 && scene < base::kScenes && slot >= 0 && slot < kSlots;
}

void PluginFxSlots::reset(Slot& s)
{
    const std::uint64_t g = s.generation;
    s = Slot{};
    s.generation = g;
}

bool PluginFxSlots::mounted(int scene, int slot) const noexcept
{
    return valid(scene, slot) && at(scene, slot).phase != Phase::Empty && ! at(scene, slot).unmountWhenDown;
}

bool PluginFxSlots::failed(int scene, int slot) const noexcept
{
    return valid(scene, slot) && at(scene, slot).failed;
}

bool PluginFxSlots::live(int scene, int slot) const noexcept
{
    return valid(scene, slot) && at(scene, slot).phase == Phase::Live;
}

bool PluginFxSlots::busy() const noexcept
{
    for (const auto& s : slots_)
        if (s.phase == Phase::Down)
            return true;
    return false;
}

adapters::PluginEffect* PluginFxSlots::node(int scene, int slot) noexcept
{
    return valid(scene, slot) ? at(scene, slot).node : nullptr;
}

clap::RemoteControls* PluginFxSlots::controls(int scene, int slot) noexcept
{
    return live(scene, slot) ? at(scene, slot).controls.get() : nullptr;
}

clap::PluginScreen* PluginFxSlots::screen(int scene, int slot) noexcept
{
    return live(scene, slot) ? at(scene, slot).screen.get() : nullptr;
}

std::uint64_t PluginFxSlots::generation(int scene, int slot) const noexcept
{
    return valid(scene, slot) ? at(scene, slot).generation : 0;
}

base::Result<void> PluginFxSlots::mount(int scene, int slot, const std::string& path, const std::string& pluginId,
                                        std::span<const std::byte> state)
{
    return place(scene, slot, path, pluginId, state, {});
}

base::Result<void> PluginFxSlots::place(int scene, int slot, const std::string& path, const std::string& pluginId,
                                        std::span<const std::byte> state, const std::string& presetRef)
{
    if (! valid(scene, slot))
        return base::Result<void>::failure("No such FX slot", std::to_string(scene) + "/" + std::to_string(slot));
    // Check the plug-in can be created as an effect before the slot changes (the binary stays loaded in the registry).
    auto probe = clap::Instance::create(registry_, path, pluginId, clap::Role::Effect, info_);
    if (! probe)
        return probe.error();
    probe.value().reset();
    unmount(scene, slot);
    Slot& s = at(scene, slot);
    if (s.phase == Phase::Down)
        s.unmountWhenDown = false; // the previous plug-in is still being uninstalled: the new one follows it
    s.path = path;
    s.pluginId = pluginId;
    s.state.assign(state.begin(), state.end());
    s.stateFile.clear();
    s.presetRef = presetRef; // before the bring-up: a plug-in without a state loads it
    s.waiting.reset();
    s.stateUnsaved = ! s.state.empty();
    if (s.phase == Phase::Empty)
        s.phase = Phase::Stored;
    if (s.phase == Phase::Stored && wanted(scene))
        bringUp(scene, slot);
    return {};
}

base::Result<void> PluginFxSlots::mount(int scene, int slot, const PluginRef& ref, const scan::Scanner& scanner,
                                        const clap::StateStore& store, const std::vector<std::byte>* held)
{
    auto path = resolveBinary(ref, scanner);
    if (! path)
        return path.error();
    std::vector<std::byte> state;
    std::string stateError;
    bool stored = true;
    if (! ref.stateFile.empty())
    {
        if (auto st = store.get(ref.stateFile); st)
            state = std::move(st.value());
        else if (held != nullptr)
        {
            state = *held; // not in a store yet: the next save puts it there (stateUnsaved)
            stored = false;
        }
        else
            stateError = st.error().message;
    }
    if (auto r = place(scene, slot, path.value(), ref.pluginId, state, ref.presetRef); ! r)
        return r;
    Slot& s = at(scene, slot);
    if (! stored)
        return {};
    if (stateError.empty())
    {
        s.stateFile = ref.stateFile;
        s.stateUnsaved = false; // what the store holds
    }
    else
    {
        lastError_ = stateError;
        APP_LOG_WARN(kTag, "%d/%d %s: %s (%s): defaults", scene, slot, ref.pluginId.c_str(), stateError.c_str(),
                     ref.stateFile.c_str());
    }
    return {};
}

base::Result<void> PluginFxSlots::replace(int scene, int slot, std::unique_ptr<clap::Instance> fresh,
                                          std::vector<std::byte> state, const std::string& stateFile,
                                          const std::string& presetRef)
{
    using R = base::Result<void>;
    if (! mounted(scene, slot) || fresh == nullptr)
        return R::failure("No plug-in in this FX slot");
    if (fresh->info().id != at(scene, slot).pluginId || fresh->active() || fresh->role() != clap::Role::Effect)
        return R::failure("The plug-in changed", fresh->info().id);
    const std::string path = at(scene, slot).path, pluginId = at(scene, slot).pluginId;
    unmount(scene, slot); // the live one comes down (its own state goes with it: this one replaces it)
    Slot& s = at(scene, slot);
    if (s.phase == Phase::Down)
        s.unmountWhenDown = false; // the uninstall waits for the bridge: the new instance follows it
    s.path = path;
    s.pluginId = pluginId;
    s.state = std::move(state);
    s.stateFile = stateFile;
    s.presetRef = presetRef;
    s.stateUnsaved = stateFile.empty() && ! s.state.empty();
    s.waiting = wanted(scene) ? std::move(fresh) : nullptr;
    if (s.phase == Phase::Empty)
        s.phase = Phase::Stored;
    if (s.phase == Phase::Stored && wanted(scene))
        bringUp(scene, slot);
    return {};
}

void PluginFxSlots::setPresetRef(int scene, int slot, const std::string& presetRef)
{
    if (mounted(scene, slot))
        at(scene, slot).presetRef = presetRef;
}

std::optional<PluginRef> PluginFxSlots::ref(int scene, int slot) const
{
    if (! mounted(scene, slot))
        return std::nullopt;
    const Slot& s = at(scene, slot);
    PluginRef r;
    r.pluginId = s.pluginId;
    r.pathHint = s.path;
    r.presetRef = s.presetRef;
    r.stateFile = s.stateFile;
    return r;
}

base::Result<int> PluginFxSlots::saveDirty(const clap::StateStore& store, bool settle)
{
    int written = 0;
    for (int sc = 0; sc < base::kScenes; ++sc)
        for (int sl = 0; sl < kSlots; ++sl)
        {
            if (! mounted(sc, sl))
                continue;
            Slot& s = at(sc, sl);
            if (s.node != nullptr && s.phase == Phase::Live && s.node->instance().stateDirty())
            {
                // (Both clear the dirty flag unless host edits stayed undelivered: written again next time.)
                auto& inst = s.node->instance();
                if (auto st = settle ? inst.saveSettledState() : inst.saveState(); st)
                {
                    s.state = std::move(st.value());
                    s.stateUnsaved = true;
                }
            }
            if (! s.stateUnsaved || s.state.empty())
                continue;
            auto id = store.put(s.state);
            if (! id)
                return id.error();
            s.stateFile = id.value();
            s.stateUnsaved = false;
            ++written;
        }
    return written;
}

void PluginFxSlots::unmount(int scene, int slot)
{
    if (! valid(scene, slot))
        return;
    Slot& s = at(scene, slot);
    switch (s.phase)
    {
    case Phase::Empty:
        return;
    case Phase::Stored:
        reset(s);
        return;
    case Phase::Live:
        s.unmountWhenDown = true;
        beginDown(scene, slot);
        return;
    case Phase::Down:
        s.unmountWhenDown = true;
        return;
    }
}

void PluginFxSlots::setScenes(int current, int queued)
{
    current_ = current;
    queued_ = queued;
    for (int sc = 0; sc < base::kScenes; ++sc)
        for (int sl = 0; sl < kSlots; ++sl)
        {
            Slot& s = at(sc, sl);
            if (! wanted(sc) && s.failed)
            {
                s.failed = false; // tried again (once) when its scene comes back
                s.busyTries = 0;
            }
            if (wanted(sc) && s.phase == Phase::Stored && ! s.failed)
                bringUp(sc, sl);
            else if (! wanted(sc) && s.phase == Phase::Live)
                beginDown(sc, sl);
        }
}

void PluginFxSlots::bringUp(int scene, int slot)
{
    Slot& s = at(scene, slot);
    const bool adopted = s.waiting != nullptr; // replace(): an inited instance that holds s.state already
    auto made = adopted ? base::Result<std::unique_ptr<clap::Instance>>(std::move(s.waiting))
                        : clap::Instance::create(registry_, s.path, s.pluginId, clap::Role::Effect, info_);
    if (! made)
    {
        lastError_ = made.error().message;
        s.failed = true; // logged once, not every frame
        APP_LOG_WARN(kTag, "%d/%d %s: %s", scene, slot, s.pluginId.c_str(), made.error().detail.c_str());
        return;
    }
    auto& inst = *made.value();
    std::uint32_t kind = 0;
    std::string location, key;
    if (! adopted && ! s.state.empty())
    {
        if (auto r = inst.loadState(s.state); ! r)
            APP_LOG_WARN(kTag, "%d/%d %s: state not restored: %s", scene, slot, s.pluginId.c_str(),
                         r.error().message.c_str());
    }
    else if (! adopted && ! s.presetRef.empty() && clap::parsePresetRef(s.presetRef, kind, location, key))
    {
        // No state to restore (a plug-in that cannot save one): the preset it came from.
        if (auto r = inst.loadPreset(kind, location, key); ! r)
            APP_LOG_WARN(kTag, "%d/%d %s: preset %s not loaded: %s", scene, slot, s.pluginId.c_str(),
                         s.presetRef.c_str(), r.error().message.c_str());
    }
    if (auto r = inst.activate(sampleRate_); ! r)
    {
        // Not retried every frame (a plug-in that refuses to start would be created and dropped for ever).
        lastError_ = r.error().message;
        s.failed = true;
        APP_LOG_WARN(kTag, "%d/%d %s: not started: %s", scene, slot, s.pluginId.c_str(), lastError_.c_str());
        return;
    }
    inst.clearDirty();
    auto* node = new adapters::PluginEffect(std::move(made.value()));
    if (! node->installInto(bridge_, scene, slot))
    {
        // The engine takes it on a later frame; one that never does (its queue stays full) gives up after a while.
        lastError_ = "The engine is busy";
        node->release();
        if (++s.busyTries >= kBusyTries)
        {
            s.failed = true;
            APP_LOG_WARN(kTag, "%d/%d %s: not started: the engine took no new plug-in for %d frames", scene, slot,
                         s.pluginId.c_str(), static_cast<int>(kBusyTries));
        }
        return;
    }
    s.busyTries = 0;
    s.node = node;
    s.controls = std::make_unique<clap::RemoteControls>(node->instance());
    s.screen = std::make_unique<clap::PluginScreen>(node->instance());
    s.phase = Phase::Live;
    ++s.generation;
}

void PluginFxSlots::beginDown(int scene, int slot)
{
    Slot& s = at(scene, slot);
    if (s.node == nullptr)
        return;
    // The state now, while the instance is whole, with the edits still queued for it (the engine may have stopped
    // running it: they would never be delivered). An unmount drops the slot: no state kept.
    if (! s.unmountWhenDown && (s.node->instance().stateDirty() || s.state.empty()))
        if (auto st = s.node->instance().saveSettledState(); st)
        {
            s.state = std::move(st.value());
            s.stateUnsaved = true;
        }
    s.controls.reset(); // the GUI's handles go first (the screen closes on the main thread)
    s.screen.reset();
    ++s.generation;
    s.phase = Phase::Down;
    stepDown(scene, slot);
}

bool PluginFxSlots::stepDown(int scene, int slot)
{
    Slot& s = at(scene, slot);
    // The engine stops it on the audio thread as it lets go of it (it was dropped at the scene switch if it is not the
    // current scene's); the bridge releases the engine's reference once retired.
    if (! bridge_.installRaw(engine::bridge::InstallKind::FxPlugin, scene, slot, nullptr, nullptr))
        return false; // queue full: try again next frame
    s.node->release();
    s.node = nullptr;
    s.phase = Phase::Stored;
    if (s.unmountWhenDown)
        reset(s);
    else if (wanted(scene))
        bringUp(scene, slot); // wanted again meanwhile (or replace()'s instance waited for this one)
    else
        s.waiting.reset(); // its scene left the window: the state is kept, the instance not
    return true;
}

void PluginFxSlots::idle(std::uint32_t nowMs)
{
    for (int sc = 0; sc < base::kScenes; ++sc)
        for (int sl = 0; sl < kSlots; ++sl)
        {
            Slot& s = at(sc, sl);
            if (s.phase == Phase::Down)
                stepDown(sc, sl);
            if (s.node == nullptr)
                continue;
            s.node->instance().idle(nowMs);
            s.node->refresh(); // a restart may have changed the plug-in's latency
            if (s.controls)
                s.controls->idle(nowMs);
        }
}

base::Result<std::vector<std::byte>> PluginFxSlots::stateNow(int scene, int slot)
{
    if (! mounted(scene, slot))
        return base::Result<std::vector<std::byte>>::failure("No plug-in in this FX slot");
    Slot& s = at(scene, slot);
    if (s.node != nullptr && s.phase == Phase::Live && s.node->instance().stateDirty())
        if (auto st = s.node->instance().saveSettledState(); st)
        {
            s.state = std::move(st.value());
            s.stateUnsaved = true;
        }
    return s.state;
}

base::Result<std::vector<std::byte>> PluginFxSlots::state(int scene, int slot)
{
    if (! mounted(scene, slot))
        return base::Result<std::vector<std::byte>>::failure("No plug-in in this FX slot");
    Slot& s = at(scene, slot);
    if (s.node != nullptr && s.phase == Phase::Live)
    {
        auto st = s.node->instance().saveSettledState();
        if (st)
            s.state = st.value();
        return st;
    }
    return s.state;
}
} // namespace plugin::host
