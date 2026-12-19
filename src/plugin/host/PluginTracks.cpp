#include "plugin/host/PluginTracks.h"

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
constexpr const char* kTag = "clap-tracks";
constexpr std::uint16_t kBusyTries = 300; // frames (5 s at 60 fps)
}

PluginTracks::PluginTracks(clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                           clap::HostInfo info)
    : registry_(registry), bridge_(bridge), sampleRate_(sampleRate), info_(std::move(info))
{
}

PluginTracks::~PluginTracks()
{
    for (auto& scene : slots_)
        for (auto& s : scene)
            if (s.node != nullptr)
            {
                s.node->release(); // the engine's reference, if any, goes with the bridge
                s.node = nullptr;
            }
}

bool PluginTracks::valid(int scene, int track) noexcept
{
    return scene >= 0 && scene < base::kScenes && track >= 0 && track < base::kTracks;
}

bool PluginTracks::mounted(int scene, int track) const noexcept
{
    return valid(scene, track) && at(scene, track).phase != Phase::Empty && ! at(scene, track).unmountWhenDown;
}

bool PluginTracks::failed(int scene, int track) const noexcept
{
    return valid(scene, track) && at(scene, track).failed;
}

bool PluginTracks::live(int scene, int track) const noexcept
{
    return valid(scene, track) && at(scene, track).phase == Phase::Live;
}

bool PluginTracks::busy() const noexcept
{
    for (const auto& scene : slots_)
        for (const auto& s : scene)
            if (s.phase == Phase::Detaching)
                return true;
    return false;
}

int PluginTracks::liveCount() const noexcept
{
    int count = 0;
    for (const auto& scene : slots_)
        for (const auto& s : scene)
            if (s.phase == Phase::Live || s.phase == Phase::Detaching)
                ++count;
    return count;
}

void PluginTracks::reset(Slot& s)
{
    const std::uint64_t g = s.generation;
    s = Slot {};
    s.generation = g;
}

adapters::PluginInstrument* PluginTracks::node(int scene, int track) noexcept
{
    return valid(scene, track) ? at(scene, track).node : nullptr;
}

std::uint64_t PluginTracks::generation(int scene, int track) const noexcept
{
    return valid(scene, track) ? at(scene, track).generation : 0;
}

base::Result<void> PluginTracks::mount(int scene, int track, const std::string& path, const std::string& pluginId,
                                       std::span<const std::byte> state, bool bypass)
{
    return place(scene, track, path, pluginId, state, bypass, {});
}

base::Result<void> PluginTracks::place(int scene, int track, const std::string& path, const std::string& pluginId,
                                       std::span<const std::byte> state, bool bypass, const std::string& presetRef)
{
    if (! valid(scene, track))
        return base::Result<void>::failure("No such track", std::to_string(scene) + "/" + std::to_string(track));
    // Check the plug-in can be created before the slot changes (the binary stays loaded in the registry).
    const base::os::ScopedDenormalsOff ftz;
    auto probe = clap::Instance::create(registry_, path, pluginId, clap::Role::Instrument, info_);
    if (! probe)
        return probe.error();
    probe.value().reset();
    unmount(scene, track);
    Slot& s = at(scene, track);
    if (s.phase == Phase::Detaching)
    {
        // The previous plug-in is still coming down: the new one waits for it (idle() brings it up).
        s.unmountWhenDown = false;
    }
    s.path = path;
    s.pluginId = pluginId;
    s.state.assign(state.begin(), state.end());
    s.stateFile.clear();
    s.presetRef = presetRef;
    s.waiting.reset();
    s.bypass = bypass; // before the bring-up: the engine never renders it un-bypassed
    s.stateUnsaved = ! s.state.empty();
    if (s.phase == Phase::Empty)
        s.phase = Phase::Stored;
    if (s.phase == Phase::Stored && wanted(scene))
        bringUp(scene, track);
    return {};
}

base::Result<void> PluginTracks::mount(int scene, int track, const PluginRef& ref, const scan::Scanner& scanner,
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
    if (auto r = place(scene, track, path.value(), ref.pluginId, state, ref.bypass, ref.presetRef); ! r)
        return r;
    Slot& s = at(scene, track);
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
        APP_LOG_WARN(kTag, "%d/%d %s: %s (%s): defaults", scene, track, ref.pluginId.c_str(), stateError.c_str(),
                     ref.stateFile.c_str());
    }
    return {};
}

base::Result<void> PluginTracks::replace(int scene, int track, std::unique_ptr<clap::Instance> fresh,
                                         std::vector<std::byte> state, const std::string& stateFile,
                                         const std::string& presetRef)
{
    using R = base::Result<void>;
    if (! mounted(scene, track) || fresh == nullptr)
        return R::failure("No plug-in on this track");
    if (fresh->info().id != at(scene, track).pluginId || fresh->active())
        return R::failure("The plug-in changed", fresh->info().id);
    const std::string path = at(scene, track).path, pluginId = at(scene, track).pluginId;
    const bool bypass = at(scene, track).bypass;
    unmount(scene, track); // the live one comes down (its own state goes with it: this one replaces it)
    Slot& s = at(scene, track);
    if (s.phase == Phase::Detaching)
        s.unmountWhenDown = false; // the new instance waits for it (stepDown brings it up)
    s.path = path;
    s.pluginId = pluginId;
    s.state = std::move(state);
    s.stateFile = stateFile;
    s.presetRef = presetRef;
    s.bypass = bypass;
    s.stateUnsaved = stateFile.empty() && ! s.state.empty();
    s.waiting = wanted(scene) ? std::move(fresh) : nullptr;
    if (s.phase == Phase::Empty)
        s.phase = Phase::Stored;
    if (s.phase == Phase::Stored && wanted(scene))
        bringUp(scene, track);
    return {};
}

void PluginTracks::setPresetRef(int scene, int track, const std::string& presetRef)
{
    if (mounted(scene, track))
        at(scene, track).presetRef = presetRef;
}

std::optional<PluginRef> PluginTracks::ref(int scene, int track) const
{
    if (! mounted(scene, track))
        return std::nullopt;
    const Slot& s = at(scene, track);
    PluginRef r;
    r.pluginId = s.pluginId;
    r.pathHint = s.path;
    r.presetRef = s.presetRef;
    r.stateFile = s.stateFile;
    r.bypass = s.bypass;
    return r;
}

base::Result<int> PluginTracks::saveDirty(const clap::StateStore& store, bool settle)
{
    const base::os::ScopedDenormalsOff ftz;
    int written = 0;
    for (int sc = 0; sc < base::kScenes; ++sc)
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (! mounted(sc, t))
                continue;
            Slot& s = at(sc, t);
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

void PluginTracks::setBypass(int scene, int track, bool on)
{
    if (! mounted(scene, track))
        return;
    Slot& s = at(scene, track);
    s.bypass = on;
    if (s.node != nullptr)
        s.node->setBypass(on);
}

bool PluginTracks::bypassed(int scene, int track) const noexcept
{
    return mounted(scene, track) && at(scene, track).bypass;
}

void PluginTracks::unmount(int scene, int track)
{
    if (! valid(scene, track))
        return;
    Slot& s = at(scene, track);
    switch (s.phase)
    {
        case Phase::Empty: return;
        case Phase::Stored: reset(s); return;
        case Phase::Live:
            s.unmountWhenDown = true;
            beginDown(scene, track, false);
            return;
        case Phase::Detaching:
            s.unmountWhenDown = true;
            s.ringOut = false;
            return;
    }
}

void PluginTracks::setScenes(int current, int queued)
{
    current_ = current;
    queued_ = queued;
    for (int sc = 0; sc < base::kScenes; ++sc)
        for (int t = 0; t < base::kTracks; ++t)
        {
            Slot& s = at(sc, t);
            if (wanted(sc) && s.phase == Phase::Stored && ! s.failed)
            {
                if (s.busyBackoff > 0)
                    --s.busyBackoff;
                else
                    bringUp(sc, t);
            }
            else if (wanted(sc) && s.phase == Phase::Detaching && ! s.unmountWhenDown && ! s.detachAsked)
            {
                // Still whole and installed (attached again if the engine dropped it from its fades meanwhile).
                s.phase = Phase::Live;
                s.node->cancelAllNotesOff();
                s.node->instance().attach();
            }
        }
}

void PluginTracks::bringUp(int scene, int track)
{
    const base::os::ScopedDenormalsOff ftz;
    Slot& s = at(scene, track);
    const bool adopted = s.waiting != nullptr; // replace(): an inited instance that holds s.state already
    auto made = adopted ? base::Result<std::unique_ptr<clap::Instance>>(std::move(s.waiting))
                        : clap::Instance::create(registry_, s.path, s.pluginId, clap::Role::Instrument, info_);
    if (! made)
    {
        lastError_ = made.error().message;
        s.failed = true; // logged once, not every frame
        APP_LOG_WARN(kTag, "%d/%d %s: %s", scene, track, s.pluginId.c_str(), made.error().detail.c_str());
        return;
    }
    auto& inst = *made.value();
    std::uint32_t kind = 0;
    std::string location, key;
    if (! adopted && ! s.state.empty())
    {
        if (auto r = inst.loadState(s.state); ! r)
            APP_LOG_WARN(kTag, "%d/%d %s: state not restored: %s", scene, track, s.pluginId.c_str(),
                         r.error().message.c_str());
    }
    else if (! adopted && ! s.presetRef.empty() && clap::parsePresetRef(s.presetRef, kind, location, key))
    {
        // No state to restore (a plug-in that cannot save one): the preset it came from.
        if (auto r = inst.loadPreset(kind, location, key); ! r)
            APP_LOG_WARN(kTag, "%d/%d %s: preset %s not loaded: %s", scene, track, s.pluginId.c_str(),
                         s.presetRef.c_str(), r.error().message.c_str());
    }
    if (auto r = inst.activate(sampleRate_); ! r)
    {
        // Not retried every frame (a plug-in that refuses to start would be created and dropped for ever).
        lastError_ = r.error().message;
        s.failed = true;
        APP_LOG_WARN(kTag, "%d/%d %s: not started: %s", scene, track, s.pluginId.c_str(), lastError_.c_str());
        return;
    }
    inst.clearDirty();
    auto* node = new adapters::PluginInstrument(std::move(made.value()));
    node->setBypass(s.bypass);
    if (! node->installInto(bridge_, scene, track))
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
                         track, s.pluginId.c_str(), static_cast<unsigned>(s.busyTries));
        }
        return;
    }
    s.busyTries = 0;
    s.busyBackoff = 0;
    s.node = node;
    s.phase = Phase::Live;
    ++s.generation;
}

void PluginTracks::beginDown(int scene, int track, bool ringOut)
{
    const base::os::ScopedDenormalsOff ftz;
    Slot& s = at(scene, track);
    if (s.node == nullptr)
        return;
    // The state now, while the instance is whole (a plug-in may stop answering once detached), with the edits still
    // queued for it (a detach of a sleeping plug-in does not deliver them). An unmount drops the slot: no state kept.
    if (! s.unmountWhenDown && (s.node->instance().stateDirty() || s.state.empty()))
        if (auto st = s.node->instance().saveSettledState(); st)
        {
            s.state = std::move(st.value());
            s.stateUnsaved = true;
        }
    s.phase = Phase::Detaching;
    ++s.generation;
    s.ringOut = ringOut;
    s.downTimed = false;
    s.detachAsked = false;
    if (! ringOut || ! s.node->instance().processingNow())
    {
        if (s.node->instance().processingNow())
            s.node->beginDetaching();
        stepDown(scene, track, 0);
    }
    else
        s.node->requestAllNotesOff();
}

bool PluginTracks::stepDown(int scene, int track, std::uint32_t nowMs)
{
    if (! valid(scene, track))
        return false;
    Slot& s = at(scene, track);
    if (s.ringOut && s.node->instance().processingNow())
    {
        if (! s.downTimed)
        {
            s.downTimed = true;
            s.downSinceMs = nowMs;
        }
        if (nowMs - s.downSinceMs < kTailWaitMs)
            return false; // still ringing out
    }
    s.detachAsked = true;
    if (! s.node->instance().detach())
    {
        s.node->beginDetaching();
        return false; // the audio thread lets go at its next render
    }
    if (! bridge_.installRaw(engine::bridge::InstallKind::Instrument, scene, track, nullptr, nullptr))
        return false; // queue full: try again next frame
    s.node->release(); // the engine's reference is released by collect() after the grace period
    s.node = nullptr;
    s.phase = Phase::Stored;
    if (s.unmountWhenDown)
        reset(s);
    else
        bringUp(scene, track); // multi-rack: valid scenes 0..15 stay live (e.g. replace()'s waiting instance)
    return true;
}

void PluginTracks::idle(std::uint32_t nowMs)
{
    const base::os::ScopedDenormalsOff ftz;
    for (int sc = 0; sc < base::kScenes; ++sc)
        for (int t = 0; t < base::kTracks; ++t)
        {
            Slot& s = at(sc, t);
            if (s.phase == Phase::Stored && ! s.failed && s.busyTries > 0 && wanted(sc))
            {
                if (s.busyBackoff > 0)
                    --s.busyBackoff;
                else
                    bringUp(sc, t);
            }
            if (s.phase == Phase::Detaching)
                stepDown(sc, t, nowMs);
            if (s.node != nullptr)
                s.node->instance().idle(nowMs);
            // A live slot's instrument the engine dropped from its fades (its scene left the engine but not the window,
            // as the queued one) let go of its audio side: attached again, it plays when its scene comes back.
            if (s.phase == Phase::Live && s.node != nullptr)
                s.node->instance().attach(); // (a no-op while attached, inactive or restarting)
        }
    bridge_.collect();
}

base::Result<std::vector<std::byte>> PluginTracks::stateNow(int scene, int track)
{
    if (! mounted(scene, track))
        return base::Result<std::vector<std::byte>>::failure("No plug-in on this track");
    const base::os::ScopedDenormalsOff ftz;
    Slot& s = at(scene, track);
    if (s.node != nullptr && s.phase == Phase::Live && s.node->instance().stateDirty())
        if (auto st = s.node->instance().saveSettledState(); st)
        {
            s.state = std::move(st.value());
            s.stateUnsaved = true;
        }
    return s.state;
}

base::Result<std::vector<std::byte>> PluginTracks::state(int scene, int track)
{
    if (! mounted(scene, track))
        return base::Result<std::vector<std::byte>>::failure("No plug-in on this track");
    const base::os::ScopedDenormalsOff ftz;
    Slot& s = at(scene, track);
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
