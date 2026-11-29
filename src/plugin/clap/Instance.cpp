// Instance: creation, the main-thread lifecycle, parameters, state and the restart sequence (InstanceProcess.cpp
// holds the audio side).
#include "plugin/clap/Instance.h"

#include "base/Log.h"
#include "base/rt/RealtimeContract.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/HostImpl.h"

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
#include <cmath>
#include <cstdio>
#include <cstring>

namespace plugin::clap
{
namespace
{
constexpr const char* kTag = "clap";
constexpr std::uint32_t kMaxPortChannels = 32;

bool hasFeature(const clap_plugin_descriptor_t& d, const char* f) noexcept
{
    for (auto p = d.features; p != nullptr && *p != nullptr; ++p)
        if (std::strcmp(*p, f) == 0)
            return true;
    return false;
}

std::string str(const char* s) { return s != nullptr ? s : ""; }
} // namespace

bool ParamInfo::stepped() const noexcept { return (flags & CLAP_PARAM_IS_STEPPED) != 0; }
bool ParamInfo::readOnly() const noexcept { return (flags & CLAP_PARAM_IS_READONLY) != 0; }
bool ParamInfo::hidden() const noexcept { return (flags & CLAP_PARAM_IS_HIDDEN) != 0; }

base::Result<std::unique_ptr<Instance>> Instance::create(DsoRegistry& registry, const std::string& path,
                                                         const std::string& pluginId, Role role, const HostInfo& host)
{
    auto dso = registry.acquire(path);
    if (! dso)
        return dso.error();
    std::unique_ptr<Instance> inst(new Instance());
    inst->registry_ = &registry;
    inst->dso_ = dso.value();
    inst->role_ = role;
    inst->hostInfo_ = host;
    inst->mainToken_ = base::rt::threadToken();
    initHost(inst->host_, *inst, inst->hostInfo_);

    const auto* factory = inst->dso_->pluginFactory();
    const clap_plugin_descriptor_t* desc = nullptr;
    registry.withFactoryLock([&] {
        const std::uint32_t n = factory->get_plugin_count(factory);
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

Instance::~Instance()
{
    if (plugin_ == nullptr)
        return;
    checkMain("destroy");
    // The engine retired this instance: the audio thread is done with it. A plug-in still processing is stopped
    // here, on the main thread (the only place left to do it).
    if (processing_.load(std::memory_order_acquire) && plugin_->stop_processing != nullptr)
        plugin_->stop_processing(plugin_);
    processing_.store(false, std::memory_order_release);
    if (activated_ && plugin_->deactivate != nullptr)
        plugin_->deactivate(plugin_);
    if (plugin_->destroy != nullptr)
        registry_->withFactoryLock([&] { plugin_->destroy(plugin_); });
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
        const std::uint32_t n = portsExt_->count(plugin_, input);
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
    const std::uint32_t n = notePortsExt_->count(plugin_, true);
    for (std::uint32_t k = 0; k < n; ++k)
    {
        clap_note_port_info_t info {};
        if (! notePortsExt_->get(plugin_, k, true, &info))
            continue;
        const std::uint32_t d = info.supported_dialects;
        if ((d & (CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI)) == 0)
            continue;
        notePort_ = static_cast<std::int16_t>(k);
        const bool clapOk = (d & CLAP_NOTE_DIALECT_CLAP) != 0;
        const bool midiOk = (d & CLAP_NOTE_DIALECT_MIDI) != 0;
        dialect_ = clapOk && (info.preferred_dialect != CLAP_NOTE_DIALECT_MIDI || ! midiOk) ? NoteDialect::Clap
                                                                                            : NoteDialect::Midi;
        midiToo_ = midiOk;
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
        return;
    const std::uint32_t n = paramsExt_->count(plugin_);
    for (std::uint32_t k = 0; k < n; ++k)
    {
        clap_param_info_t in {};
        if (! paramsExt_->get_info(plugin_, k, &in))
            continue;
        ParamInfo p;
        p.id = in.id;
        p.name = in.name;
        p.module = in.module;
        p.minValue = in.min_value;
        p.maxValue = in.max_value;
        p.defaultValue = in.default_value;
        p.flags = in.flags;
        p.cookie = in.cookie;
        double v = p.defaultValue;
        if (paramsExt_->get_value != nullptr)
            paramsExt_->get_value(plugin_, p.id, &v);
        paramIndex_[p.id] = params_.size();
        params_.push_back(std::move(p));
        values_.push_back(v);
    }
}

base::Result<void> Instance::activate(double sampleRate, std::uint32_t maxFrames)
{
    checkMain("activate");
    if (activated_)
        return {};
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
    // The audio side must have let go (detach) or never run.
    if (processing_.load(std::memory_order_acquire) && plugin_->stop_processing != nullptr)
        plugin_->stop_processing(plugin_);
    processing_.store(false, std::memory_order_release);
    if (plugin_->deactivate != nullptr)
        plugin_->deactivate(plugin_);
    activated_ = false;
    audio_.store(Detached, std::memory_order_release);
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
    queryExtensions();
    if (auto r = queryPorts(); ! r)
        APP_LOG_ERROR(kTag, "%s: restart: %s", info_.id.c_str(), r.error().message.c_str());
    queryNotePorts();
    refreshParams();
    if (wasActive)
    {
        if (auto r = activate(sr, maxFrames_); ! r)
            APP_LOG_ERROR(kTag, "%s: restart: %s", info_.id.c_str(), r.error().message.c_str());
        toAudio_.releaseOwnership(); // the audio side is detached: whichever thread renders next takes it
        fromAudio_.releaseOwnership();
        fadeIn_ = true;
        audio_.store(Idle, std::memory_order_release); // re-attach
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
    if (rescanParams_.exchange(false, std::memory_order_acq_rel))
        refreshParams();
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
    pumpTimers(nowMs);
}

void Instance::pumpTimers(std::uint32_t nowMs)
{
    if (timerExt_ == nullptr || timerExt_->on_timer == nullptr)
        return;
    for (std::size_t k = 0; k < timers_.size(); ++k) // on_timer may unregister timers
    {
        Timer t = timers_[k];
        if (static_cast<std::int32_t>(nowMs - t.next) < 0)
            continue;
        timers_[k].next = nowMs + t.period;
        timerExt_->on_timer(plugin_, t.id);
    }
}

void Instance::drainFromAudio()
{
    OutputEvents::Param p {};
    bool any = false;
    while (fromAudio_.pop(p))
        if (p.kind == OutputEvents::Param::Value)
            if (auto it = paramIndex_.find(p.id); it != paramIndex_.end())
            {
                values_[it->second] = p.value;
                any = true;
            }
    if (any)
        ++paramsSerial_;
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
        return buf;
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return buf;
}

bool Instance::queueParam(OutputEvents::Param::Kind kind, clap_id id, double v) noexcept
{
    const auto it = paramIndex_.find(id);
    if (it == paramIndex_.end() || params_[it->second].readOnly())
        return false;
    const ParamInfo& p = params_[it->second];
    if (kind == OutputEvents::Param::Value)
    {
        v = std::clamp(v, p.minValue, p.maxValue);
        if (p.stepped())
            v = std::round(v);
        values_[it->second] = v;
        ++paramsSerial_;
        dirty_.store(true, std::memory_order_release); // the plug-in's state changes with it
    }
    if (! activated_)
    {
        // Not active: CLAP lets the main thread flush (only the value matters, gestures are for automation).
        if (kind == OutputEvents::Param::Value && paramsExt_->flush != nullptr)
        {
            InputEvents in;
            OutputEvents out;
            in.paramValue(0, id, v, p.cookie);
            paramsExt_->flush(plugin_, in.list(), out.list());
        }
        return true;
    }
    if (! toAudio_.push({kind, id, v}))
        return false;
    processRequested_.store(true, std::memory_order_release);
    return true;
}

bool Instance::beginEdit(clap_id id) noexcept { return queueParam(OutputEvents::Param::Begin, id, 0.0); }
bool Instance::edit(clap_id id, double v) noexcept { return queueParam(OutputEvents::Param::Value, id, v); }
bool Instance::endEdit(clap_id id) noexcept { return queueParam(OutputEvents::Param::End, id, 0.0); }

base::Result<void> Instance::loadPreset(std::uint32_t kind, const std::string& location, const std::string& loadKey)
{
    checkMain("preset_load.from_location");
    const auto* ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD));
    if (ext == nullptr)
        ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD_COMPAT));
    if (ext == nullptr || ext->from_location == nullptr)
        return base::Result<void>::failure("The plug-in cannot load presets", info_.id);
    presetError_.clear();
    const char* loc = kind == CLAP_PRESET_DISCOVERY_LOCATION_FILE ? location.c_str() : nullptr;
    if (! ext->from_location(plugin_, kind, loc, loadKey.empty() ? nullptr : loadKey.c_str()))
        return base::Result<void>::failure(presetError_.empty() ? "The plug-in could not load the preset" : presetError_,
                                           location + " " + loadKey);
    refreshParams();
    dirty_.store(true, std::memory_order_release);
    return {};
}

base::Result<std::vector<std::byte>> Instance::saveState()
{
    checkMain("state.save");
    if (stateExt_ == nullptr)
        return base::Result<std::vector<std::byte>>::failure("The plug-in cannot save its state", info_.id);
    std::vector<std::byte> bytes;
    clap_ostream_t os {};
    os.ctx = &bytes;
    os.write = [](const clap_ostream_t* s, const void* buf, std::uint64_t size) noexcept -> std::int64_t {
        auto& v = *static_cast<std::vector<std::byte>*>(s->ctx);
        try
        {
            const auto* b = static_cast<const std::byte*>(buf);
            v.insert(v.end(), b, b + size);
        }
        catch (...)
        {
            return -1;
        }
        return static_cast<std::int64_t>(size);
    };
    if (! stateExt_->save(plugin_, &os))
        return base::Result<std::vector<std::byte>>::failure("The plug-in could not save its state", info_.id);
    clearDirty();
    return bytes;
}

base::Result<void> Instance::loadState(std::span<const std::byte> bytes)
{
    checkMain("state.load");
    if (stateExt_ == nullptr)
        return base::Result<void>::failure("The plug-in cannot load a state", info_.id);
    struct Reader
    {
        std::span<const std::byte> data;
        std::size_t pos = 0;
    } r {bytes};
    clap_istream_t is {};
    is.ctx = &r;
    is.read = [](const clap_istream_t* s, void* buf, std::uint64_t size) noexcept -> std::int64_t {
        auto& rd = *static_cast<Reader*>(s->ctx);
        const std::size_t n = std::min<std::size_t>(rd.data.size() - rd.pos, static_cast<std::size_t>(size));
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

bool Instance::setOfflineRender(bool offline)
{
    checkMain("render.set");
    if (renderExt_ == nullptr || renderExt_->set == nullptr)
        return false;
    return renderExt_->set(plugin_, offline ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME);
}
} // namespace plugin::clap
