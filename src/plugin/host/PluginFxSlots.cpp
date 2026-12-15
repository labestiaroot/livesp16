#include "plugin/host/PluginFxSlots.h"

#include "plugin/clap/Presets.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/scan/Scanner.h"

#include "base/Log.h"
#include "base/os/Fpu.h"
#include "engine/bridge/EngineBridge.h"

namespace plugin::host
{
namespace
{
constexpr const char* kTag = "clap-fx";
constexpr std::uint16_t kBusyTries = 300; // frames (5 s at 60 fps)
constexpr std::uint16_t kAllScenesMask = static_cast<std::uint16_t>((1u << base::kScenes) - 1u);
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

int PluginFxSlots::resolveScene(int scene, int slot) const noexcept
{
    if (! globalSlotsShared_)
        return scene;
    if (slot >= engine::fxbank::kSendASlotBase)
        return 0;
    if (slot >= engine::fxbank::kRackSlotBase)
        return (slot - engine::fxbank::kRackSlotBase) / engine::fxbank::kRackUnits;
    return scene;
}

bool PluginFxSlots::isSharedGlobalSlot(int scene, int slot) const noexcept
{
    return globalSlotsShared_ && scene == 0 && slot >= engine::fxbank::kSendASlotBase && slot < kSlots;
}

void PluginFxSlots::reset(Slot& s)
{
    const std::uint64_t g = s.generation;
    s = Slot{};
    s.generation = g;
}

bool PluginFxSlots::mounted(int scene, int slot) const noexcept
{
    if (! valid(scene, slot))
        return false;
    const int sc = resolveScene(scene, slot);
    return at(sc, slot).phase != Phase::Empty && ! at(sc, slot).unmountWhenDown;
}

bool PluginFxSlots::failed(int scene, int slot) const noexcept
{
    return valid(scene, slot) && at(resolveScene(scene, slot), slot).failed;
}

bool PluginFxSlots::live(int scene, int slot) const noexcept
{
    return valid(scene, slot) && at(resolveScene(scene, slot), slot).phase == Phase::Live;
}

bool PluginFxSlots::busy() const noexcept
{
    for (const auto& s : slots_)
        if (s.phase == Phase::Down)
            return true;
    return false;
}

int PluginFxSlots::liveCount() const noexcept
{
    int count = 0;
    for (const auto& s : slots_)
        if (s.phase == Phase::Live || s.phase == Phase::Down)
            ++count;
    return count;
}

adapters::PluginEffect* PluginFxSlots::node(int scene, int slot) noexcept
{
    return valid(scene, slot) ? at(resolveScene(scene, slot), slot).node : nullptr;
}

clap::RemoteControls* PluginFxSlots::controls(int scene, int slot) noexcept
{
    return live(scene, slot) ? at(resolveScene(scene, slot), slot).controls.get() : nullptr;
}

clap::PluginScreen* PluginFxSlots::screen(int scene, int slot) noexcept
{
    return live(scene, slot) ? at(resolveScene(scene, slot), slot).screen.get() : nullptr;
}

std::uint64_t PluginFxSlots::generation(int scene, int slot) const noexcept
{
    return valid(scene, slot) ? at(resolveScene(scene, slot), slot).generation : 0;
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
    const int sc = resolveScene(scene, slot);
    // Check the plug-in can be created as an effect before the slot changes (the binary stays loaded in the registry).
    const base::os::ScopedDenormalsOff ftz;
    auto probe = clap::Instance::create(registry_, path, pluginId, clap::Role::Effect, info_);
    if (! probe)
        return probe.error();
    probe.value().reset();
    unmount(sc, slot);
    Slot& s = at(sc, slot);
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
    if (s.phase == Phase::Stored && wanted(sc))
        bringUp(sc, slot);
    return {};
}

base::Result<void> PluginFxSlots::mount(int scene, int slot, const PluginRef& ref, const scan::Scanner& scanner,
                                        const clap::StateStore& store, const std::vector<std::byte>* held)
{
    if (! valid(scene, slot))
        return base::Result<void>::failure("No such FX slot", std::to_string(scene) + "/" + std::to_string(slot));
    const int sc = resolveScene(scene, slot);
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
    if (auto r = place(sc, slot, path.value(), ref.pluginId, state, ref.presetRef); ! r)
        return r;
    Slot& s = at(sc, slot);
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
        APP_LOG_WARN(kTag, "%d/%d %s: %s (%s): defaults", sc, slot, ref.pluginId.c_str(), stateError.c_str(),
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
    const int sc = resolveScene(scene, slot);
    if (fresh->info().id != at(sc, slot).pluginId || fresh->active() || fresh->role() != clap::Role::Effect)
        return R::failure("The plug-in changed", fresh->info().id);
    const std::string path = at(sc, slot).path, pluginId = at(sc, slot).pluginId;
    unmount(sc, slot); // the live one comes down (its own state goes with it: this one replaces it)
    Slot& s = at(sc, slot);
    if (s.phase == Phase::Down)
        s.unmountWhenDown = false; // the uninstall waits for the bridge: the new instance follows it
    s.path = path;
    s.pluginId = pluginId;
    s.state = std::move(state);
    s.stateFile = stateFile;
    s.presetRef = presetRef;
    s.stateUnsaved = stateFile.empty() && ! s.state.empty();
    s.waiting = wanted(sc) ? std::move(fresh) : nullptr;
    if (s.phase == Phase::Empty)
        s.phase = Phase::Stored;
    if (s.phase == Phase::Stored && wanted(sc))
        bringUp(sc, slot);
    return {};
}

void PluginFxSlots::setPresetRef(int scene, int slot, const std::string& presetRef)
{
    if (mounted(scene, slot))
        at(resolveScene(scene, slot), slot).presetRef = presetRef;
}

std::optional<PluginRef> PluginFxSlots::ref(int scene, int slot) const
{
    if (! mounted(scene, slot))
        return std::nullopt;
    const Slot& s = at(resolveScene(scene, slot), slot);
    PluginRef r;
    r.pluginId = s.pluginId;
    r.pathHint = s.path;
    r.presetRef = s.presetRef;
    r.stateFile = s.stateFile;
    return r;
}

base::Result<int> PluginFxSlots::saveDirty(const clap::StateStore& store, bool settle)
{
    const base::os::ScopedDenormalsOff ftz;
    int written = 0;
    for (int sc = 0; sc < base::kScenes; ++sc)
        for (int sl = 0; sl < kSlots; ++sl)
        {
            if (resolveScene(sc, sl) != sc || ! mounted(sc, sl))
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
    const int sc = resolveScene(scene, slot);
    Slot& s = at(sc, slot);
    switch (s.phase)
    {
    case Phase::Empty:
        return;
    case Phase::Stored:
        reset(s);
        return;
    case Phase::Live:
        s.unmountWhenDown = true;
        beginDown(sc, slot);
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
            if (wanted(sc) && s.phase == Phase::Stored && ! s.failed)
            {
                if (s.busyBackoff > 0)
                    --s.busyBackoff;
                else
                    bringUp(sc, sl);
            }
        }
}

void PluginFxSlots::bringUp(int scene, int slot)
{
    const base::os::ScopedDenormalsOff ftz;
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
        // Transient bridge backpressure: never permanently brick the slot; apply bounded exponential backoff.
        lastError_ = "The engine is busy";
        node->release();
        ++s.busyTries;
        ++busyRetries_;
        constexpr std::uint16_t kMaxBusyBackoff = 60; // <= 1 s at 60 fps
        const unsigned shift = std::min<unsigned>(s.busyTries > 0 ? s.busyTries - 1u : 0u, 6u);
        s.busyBackoff = static_cast<std::uint16_t>(std::min<unsigned>(kMaxBusyBackoff, 1u << shift));
        if (s.busyTries % kBusyTries == 0)
        {
            APP_LOG_WARN(kTag, "%d/%d %s: bridge busy after %u retries (backing off, slot kept recoverable)", scene,
                         slot, s.pluginId.c_str(), static_cast<unsigned>(s.busyTries));
        }
        return;
    }
    s.busyTries = 0;
    s.busyBackoff = 0;
    s.node = node;
    s.installedMask = static_cast<std::uint16_t>(1u << scene);
    if (isSharedGlobalSlot(scene, slot))
    {
        for (int m = 1; m < base::kScenes; ++m)
            if (node->installInto(bridge_, m, slot))
                s.installedMask = static_cast<std::uint16_t>(s.installedMask | (1u << m));
    }
    s.controls = std::make_unique<clap::RemoteControls>(node->instance());
    s.screen = std::make_unique<clap::PluginScreen>(node->instance());
    s.phase = Phase::Live;
    ++s.generation;
}

void PluginFxSlots::beginDown(int scene, int slot)
{
    const base::os::ScopedDenormalsOff ftz;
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
    if (! valid(scene, slot))
        return false;
    Slot& s = at(scene, slot);
    // The engine stops it on the audio thread as it lets go of it; the bridge releases the engine's reference once retired.
    std::uint16_t mask = s.installedMask != 0 ? s.installedMask : static_cast<std::uint16_t>(1u << scene);
    for (int m = 0; m < base::kScenes; ++m)
    {
        if (((mask >> m) & 1u) == 0)
            continue;
        if (! bridge_.installRaw(engine::bridge::InstallKind::FxPlugin, m, slot, nullptr, nullptr))
        {
            s.installedMask = mask;
            return false; // queue full: try again next frame
        }
        mask = static_cast<std::uint16_t>(mask & ~(1u << m));
    }
    s.installedMask = 0;
    s.node->release();
    s.node = nullptr;
    s.phase = Phase::Stored;
    if (s.unmountWhenDown)
        reset(s);
    else
        bringUp(scene, slot); // multi-rack: valid scenes 0..15 stay live (e.g. replace()'s waiting instance)
    return true;
}

void PluginFxSlots::idle(std::uint32_t nowMs)
{
    const base::os::ScopedDenormalsOff ftz;
    for (int sc = 0; sc < base::kScenes; ++sc)
        for (int sl = 0; sl < kSlots; ++sl)
        {
            Slot& s = at(sc, sl);
            if (s.phase == Phase::Stored && ! s.failed && s.busyTries > 0 && wanted(sc))
            {
                if (s.busyBackoff > 0)
                    --s.busyBackoff;
                else
                    bringUp(sc, sl);
            }
            if (s.phase == Phase::Down)
                stepDown(sc, sl);
            if (s.node == nullptr)
                continue;
            if (s.phase == Phase::Live && isSharedGlobalSlot(sc, sl) && s.installedMask != kAllScenesMask)
            {
                for (int m = 1; m < base::kScenes; ++m)
                    if (((s.installedMask >> m) & 1u) == 0 && s.node->installInto(bridge_, m, sl))
                        s.installedMask = static_cast<std::uint16_t>(s.installedMask | (1u << m));
            }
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
    const base::os::ScopedDenormalsOff ftz;
    Slot& s = at(resolveScene(scene, slot), slot);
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
    const base::os::ScopedDenormalsOff ftz;
    Slot& s = at(resolveScene(scene, slot), slot);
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
