// Instance: creation, the main-thread lifecycle, parameters, state and the restart sequence (InstanceProcess.cpp
// holds the audio side).
#include "plugin/clap/Instance.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/HostImpl.h"
#include "plugin/clap/ParamsState.h"
#include "plugin/clap/StateFiles.h"

#include <clap/ext/audio-ports.h>
#include <clap/ext/latency.h>
#include <clap/ext/note-ports.h>
#include <clap/ext/params.h>
#include <clap/ext/preset-load.h>
#include <clap/factory/preset-discovery.h>
#include <clap/ext/render.h>
#include <clap/ext/state.h>
#include <clap/ext/tail.h>
#include <clap/ext/timer-support.h>
#include <clap/plugin-features.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace plugin::clap
{
namespace
{
constexpr const char* kTag = "clap";
constexpr std::uint32_t kMaxPortChannels = 32;
constexpr std::uint32_t kMaxAudioPorts = 64;
constexpr std::uint32_t kMaxNotePorts = 64;
constexpr std::uint32_t kMaxParams = 4096;

bool hasFeature(const clap_plugin_descriptor_t& d, const char* f) noexcept
{
    for (auto p = d.features; p != nullptr && *p != nullptr; ++p)
        if (std::strcmp(*p, f) == 0)
            return true;
    return false;
}

std::string str(const char* s) { return s != nullptr ? s : ""; }
} // namespace

// Guards main-thread-only plugin calls (state.load, preset_load.from_location) against concurrent audio processing.
class Instance::MainThreadAudioGuard
{
public:
    explicit MainThreadAudioGuard(Instance& inst) noexcept : inst_(inst)
    {
        if (! inst_.activated_)
        {
            ok_ = true;
            return;
        }
        std::uint8_t s = inst_.audio_.load(std::memory_order_seq_cst);
        if (s == Detached && ! inst_.processing_.load(std::memory_order_acquire) &&
            inst_.inAudioCall_.load(std::memory_order_seq_cst) == 0)
        {
            ok_ = true;
            return;
        }
        if (s == Idle && inst_.audio_.compare_exchange_strong(s, Detached, std::memory_order_seq_cst))
        {
            if (! inst_.processing_.load(std::memory_order_acquire) &&
                inst_.inAudioCall_.load(std::memory_order_seq_cst) == 0)
            {
                ok_ = true;
                restoreIdle_ = true;
                return;
            }
            inst_.audio_.store(Idle, std::memory_order_release);
        }
    }
    ~MainThreadAudioGuard() noexcept
    {
        if (restoreIdle_)
        {
            std::uint8_t s = Detached;
            inst_.audio_.compare_exchange_strong(s, Idle, std::memory_order_release);
        }
    }
    MainThreadAudioGuard(const MainThreadAudioGuard&) = delete;
    MainThreadAudioGuard& operator= (const MainThreadAudioGuard&) = delete;

    bool locked() const noexcept { return ok_; }

private:
    Instance& inst_;
    bool ok_ = false;
    bool restoreIdle_ = false;
};

bool ParamInfo::stepped() const noexcept { return (flags & CLAP_PARAM_IS_STEPPED) != 0; }
bool ParamInfo::readOnly() const noexcept { return (flags & CLAP_PARAM_IS_READONLY) != 0; }
bool ParamInfo::hidden() const noexcept { return (flags & CLAP_PARAM_IS_HIDDEN) != 0; }
bool Instance::RtParamView::readOnly() const noexcept { return (flags & CLAP_PARAM_IS_READONLY) != 0; }
bool Instance::RtParamView::stepped() const noexcept { return (flags & CLAP_PARAM_IS_STEPPED) != 0; }

base::Result<std::unique_ptr<Instance>> Instance::create(DsoRegistry& registry, const std::string& path,
                                                         const std::string& pluginId, Role role, const HostInfo& host)
{
    auto dso = registry.acquire(path);
    if (! dso)
        return dso.error();
    std::unique_ptr<Instance> inst(new Instance());
    inst->registry_ = &registry;
    inst->dso_ = std::move(dso.value());
    inst->role_ = role;
    inst->hostInfo_ = host;
    inst->mainToken_ = base::rt::threadToken();
    inst->undelivered_.reserve(2 * inst->toAudio_.capacity()); // the queue plus one block's worth being processed
    inst->gestures_.reserve(inst->toAudio_.capacity());
    initHost(inst->host_, *inst, inst->hostInfo_);

    const auto* factory = inst->dso_->pluginFactory();
    const clap_plugin_descriptor_t* desc = nullptr;
    registry.withFactoryLock(
        [&]
        {
            if (factory == nullptr || factory->get_plugin_count == nullptr ||
                factory->get_plugin_descriptor == nullptr || factory->create_plugin == nullptr)
                return;
            constexpr std::uint32_t kMaxPluginsPerDso = 256;
            const std::uint32_t rawCount = factory->get_plugin_count(factory);
            if (rawCount > kMaxPluginsPerDso)
                APP_LOG_WARN(kTag, "%s declared %u plug-ins; clamping to %u", path.c_str(), rawCount,
                             kMaxPluginsPerDso);
            const std::uint32_t n = std::min(rawCount, kMaxPluginsPerDso);
            for (std::uint32_t k = 0; k < n && desc == nullptr; ++k)
            {
                const auto* d = factory->get_plugin_descriptor(factory, k);
                if (d != nullptr && d->id != nullptr && (pluginId.empty() || pluginId == d->id))
                    desc = d;
            }
            if (desc != nullptr && clap_version_is_compatible(desc->clap_version))
                inst->plugin_ = factory->create_plugin(factory, &inst->host_, desc->id);
        });
    if (desc == nullptr)
        return base::Result<std::unique_ptr<Instance>>::failure("The plug-in is not in this file", pluginId + " in " + path);
    auto& info = inst->info_;
    info.id = str(desc->id);
    info.name = desc->name != nullptr && desc->name[0] != '\0' ? desc->name : info.id;
    info.vendor = str(desc->vendor);
    info.version = str(desc->version);
    info.description = str(desc->description);
    info.path = path;
    for (auto p = desc->features; p != nullptr && *p != nullptr; ++p)
        info.features.emplace_back(*p);
    info.effect = hasFeature(*desc, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT);
    info.instrument = hasFeature(*desc, CLAP_PLUGIN_FEATURE_INSTRUMENT) || ! info.effect;
    if (inst->plugin_ == nullptr)
        return base::Result<std::unique_ptr<Instance>>::failure("The plug-in could not be created", info.id);
    if (inst->plugin_->init == nullptr || ! inst->plugin_->init(inst->plugin_))
        return base::Result<std::unique_ptr<Instance>>::failure("The plug-in failed to start", info.id);
    inst->inited_ = true;
    inst->queryExtensions();
    if (role == Role::Effect && ! info.effect)
        return base::Result<std::unique_ptr<Instance>>::failure("Not an audio effect", info.id);
    if (auto ports = inst->queryPorts(); ! ports)
        return ports.error();
    inst->queryNotePorts();
    if (role == Role::Instrument && inst->dialect_ == NoteDialect::None && info.instrument && inst->notePortsExt_ != nullptr)
        APP_LOG_INFO(kTag, "%s has no note input: it plays without notes", info.id.c_str());
    inst->refreshParams();
    return inst;
}

bool Instance::waitForAudioQuiesce() noexcept
{
    constexpr std::int64_t kMaxQuiesceNs = 500'000'000; // 500 ms hard upper bound against a wedged audio call
    constexpr int kMaxSpins = 5000;                    // 5000 * 100 us fallback cap
    const std::int64_t deadline = base::os::monotonicNs() + kMaxQuiesceNs;
    for (int spins = 0; inAudioCall_.load(std::memory_order_seq_cst) != 0; ++spins)
    {
        if (spins >= kMaxSpins || base::os::monotonicNs() >= deadline)
        {
            APP_LOG_ERROR(kTag, "%s: audio call did not quiesce within 500 ms", info_.id.c_str());
            return false;
        }
        base::os::sleepForNs(100000);
    }
    return true;
}

Instance::~Instance()
{
    if (plugin_ == nullptr)
        return;
    checkMain("destroy");
    // Atomic Detached handshake: prevent any new audio call from entering process() and wait a bounded time for any
    // in-flight audio-thread call (process / stopNow / resetNow) to exit completely before plugin teardown.
    audio_.store(Detached, std::memory_order_seq_cst);
    const bool quiesced = waitForAudioQuiesce();
    if (quiesced && processing_.load(std::memory_order_acquire))
    {
        if (plugin_->stop_processing != nullptr)
        {
            audioToken_.store(base::rt::threadToken(), std::memory_order_release);
            plugin_->stop_processing(plugin_);
        }
        processing_.store(false, std::memory_order_release);
    }
    assert(audio_.load(std::memory_order_acquire) == Detached);
    if (quiesced)
    {
        assert(! processing_.load(std::memory_order_acquire));
        assert(inAudioCall_.load(std::memory_order_acquire) == 0);
        if (activated_ && plugin_->deactivate != nullptr)
            plugin_->deactivate(plugin_);
        if (plugin_->destroy != nullptr)
            DsoRegistry::withGlobalFactoryLock([&] { plugin_->destroy(plugin_); });
    }
    else if (dso_)
    {
        DsoRegistry::quarantineLeakedDso(std::move(dso_));
    }
    plugin_ = nullptr;
}

void Instance::checkMain(const char* what) const noexcept
{
    if (! onMainThread())
    {
        hostViolations_.fetch_add(1, std::memory_order_relaxed);
        APP_LOG_ERROR(kTag, "host called %s of %s off the main thread", what, info_.id.c_str());
    }
}

void Instance::checkAudio(const char* what) const noexcept
{
    if (! onAudioThread())
    {
        hostViolations_.fetch_add(1, std::memory_order_relaxed);
        APP_RTLOG(kTag, "host called %s off the audio thread", what);
    }
}

bool Instance::onMainThread() const noexcept { return base::rt::threadToken() == mainToken_; }

bool Instance::onAudioThread() const noexcept
{
    // The thread that started processing, or any real-time thread (the fork-join helper). An offline render may run
    // main and audio on one worker thread: it marks the processing part real-time.
    return base::rt::threadToken() == audioToken_.load(std::memory_order_acquire) || base::rt::isRealtimeThread();
}

Lifecycle Instance::lifecycle() const noexcept
{
    if (processing_.load(std::memory_order_acquire))
        return Lifecycle::Processing;
    if (activated_)
        return Lifecycle::Activated;
    return inited_ ? Lifecycle::Inited : Lifecycle::Created;
}

const void* Instance::extension(const char* id) const noexcept
{
    return plugin_ != nullptr && plugin_->get_extension != nullptr ? plugin_->get_extension(plugin_, id) : nullptr;
}

void Instance::queryExtensions()
{
    paramsExt_ = static_cast<const clap_plugin_params_t*>(extension(CLAP_EXT_PARAMS));
    stateExt_ = static_cast<const clap_plugin_state_t*>(extension(CLAP_EXT_STATE));
    portsExt_ = static_cast<const clap_plugin_audio_ports_t*>(extension(CLAP_EXT_AUDIO_PORTS));
    notePortsExt_ = static_cast<const clap_plugin_note_ports_t*>(extension(CLAP_EXT_NOTE_PORTS));
    latencyExt_ = static_cast<const clap_plugin_latency_t*>(extension(CLAP_EXT_LATENCY));
    tailExt_ = static_cast<const clap_plugin_tail_t*>(extension(CLAP_EXT_TAIL));
    timerExt_ = static_cast<const clap_plugin_timer_support_t*>(extension(CLAP_EXT_TIMER_SUPPORT));
    renderExt_ = static_cast<const clap_plugin_render_t*>(extension(CLAP_EXT_RENDER));
    if (paramsExt_ != nullptr && (paramsExt_->count == nullptr || paramsExt_->get_info == nullptr))
        paramsExt_ = nullptr;
    if (stateExt_ != nullptr && (stateExt_->save == nullptr || stateExt_->load == nullptr))
        stateExt_ = nullptr;
    if (portsExt_ != nullptr && (portsExt_->count == nullptr || portsExt_->get == nullptr))
        portsExt_ = nullptr;
    if (notePortsExt_ != nullptr && (notePortsExt_->count == nullptr || notePortsExt_->get == nullptr))
        notePortsExt_ = nullptr;
}

base::Result<void> Instance::queryPorts()
{
    checkMain("audio_ports");
    PortLayout p;
    if (portsExt_ == nullptr)
    {
        // No port metadata: a stereo output, and (as PR #16 did for old instruments) a silent stereo input.
        p.inputs = {2};
        p.outputs = {2};
        p.mainIn = role_ == Role::Effect ? 0 : -1;
        p.inChannels = role_ == Role::Effect ? 2 : 0;
        ports_ = p;
        return {};
    }
    for (int dir = 0; dir < 2; ++dir)
    {
        const bool input = dir == 0;
        const std::uint32_t rawCount = portsExt_->count(plugin_, input);
        if (rawCount > kMaxAudioPorts)
            APP_LOG_WARN(kTag, "%s declared %u audio ports; clamping to %u", info_.id.c_str(), rawCount, kMaxAudioPorts);
        const std::uint32_t n = std::min(rawCount, kMaxAudioPorts);
        auto& list = input ? p.inputs : p.outputs;
        int& main = input ? p.mainIn : p.mainOut;
        main = -1;
        for (std::uint32_t k = 0; k < n; ++k)
        {
            clap_audio_port_info_t info {};
            if (! portsExt_->get(plugin_, k, input, &info) || info.channel_count > kMaxPortChannels)
                return base::Result<void>::failure("The plug-in's audio ports cannot be used", info_.id);
            list.push_back(info.channel_count);
            if (main < 0 && (info.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0)
                main = static_cast<int>(k);
        }
        if (main < 0 && n > 0)
            main = 0;
    }
    const auto chans = [](const std::vector<std::uint32_t>& l, int i) {
        return i >= 0 ? l[static_cast<std::size_t>(i)] : 0u;
    };
    p.outChannels = chans(p.outputs, p.mainOut);
    p.inChannels = role_ == Role::Effect ? chans(p.inputs, p.mainIn) : 0;
    if (role_ == Role::Instrument)
        p.mainIn = -1; // an instrument's inputs are silent
    if (p.outChannels < 1 || p.outChannels > 2)
        return base::Result<void>::failure("The plug-in needs a mono or stereo main output", info_.id);
    if (role_ == Role::Effect && (p.inChannels < 1 || p.inChannels > 2))
        return base::Result<void>::failure("The effect needs a mono or stereo main input", info_.id);
    ports_ = p;
    return {};
}

void Instance::queryNotePorts()
{
    checkMain("note_ports");
    dialect_ = NoteDialect::None;
    midiToo_ = false;
    notePort_ = 0;
    if (notePortsExt_ == nullptr)
    {
        // No note-ports extension: an instrument still gets CLAP note events (PR #16 sent them regardless).
        if (role_ == Role::Instrument)
            dialect_ = NoteDialect::Clap;
        return;
    }
    // sp16plugins 4.1: the first input port that supports the CLAP dialect gets CLAP events, whatever it prefers;
    // failing that, the first that supports MIDI gets MIDI 1.0.
    const std::uint32_t rawCount = notePortsExt_->count(plugin_, true);
    if (rawCount > kMaxNotePorts)
        APP_LOG_WARN(kTag, "%s declared %u note ports; clamping to %u", info_.id.c_str(), rawCount, kMaxNotePorts);
    const std::uint32_t n = std::min(rawCount, kMaxNotePorts);
    for (const std::uint32_t dialect : {CLAP_NOTE_DIALECT_CLAP, CLAP_NOTE_DIALECT_MIDI})
        for (std::uint32_t k = 0; k < n; ++k)
        {
            clap_note_port_info_t info {};
            if (! notePortsExt_->get(plugin_, k, true, &info) || (info.supported_dialects & dialect) == 0)
                continue;
            notePort_ = static_cast<std::int16_t>(k);
            dialect_ = dialect == CLAP_NOTE_DIALECT_CLAP ? NoteDialect::Clap : NoteDialect::Midi;
            midiToo_ = (info.supported_dialects & CLAP_NOTE_DIALECT_MIDI) != 0;
            return;
        }
}

void Instance::queryLatency()
{
    latency_ = latencyExt_ != nullptr && latencyExt_->get != nullptr ? latencyExt_->get(plugin_) : 0;
}

void Instance::refreshParams()
{
    checkMain("params.get_info");
    params_.clear();
    values_.clear();
    paramIndex_.clear();
    ++paramsSerial_;
    if (paramsExt_ == nullptr)
    {
        publishSnapshot(); // SSOT-03: an empty table is still the table the audio thread must see
        return;
    }
    const std::uint32_t rawCount = paramsExt_->count(plugin_);
    if (rawCount > kMaxParams)
        APP_LOG_WARN(kTag, "%s declared %u parameters; clamping to %u", info_.id.c_str(), rawCount, kMaxParams);
    const std::uint32_t n = std::min(rawCount, kMaxParams);
    for (std::uint32_t k = 0; k < n; ++k)
    {
        clap_param_info_t in {};
        if (! paramsExt_->get_info(plugin_, k, &in))
            continue;
        ParamInfo p;
        p.id = in.id;
        p.name.assign(in.name, static_cast<std::size_t>(std::find(in.name, in.name + sizeof(in.name), '\0') - in.name));
        p.module.assign(
            in.module, static_cast<std::size_t>(std::find(in.module, in.module + sizeof(in.module), '\0') - in.module));
        if (std::isfinite(in.min_value) && std::isfinite(in.max_value) && in.min_value <= in.max_value)
        {
            p.minValue = in.min_value;
            p.maxValue = in.max_value;
        }
        else
        {
            p.minValue = 0.0;
            p.maxValue = 1.0;
        }
        p.defaultValue =
            std::isfinite(in.default_value) ? std::clamp(in.default_value, p.minValue, p.maxValue) : p.minValue;
        p.flags = in.flags;
        p.cookie = in.cookie;
        double v = p.defaultValue;
        if (paramsExt_->get_value != nullptr)
            paramsExt_->get_value(plugin_, p.id, &v);
        if (! std::isfinite(v))
            v = p.defaultValue;
        paramIndex_[p.id] = params_.size();
        params_.push_back(std::move(p));
        values_.push_back(v);
    }
    publishSnapshot(); // SSOT-03: publish the rebuilt table; the old snapshot is retired, never cleared in place
}

void Instance::publishSnapshot() noexcept
{
    constexpr std::size_t kMaxRetiredSnapshots = 64;
    pruneRetiredSnapshots();
    if (retiredSnapshots_.size() >= kMaxRetiredSnapshots)
    {
        const std::int64_t deadline = base::os::monotonicNs() + 5'000'000; // 5 ms bounded wait
        for (int spins = 0; spins < 100 && inAudioCall_.load(std::memory_order_seq_cst) != 0 &&
                            base::os::monotonicNs() < deadline;
             ++spins)
            base::os::sleepForNs(50000);
        pruneRetiredSnapshots();
        if (retiredSnapshots_.size() >= kMaxRetiredSnapshots)
        {
            APP_LOG_WARN(kTag, "%s: retiredSnapshots_ cap (%zu) reached while audio busy; deferring snapshot",
                         info_.id.c_str(), retiredSnapshots_.size());
            rescanParams_.store(true, std::memory_order_release);
            return;
        }
    }
    auto next = std::make_unique<ParamSnapshot>();
    const std::size_t n = params_.size();
    next->entries.resize(n);
    next->values = n > 0 ? std::make_unique<std::atomic<double>[]>(n) : nullptr;
    for (std::size_t k = 0; k < n; ++k)
    {
        const ParamInfo& p = params_[k];
        auto& e = next->entries[k];
        e.id = p.id;
        e.cookie = p.cookie;
        e.minValue = p.minValue;
        e.maxValue = p.maxValue;
        e.defaultValue = p.defaultValue;
        e.flags = p.flags;
        next->values[k].store(values_[k], std::memory_order_relaxed); // the audio-side mirror's seed
    }
    next->order.resize(n);
    for (std::size_t k = 0; k < n; ++k)
        next->order[k] = static_cast<std::uint32_t>(k);
    std::sort(next->order.begin(), next->order.end(),
              [&next](std::uint32_t a, std::uint32_t b) noexcept {
                  return next->entries[a].id < next->entries[b].id;
              });
    // Dekker pattern with rtParam() (seq_cst on snapshotPub_ and inAudioCall_): if pruneRetiredSnapshots()
    // observes inAudioCall_ == 0 after this store, any subsequent audio reader is guaranteed to observe `next`.
    snapshotPub_.store(next.get(), std::memory_order_seq_cst);
    if (snapshot_ != nullptr)
        retiredSnapshots_.push_back(std::move(snapshot_));
    snapshot_ = std::move(next);
    pruneRetiredSnapshots();
}

void Instance::pruneRetiredSnapshots() noexcept
{
    if (retiredSnapshots_.empty())
        return;
    // A guarded audio read that started before its superseding publish is still in flight while the counter is
    // non-zero; one that starts after this observation loads the current published snapshot (that publish is
    // sequenced before it on this thread), so what is retired here is unreachable either way. Non-blocking: a
    // busy audio side simply leaves the pruning to a later idle()/deactivate()/destruction.
    if (inAudioCall_.load(std::memory_order_seq_cst) != 0)
        return;
    retiredSnapshots_.clear();
}

void Instance::cacheValueAt(std::size_t k, double v) noexcept
{
    values_[k] = v;
    if (snapshot_ != nullptr && k < snapshot_->entries.size())
        snapshot_->values[k].store(v, std::memory_order_relaxed); // SSOT-03: the audio-side mirror
}

base::Result<void> Instance::activate(double sampleRate, std::uint32_t maxFrames)
{
    checkMain("activate");
    if (activated_)
    {
        if (audio_.load(std::memory_order_acquire) == Detached)
        {
            if (inAudioCall_.load(std::memory_order_acquire) != 0)
                return base::Result<void>::failure("The plug-in is still busy processing audio", info_.id);
            audio_.store(Idle, std::memory_order_release);
        }
        return {};
    }
    sampleRate_ = sampleRate;
    maxFrames_ = std::max<std::uint32_t>(maxFrames, 1);
    // Buffers for every port: the main ones are pointed at the track's audio in process().
    const auto build = [&](const std::vector<std::uint32_t>& chans, std::vector<std::vector<float*>>& ptrs,
                           std::vector<clap_audio_buffer_t>& bufs) {
        ptrs.assign(chans.size(), {});
        bufs.assign(chans.size(), clap_audio_buffer_t {});
        for (std::size_t k = 0; k < chans.size(); ++k)
        {
            for (std::uint32_t c = 0; c < chans[k]; ++c)
            {
                scratch_.emplace_back(maxFrames_, 0.0f);
                ptrs[k].push_back(scratch_.back().data());
            }
            bufs[k].channel_count = chans[k];
            bufs[k].data32 = ptrs[k].data();
        }
    };
    scratch_.clear();
    scratch_.reserve(64);
    build(ports_.inputs, inPtrs_, inBufs_);
    build(ports_.outputs, outPtrs_, outBufs_);
    if (plugin_->activate == nullptr || ! plugin_->activate(plugin_, sampleRate_, 1, maxFrames_))
        return base::Result<void>::failure("The plug-in could not start its audio", info_.id);
    activated_ = true;
    startFailed_.store(false, std::memory_order_release); // a new activation may start
    startFailLogged_ = false;
    queryLatency(); // valid during and after activate
    latencyChanged_.store(false, std::memory_order_release);
    tailChanged_.store(true, std::memory_order_release);
    steadyTime_ = 0;
    audio_.store(Idle, std::memory_order_release);
    return {};
}

void Instance::deactivate()
{
    checkMain("deactivate");
    if (! activated_)
        return;
    // Ensure no audio-thread call is in flight before stop_processing / deactivate (bounded spin).
    audio_.store(Detached, std::memory_order_seq_cst);
    if (! waitForAudioQuiesce())
    {
        APP_LOG_ERROR(kTag, "%s: deactivate: audio thread did not quiesce; leaving plugin active and detached",
                      info_.id.c_str());
        return;
    }
    pruneRetiredSnapshots(); // SSOT-03: Detached and no in-flight call — the retired tables are unreachable
    if (processing_.load(std::memory_order_acquire) && plugin_->stop_processing != nullptr)
    {
        audioToken_.store(base::rt::threadToken(), std::memory_order_release);
        plugin_->stop_processing(plugin_);
    }
    processing_.store(false, std::memory_order_release);
    if (plugin_->deactivate != nullptr)
        plugin_->deactivate(plugin_);
    activated_ = false;
}

void Instance::attach() noexcept
{
    std::uint8_t s = Detached;
    if (activated_ && ! restarting_)
        audio_.compare_exchange_strong(s, Idle, std::memory_order_acq_rel);
}

void Instance::requestRestart() noexcept { restartRequested_.store(true, std::memory_order_release); }

bool Instance::detachForMainThread() noexcept
{
    std::uint8_t s = audio_.load(std::memory_order_acquire);
    if (s == Detached)
        return true;
    if (s == Idle && audio_.compare_exchange_strong(s, Detached, std::memory_order_acq_rel))
        return true;
    if (s == Running)
        audio_.compare_exchange_strong(s, DetachRequested, std::memory_order_acq_rel);
    return audio_.load(std::memory_order_acquire) == Detached;
}

void Instance::advanceRestart()
{
    if (! restarting_)
    {
        if (! restartRequested_.exchange(false, std::memory_order_acq_rel))
            return;
        restarting_ = true;
    }
    if (activated_ && ! detachForMainThread())
        return; // the next block lets go; idle() continues then
    const bool wasActive = activated_;
    const double sr = sampleRate_;
    deactivate();
    if (activated_)
    {
        APP_LOG_ERROR(kTag, "%s: restart aborted: deactivate did not quiesce audio", info_.id.c_str());
        restarting_ = false;
        return;
    }
    queryExtensions();
    if (auto r = queryPorts(); ! r)
        APP_LOG_ERROR(kTag, "%s: restart: %s", info_.id.c_str(), r.error().message.c_str());
    queryNotePorts();
    refreshParams();
    if (wasActive)
    {
        // The audio side is detached: whichever thread renders next takes the queues, and its first block fades in.
        // activate() re-attaches it (publishing these); one that fails leaves it detached, so nothing calls an
        // inactive plug-in.
        toAudio_.releaseOwnership();
        fromAudio_.releaseOwnership();
        fadeIn_ = true;
        const std::uint64_t delivered = delivered_.load(std::memory_order_acquire); // what the last activation took
        if (auto r = activate(sr, maxFrames_); ! r)
            APP_LOG_ERROR(kTag, "%s: restart: %s", info_.id.c_str(), r.error().message.c_str());
        else
            resumeGestures(delivered);
    }
    restarting_ = false;
    ++restarts_;
}

void Instance::idle(std::uint32_t nowMs)
{
    checkMain("idle");
    if (callbackRequested_.exchange(false, std::memory_order_acq_rel) && plugin_->on_main_thread != nullptr)
        plugin_->on_main_thread(plugin_);
    drainFromAudio();
    drainPresetError();
    pruneRetiredSnapshots(); // SSOT-03: free what the audio side has left (a non-blocking peek)
    if (rescanParams_.exchange(false, std::memory_order_acq_rel))
    {
        refreshParams();
        if (stateExt_ == nullptr)
            dirty_.store(true, std::memory_order_release); // its values may have moved: the host keeps them
    }
    if (rescanNotePorts_.exchange(false, std::memory_order_acq_rel))
    {
        if (activated_)
            restartRequested_.store(true, std::memory_order_release);
        else
            queryNotePorts();
    }
    if (latencyChanged_.exchange(false, std::memory_order_acq_rel))
    {
        if (activated_)
            restartRequested_.store(true, std::memory_order_release); // CLAP: an active plug-in is restarted
        else
            queryLatency();
    }
    advanceRestart();
    // request_flush (sp16plugins 6.7): an active plug-in is flushed by its next block (processRequested_), one that is
    // not active here, on the main thread as CLAP allows only then.
    if (flushRequested_.exchange(false, std::memory_order_acq_rel) && ! activated_ && paramsExt_ != nullptr &&
        paramsExt_->flush != nullptr)
        flushInactive(InputEvents {});
    pumpTimers(nowMs);
    if (startFailed_.load(std::memory_order_acquire) && ! startFailLogged_)
    {
        startFailLogged_ = true;
        APP_LOG_WARN(kTag, "%s cannot start processing: it stays silent, its parameters still reach it",
                     info_.id.c_str());
    }
}

void Instance::pumpTimers(std::uint32_t nowMs)
{
    if (timerExt_ == nullptr || timerExt_->on_timer == nullptr || timers_.empty())
        return;
    // Snapshot due timer IDs before invoking callbacks so on_timer() mutating timers_ never invalidates iterators
    // or causes skipped/stale callbacks.
    std::vector<clap_id> due;
    due.reserve(timers_.size());
    for (auto& t : timers_)
    {
        if (static_cast<std::int32_t>(nowMs - t.next) < 0)
            continue;
        t.next = nowMs + t.period;
        due.push_back(t.id);
    }
    for (const clap_id id : due)
    {
        const bool stillRegistered =
            std::any_of(timers_.begin(), timers_.end(), [id](const Timer& t) { return t.id == id; });
        if (stillRegistered)
            timerExt_->on_timer(plugin_, id);
    }
}

void Instance::drainPresetError()
{
    if (presetErrorState_.load(std::memory_order_acquire) == 2)
    {
        presetError_ = presetErrorBuf_.data();
        presetErrorState_.store(0, std::memory_order_release);
    }
}

void Instance::flushInactive(const InputEvents& in)
{
    OutputEvents out;
    paramsExt_->flush(plugin_, in.list(), out.list());
    // The values the plug-in reports (an edit of its own, a dependent parameter): shown, and the state is unsaved.
    bool any = false;
    for (std::uint32_t k = 0; k < out.paramCount(); ++k)
        if (const auto& p = out.param(k); p.kind == OutputEvents::Param::Value && std::isfinite(p.value))
            if (auto it = paramIndex_.find(p.id); it != paramIndex_.end())
            {
                cacheValueAt(it->second, p.value); // SSOT-03: the cache and its audio-side mirror together
                any = true;
            }
    if (any)
    {
        ++paramsSerial_;
        dirty_.store(true, std::memory_order_release);
    }
}

void Instance::drainFromAudio()
{
    // The audio thread pushes a plug-in's values before it raises the flag: the flag first, so a value pushed after
    // the queue was emptied leaves the flag raised for the next drain.
    const bool edited = pluginEdited_.exchange(false, std::memory_order_acq_rel);
    OutputEvents::Param p {};
    bool any = false;
    while (fromAudio_.pop(p))
        if (p.kind == OutputEvents::Param::Value && std::isfinite(p.value))
            if (auto it = paramIndex_.find(p.id); it != paramIndex_.end())
            {
                cacheValueAt(it->second, p.value); // SSOT-03: the cache and its audio-side mirror together
                any = true;
            }
    if (any)
        ++paramsSerial_;
    // A plug-in without clap.state that changed its own values (not the engine's automation): the host's params-v1
    // state is out of date.
    if (edited && stateExt_ == nullptr)
        dirty_.store(true, std::memory_order_release);
}

const ParamInfo* Instance::param(clap_id id) const noexcept
{
    const auto it = paramIndex_.find(id);
    return it != paramIndex_.end() ? &params_[it->second] : nullptr;
}

double Instance::value(clap_id id) const noexcept
{
    const auto it = paramIndex_.find(id);
    return it != paramIndex_.end() ? values_[it->second] : 0.0;
}

std::string Instance::valueText(clap_id id, double v) const
{
    char buf[64] {};
    if (paramsExt_ != nullptr && paramsExt_->value_to_text != nullptr &&
        paramsExt_->value_to_text(plugin_, id, v, buf, sizeof(buf)))
    {
        buf[sizeof(buf) - 1] = '\0';
        return buf;
    }
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    buf[sizeof(buf) - 1] = '\0';
    return buf;
}

void Instance::pluginValues(std::vector<double>& out) const
{
    checkMain("params.get_value");
    out.resize(params_.size());
    for (std::size_t k = 0; k < params_.size(); ++k)
    {
        double v = values_[k];
        if (paramsExt_ != nullptr && paramsExt_->get_value != nullptr &&
            ! paramsExt_->get_value(plugin_, params_[k].id, &v))
            v = values_[k];
        out[k] = v;
    }
}

int Instance::adoptPluginValues(std::span<const double> before)
{
    if (before.size() != params_.size() || paramsExt_ == nullptr || paramsExt_->get_value == nullptr)
        return 0;
    int taken = 0;
    for (std::size_t k = 0; k < params_.size(); ++k)
    {
        double v = before[k];
        if (! paramsExt_->get_value(plugin_, params_[k].id, &v) || v == before[k] || ! std::isfinite(v))
            continue;
        ++taken;
        if (params_[k].readOnly() || ! activated_ || ! queueParam(OutputEvents::Param::Value, params_[k].id, v))
        {
            // Read-only, or inactive (the plug-in already holds it: nothing to supersede), or the queue is full.
            cacheValueAt(k, v); // SSOT-03: the cache and its audio-side mirror together
            ++paramsSerial_;
            dirty_.store(true, std::memory_order_release);
        }
    }
    return taken;
}

bool Instance::queueParam(OutputEvents::Param::Kind kind, clap_id id, double v) noexcept
{
    const auto it = paramIndex_.find(id);
    if (it == paramIndex_.end() || params_[it->second].readOnly())
        return false;
    const ParamInfo& p = params_[it->second];
    if (kind == OutputEvents::Param::Value)
    {
        if (! std::isfinite(v))
            return false;
        v = std::clamp(v, p.minValue, p.maxValue);
        if (p.stepped())
            v = std::round(v);
    }
    if (! activated_)
    {
        if (kind == OutputEvents::Param::Value)
        {
            cacheValueAt(it->second, v); // SSOT-03: the cache and its audio-side mirror together
            ++paramsSerial_;
            dirty_.store(true, std::memory_order_release); // the plug-in's state changes with it
            // Not active: CLAP lets the main thread flush (only the value matters, gestures are for automation).
            if (paramsExt_->flush != nullptr)
            {
                InputEvents in;
                in.paramValue(0, id, v, p.cookie);
                flushInactive(in);
            }
        }
        return true;
    }
    if (! toAudio_.push({kind, id, v}))
        return false;
    if (kind == OutputEvents::Param::Value)
    {
        cacheValueAt(it->second, v); // SSOT-03: the cache and its audio-side mirror together
        ++paramsSerial_;
        dirty_.store(true, std::memory_order_release); // the plug-in's state changes with it
    }
    ++queued_;
    if (kind == OutputEvents::Param::Value)
    {
        // Forget the values the audio thread has delivered (a prefix: the queue is FIFO); the rest stay for
        // saveThroughCopy. The reserve covers every undelivered value: no allocation here.
        const std::uint64_t delivered = delivered_.load(std::memory_order_acquire);
        const auto keep = std::find_if(undelivered_.begin(), undelivered_.end(),
                                       [delivered](const Queued& q) { return q.seq > delivered; });
        undelivered_.erase(undelivered_.begin(), keep);
        if (undelivered_.size() < undelivered_.capacity())
            undelivered_.push_back({queued_, id, v});
        else
        {
            undeliveredOverflow_ = true;
            rescanParams_.store(true, std::memory_order_release);
        }
    }
    processRequested_.store(true, std::memory_order_release);
    return true;
}

bool Instance::beginEdit(clap_id id) noexcept
{
    if (activated_ && toAudio_.capacity() - toAudio_.sizeApprox() < 2)
        return false;
    if (! queueParam(OutputEvents::Param::Begin, id, 0.0))
        return false;
    std::erase_if(gestures_, [id](const Queued& g) { return g.id == id; });
    if (activated_ && gestures_.size() < gestures_.capacity())
        gestures_.push_back({queued_, id, 0.0});
    return true;
}

bool Instance::edit(clap_id id, double v) noexcept { return queueParam(OutputEvents::Param::Value, id, v); }

bool Instance::endEdit(clap_id id) noexcept
{
    std::erase_if(gestures_, [id](const Queued& g) { return g.id == id; });
    return queueParam(OutputEvents::Param::End, id, 0.0);
}

bool Instance::setValue(clap_id id, double value) noexcept
{
    if (! std::isfinite(value))
        return false;
    if (activated_ && toAudio_.capacity() - toAudio_.sizeApprox() < 3)
        return false;
    if (! beginEdit(id))
        return false;
    const bool ok = edit(id, value);
    const bool ended = endEdit(id);
    return ok && ended;
}

void Instance::resumeGestures(std::uint64_t delivered) noexcept
{
    for (auto& g : gestures_)
        if (g.seq <= delivered && queueParam(OutputEvents::Param::Begin, g.id, 0.0))
            g.seq = queued_;
}

bool Instance::canLoadPresets() const noexcept
{
    const auto* ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD));
    if (ext == nullptr)
        ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD_COMPAT));
    return ext != nullptr && ext->from_location != nullptr;
}

base::Result<void> Instance::loadPreset(std::uint32_t kind, const std::string& location, const std::string& loadKey)
{
    checkMain("preset_load.from_location");
    const auto* ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD));
    if (ext == nullptr)
        ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD_COMPAT));
    if (ext == nullptr || ext->from_location == nullptr)
        return base::Result<void>::failure("The plug-in cannot load presets", info_.id);
    MainThreadAudioGuard guard(*this);
    if (! guard.locked())
        return base::Result<void>::failure("The plug-in is busy processing audio", info_.id);
    presetError_.clear();
    drainPresetError();
    presetError_.clear();
    const char* loc = kind == CLAP_PRESET_DISCOVERY_LOCATION_FILE ? location.c_str() : nullptr;
    if (! ext->from_location(plugin_, kind, loc, loadKey.empty() ? nullptr : loadKey.c_str()))
    {
        drainPresetError();
        return base::Result<void>::failure(presetError_.empty() ? "The plug-in could not load the preset" : presetError_,
                                           location + " " + loadKey);
    }
    refreshParams();
    dirty_.store(true, std::memory_order_release);
    processRequested_.store(true, std::memory_order_release); // sp16plugins 11.5: a preset load wakes it
    return {};
}

base::Result<std::vector<std::byte>> Instance::saveState()
{
    checkMain("state.save");
    if (stateExt_ == nullptr)
        return saveParamsState(); // from the cache: the queued edits are in it
    std::uint64_t delivered = 0;
    return saveClapState(delivered);
}

base::Result<std::vector<std::byte>> Instance::saveSettledState(std::uint32_t waitMs)
{
    checkMain("state.save");
    if (stateExt_ == nullptr)
        return saveParamsState();
    // The audio thread takes queued edits at its next block: wait a bounded time while it can (active and attached).
    const std::uint32_t boundedWaitMs = std::min(waitMs, kMaxSettleWaitMs);
    const std::uint64_t target = queued_;
    if (activated_ && delivered_.load(std::memory_order_acquire) != target &&
        audio_.load(std::memory_order_acquire) != Detached)
    {
        const std::int64_t until = base::os::monotonicNs() + static_cast<std::int64_t>(boundedWaitMs) * 1000000;
        while (delivered_.load(std::memory_order_acquire) != target && base::os::monotonicNs() < until)
            base::os::sleepForNs(250000);
    }
    std::uint64_t delivered = 0;
    auto live = saveClapState(delivered);
    if (! live || delivered == target)
    {
        if (delivered == target)
            undeliveredOverflow_ = false;
        return live;
    }
    return saveThroughCopy(live.value(), delivered);
}

base::Result<std::vector<std::byte>> Instance::saveThroughCopy(std::span<const std::byte> live, std::uint64_t delivered)
{
    // A temporary inactive instance: the live state, then every value queued after the first `delivered` events (an
    // edit delivered while the live state was saved is applied again: the same absolute value), then its state. The
    // live instance keeps its dirty flag (saveClapState saw edits undelivered).
    if (registry_ == nullptr)
        return std::vector<std::byte>(live.begin(), live.end());
    if (undeliveredOverflow_)
        APP_LOG_WARN(kTag, "%s: undelivered edit buffer overflowed before saveThroughCopy", info_.id.c_str());
    auto copy = Instance::create(*registry_, info_.path, info_.id, role_, hostInfo_);
    if (! copy)
    {
        APP_LOG_WARN(kTag, "%s: saved without the edits still queued (no second instance: %s)", info_.id.c_str(),
                     copy.error().message.c_str());
        return std::vector<std::byte>(live.begin(), live.end());
    }
    auto& c = *copy.value();
    if (auto r = c.loadState(live); ! r)
    {
        APP_LOG_WARN(kTag, "%s: saved without the edits still queued (%s)", info_.id.c_str(),
                     r.error().message.c_str());
        return std::vector<std::byte>(live.begin(), live.end());
    }
    if (c.paramsExt_ != nullptr && c.paramsExt_->flush != nullptr)
    {
        // Apply undelivered edits in bounded batches (at most 2 * toAudio_.capacity()) to avoid O(N) individual
        // flush() calls stalling the main thread.
        const std::size_t maxApply = 2 * toAudio_.capacity();
        std::size_t applied = 0;
        InputEvents batch;
        for (const auto& q : undelivered_)
        {
            if (q.seq <= delivered)
                continue;
            if (applied >= maxApply)
                break;
            const ParamInfo* p = c.param(q.id);
            if (p == nullptr || p->readOnly())
                continue;
            double v = std::clamp(q.value, p->minValue, p->maxValue);
            if (p->stepped())
                v = std::round(v);
            if (! batch.paramValue(0, q.id, v, p->cookie))
            {
                c.flushInactive(batch);
                batch.clear();
                (void) batch.paramValue(0, q.id, v, p->cookie);
            }
            ++applied;
        }
        if (batch.size() > 0)
            c.flushInactive(batch);
    }
    std::uint64_t ignored = 0;
    return c.saveClapState(ignored);
}

base::Result<std::vector<std::byte>> Instance::saveClapState(std::uint64_t& delivered)
{
    delivered = delivered_.load(std::memory_order_acquire); // edits the plug-in has processed before this call
    std::vector<std::byte> bytes;
    clap_ostream_t os {};
    os.ctx = &bytes;
    os.write = [](const clap_ostream_t* s, const void* buf, std::uint64_t size) noexcept -> std::int64_t
    {
        if (s == nullptr || s->ctx == nullptr || (size > 0 && buf == nullptr))
            return -1;
        if (size == 0)
            return 0;
        auto& v = *static_cast<std::vector<std::byte>*>(s->ctx);
        if (size > kMaxState || size > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
            v.size() > kMaxState - static_cast<std::size_t>(size))
            return -1;
        try
        {
            const auto* b = static_cast<const std::byte*>(buf);
            v.insert(v.end(), b, b + static_cast<std::size_t>(size));
        }
        catch (...)
        {
            return -1;
        }
        return static_cast<std::int64_t>(size);
    };
    if (! stateExt_->save(plugin_, &os))
        return base::Result<std::vector<std::byte>>::failure("The plug-in could not save its state", info_.id);
    if (delivered == queued_)
        clearDirty(); // else the next save takes the edits the audio thread has not delivered yet
    return bytes;
}

base::Result<void> Instance::loadState(std::span<const std::byte> bytes)
{
    checkMain("state.load");
    if (isParamsState(bytes)) // as PR #16: before the plug-in's own format, whether it has one or not
        return loadParamsState(bytes);
    if (stateExt_ == nullptr)
        return base::Result<void>::failure("The plug-in cannot load a state", info_.id);
    MainThreadAudioGuard guard(*this);
    if (! guard.locked())
        return base::Result<void>::failure("The plug-in is busy processing audio", info_.id);
    struct Reader
    {
        std::span<const std::byte> data;
        std::size_t pos = 0;
    } r {bytes};
    clap_istream_t is {};
    is.ctx = &r;
    is.read = [](const clap_istream_t* s, void* buf, std::uint64_t size) noexcept -> std::int64_t
    {
        if (s == nullptr || s->ctx == nullptr || (size > 0 && buf == nullptr))
            return -1;
        if (size == 0)
            return 0;
        auto& rd = *static_cast<Reader*>(s->ctx);
        if (rd.pos >= rd.data.size())
            return 0;
        const std::uint64_t avail = static_cast<std::uint64_t>(rd.data.size() - rd.pos);
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(
            avail,
            std::min<std::uint64_t>(size, static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))));
        if (n > 0)
            std::memcpy(buf, rd.data.data() + rd.pos, n);
        rd.pos += n;
        return static_cast<std::int64_t>(n);
    };
    if (! stateExt_->load(plugin_, &is))
        return base::Result<void>::failure("The plug-in rejected the saved state", info_.id);
    refreshParams();
    clearDirty();
    processRequested_.store(true, std::memory_order_release);
    return {};
}

base::Result<std::vector<std::byte>> Instance::saveParamsState()
{
    using R = base::Result<std::vector<std::byte>>;
    // sp16plugins 7.2: a plug-in with clap.params but not clap.state (PR #16 asked for flush too, which CLAP requires).
    if (paramsExt_ == nullptr)
        return R::failure("The plug-in cannot save its state", info_.id);
    drainFromAudio();
    drainPresetError(); // the values it reported since the last UI frame
    std::vector<ParamValue> values;
    for (std::size_t k = 0; k < params_.size(); ++k)
        if (! params_[k].readOnly())
            values.push_back({params_[k].id, values_[k]}); // the cache: host edits not yet processed included
    const std::string text = encodeParamsState(values);    // `params-v1:[]` without a writable parameter
    const auto* b = reinterpret_cast<const std::byte*>(text.data());
    clearDirty();
    return std::vector<std::byte>(b, b + text.size());
}

base::Result<void> Instance::loadParamsState(std::span<const std::byte> bytes)
{
    using R = base::Result<void>;
    std::vector<ParamValue> saved;
    if (! decodeParamsState({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, saved))
        return R::failure("The plug-in rejected the saved state", info_.id);
    if (paramsExt_ == nullptr || (! activated_ && paramsExt_->flush == nullptr))
        return R::failure("The plug-in cannot load a state", info_.id);
    // The writable parameters it still has, in the array's order, clamped (an infinity to the range's end); unknown
    // and read-only ids are skipped. A valid array with none of them changes nothing (sp16plugins 7.2).
    struct Apply
    {
        clap_id id;
        double value;
        void* cookie; // kept from the lookup: a second param(id) is not known to find it (GCC 13 -Wnull-dereference)
    };
    std::vector<Apply> apply;
    for (const auto& v : saved)
        if (const ParamInfo* p = param(v.id); p != nullptr && ! p->readOnly())
            apply.push_back({v.id, std::clamp(v.value, p->minValue, p->maxValue), p->cookie});
    if (apply.empty())
        return {};
    if (! activated_)
    {
        // Not active: one main-thread flush, as CLAP allows (bringUp loads the state before activate()), in lists
        // the event list holds.
        for (std::size_t from = 0; from < apply.size(); from += InputEvents::kCapacity)
        {
            InputEvents in;
            const std::size_t to = std::min(apply.size(), from + InputEvents::kCapacity);
            for (std::size_t k = from; k < to; ++k)
            {
                in.paramValue(0, apply[k].id, apply[k].value, apply[k].cookie);
                if (paramsExt_->get_value == nullptr)
                    if (const auto it = paramIndex_.find(apply[k].id); it != paramIndex_.end())
                        cacheValueAt(it->second, apply[k].value);
            }
            flushInactive(in);
        }
        if (paramsExt_->get_value != nullptr)
            refreshParams();
        else
            ++paramsSerial_;
    }
    else
    {
        // Active: host edits to the audio thread (process() or, if it cannot start, its flush), all or none.
        if (apply.size() > toAudio_.capacity() - toAudio_.sizeApprox())
            return R::failure("The plug-in is busy", info_.id);
        for (const auto& v : apply)
            queueParam(OutputEvents::Param::Value, v.id, v.value);
    }
    clearDirty();
    processRequested_.store(true, std::memory_order_release);
    return {};
}

bool Instance::setOfflineRender(bool offline)
{
    checkMain("render.set");
    if (renderExt_ == nullptr || renderExt_->set == nullptr)
        return false;
    const bool set = renderExt_->set(plugin_, offline ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME);
    if (set && ! activated_) // read by the audio side, which runs it only once it is active
        offline_.store(offline, std::memory_order_release);
    return set;
}
} // namespace plugin::clap
