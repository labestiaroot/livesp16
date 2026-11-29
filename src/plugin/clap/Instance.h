// One CLAP plug-in instance and the host side of it (plan §10.2; rewrite of PR #16's ClapAudioNode without JUCE).
//
// Lifecycle  Created → Inited (create) → Activated (activate(sr, 1, 64)) → Processing (audio thread, on demand).
//            The thread of every call is checked: main thread = the thread that created the instance (create, init,
//            activate, deactivate, destroy, state, presets, parameter info, on_main_thread, timers, screen); audio
//            thread = the thread that runs process() (start_processing on the first render after a wake, process,
//            reset, stop_processing when the plug-in may sleep). A host call made on the wrong thread is counted
//            (hostThreadViolations, tests require 0); so is a host callback the plug-in makes on the wrong thread
//            (pluginThreadViolations).
//
// Sleep      process() status: CONTINUE runs while notes sound or output is not quiet, sleeping after kIdleBlocks
//            quiet blocks with no note held (or at once when every started voice reported NOTE_END);
//            CONTINUE_IF_NOT_QUIET sleeps after one quiet block with no note held; TAIL after the tail extension's
//            frames of quiet; SLEEP at once. A note, a parameter edit, request_process or (effects) a non-silent input
//            wakes it: start_processing on the audio thread.
//
// Restart    request_restart (any thread), and the rescans that need it (audio ports, note ports, latency while
//            active): idle() detaches the audio side (a lock-free handshake: the next render fades the block out
//            and calls stop_processing), deactivates, re-queries ports / note dialect / latency / parameters,
//            re-activates and re-attaches (the first block fades in). An instance the audio thread is not using
//            detaches at once.
//
// Parameters The info list and a value cache (main thread). Host edits are queued to the audio thread as gesture
//            begin / value / end events (frame 0 of the next block); the plug-in's own output events update the
//            cache (no mirror instance). An instance that is not active is flushed on the main thread directly.
#pragma once

#include "base/Result.h"
#include "base/rt/SpscQueue.h"
#include "engine/BlockContext.h"
#include "engine/notes/NoteEvent.h"
#include "plugin/clap/Events.h"

#include <clap/host.h>
#include <clap/plugin.h>
#include <clap/process.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

struct clap_plugin_params;
struct clap_plugin_state;
struct clap_plugin_audio_ports;
struct clap_plugin_note_ports;
struct clap_plugin_latency;
struct clap_plugin_tail;
struct clap_plugin_timer_support;
struct clap_plugin_render;

namespace plugin::clap
{
class DsoRegistry;
class Dso;

enum class Role : std::uint8_t { Instrument, Effect };
enum class Lifecycle : std::uint8_t { Created, Inited, Activated, Processing };

struct HostInfo
{
    std::string name = "freesp16";
    std::string vendor = "freesp16";
    std::string url = "https://github.com/freesp16";
    std::string version = "2.0.0";
};

struct PluginInfo
{
    std::string id, name, vendor, version, description, path;
    std::vector<std::string> features;
    bool instrument = false, effect = false;
};

struct ParamInfo
{
    clap_id id = 0;
    std::string name, module;
    double minValue = 0.0, maxValue = 1.0, defaultValue = 0.0;
    std::uint32_t flags = 0;
    void* cookie = nullptr;
    bool stepped() const noexcept;
    bool readOnly() const noexcept;
    bool hidden() const noexcept;
};

// The audio ports as the host uses them: the main input / output (1 or 2 channels) carry the track's audio; every
// other port gets silent input or a discarded output buffer.
struct PortLayout
{
    std::uint32_t inChannels = 0;  // main input channels (0 = none)
    std::uint32_t outChannels = 2; // main output channels
    int mainIn = -1, mainOut = 0;  // port indices
    std::vector<std::uint32_t> inputs, outputs; // channel counts of every port
};

class Instance
{
public:
    static constexpr int kIdleBlocks = 3450; // ≈ 5 s of quiet at 64 frames / 44.1 kHz before a CONTINUE plug-in sleeps
    static constexpr float kQuiet = 1.0e-6f;

    // Main thread. Loads the binary through `registry` (kept loaded), creates and inits plug-in `pluginId` (empty =
    // the first one). Fails with a user-facing reason (not found, init failed, unusable audio ports for `role`).
    static base::Result<std::unique_ptr<Instance>> create(DsoRegistry& registry, const std::string& path,
                                                          const std::string& pluginId, Role role,
                                                          const HostInfo& host = {});
    ~Instance(); // main thread (the audio thread no longer uses it): stop, deactivate, destroy
    Instance(const Instance&) = delete;
    Instance& operator= (const Instance&) = delete;

    // ---- main thread ----
    const PluginInfo& info() const noexcept { return info_; }
    Role role() const noexcept { return role_; }
    Lifecycle lifecycle() const noexcept;
    base::Result<void> activate(double sampleRate, std::uint32_t maxFrames = engine::kBlockFrames);
    void deactivate();
    bool active() const noexcept { return activated_; }
    // The main-thread pump (the UI frame): on_main_thread, rescans, restart, timers, value cache.
    void idle(std::uint32_t nowMs);
    void requestRestart() noexcept; // as the plug-in's request_restart
    // Asks the audio side to let go (the next render fades out and stops processing). True once it has: the
    // instance can then be uninstalled without its stop_processing ever running off the audio thread. attach()
    // undoes it.
    bool detach() noexcept { return detachForMainThread(); }
    void attach() noexcept;
    bool restartPending() const noexcept { return restartRequested_.load(std::memory_order_acquire) || restarting_; }
    std::uint32_t restarts() const noexcept { return restarts_; }

    const std::vector<ParamInfo>& params() const noexcept { return params_; }
    const ParamInfo* param(clap_id id) const noexcept;
    double value(clap_id id) const noexcept; // the cache (host edits and the plug-in's output events)
    std::string valueText(clap_id id, double value) const;
    // A host edit: gesture begin / value / end to the plug-in (queued). False = unknown, read-only or queue full.
    bool beginEdit(clap_id id) noexcept;
    bool edit(clap_id id, double value) noexcept;
    bool endEdit(clap_id id) noexcept;
    bool setValue(clap_id id, double value) noexcept { return beginEdit(id) && edit(id, value) && endEdit(id); }
    bool editsPending() const noexcept { return toAudio_.sizeApprox() != 0; }
    std::uint32_t paramsChanged() const noexcept { return paramsSerial_; } // bumps on rescans and value changes

    base::Result<std::vector<std::byte>> saveState();
    base::Result<void> loadState(std::span<const std::byte> bytes);
    // preset-load: a preset the plug-in's preset-discovery declared (kind FILE: `location` is the file; PLUGIN: the
    // plug-in's own, location unused). Re-reads the parameters afterwards; marks the state dirty.
    base::Result<void> loadPreset(std::uint32_t kind, const std::string& location, const std::string& loadKey);
    bool stateDirty() const noexcept { return dirty_.load(std::memory_order_acquire); }
    void clearDirty() noexcept { dirty_.store(false, std::memory_order_release); }

    bool setOfflineRender(bool offline); // the render extension (false: the plug-in has none)
    std::uint32_t latency() const noexcept { return latency_; }
    NoteDialect noteDialect() const noexcept { return dialect_; }
    bool acceptsMidi() const noexcept { return midiToo_; }
    const PortLayout& ports() const noexcept { return ports_; }
    double sampleRate() const noexcept { return sampleRate_; }

    const clap_plugin_t* plugin() const noexcept { return plugin_; }
    const void* extension(const char* id) const noexcept;
    const Dso& dso() const noexcept { return *dso_; }
    DsoRegistry& registry() const noexcept { return *registry_; }
    const clap_host_t* host() const noexcept { return &host_; }

    // Host-extension notifications for the parts above the instance (remote controls, screen, presets).
    bool takeRemoteControlsChanged() noexcept { return remoteChanged_.exchange(false, std::memory_order_acq_rel); }
    clap_id suggestedPage() const noexcept { return suggestedPage_.load(std::memory_order_acquire); }
    bool takeRedrawRequest() noexcept { return redraw_.exchange(false, std::memory_order_acq_rel); }
    bool takePresetLoaded() noexcept { return presetLoaded_.exchange(false, std::memory_order_acq_rel); }
    const std::string& presetError() const noexcept { return presetError_; }

    std::uint64_t hostThreadViolations() const noexcept { return hostViolations_.load(std::memory_order_relaxed); }
    std::uint64_t pluginThreadViolations() const noexcept { return pluginViolations_.load(std::memory_order_relaxed); }
    std::uint64_t processErrors() const noexcept { return processErrors_.load(std::memory_order_relaxed); }
    bool onMainThread() const noexcept;
    bool onAudioThread() const noexcept;

    // ---- audio thread ----
    void pushNote(const engine::notes::NoteEvent& e) noexcept; // this block's notes, in frame order
    // One block of ctx.frames: in = the main input (null = silence), out = the main output (written). false = the
    // plug-in did not run (asleep, detached, inactive): out untouched.
    bool process(const engine::BlockContext& ctx, const float* inL, const float* inR, float* outL,
                 float* outR) noexcept;
    // The engine's automation of a parameter in this block, at `frame` (call before process()): automate = a new
    // value (motion lanes, step locks: PARAM_VALUE, reported to the value cache like the plug-in's own changes);
    // modulate = an offset in parameter units the plug-in applies on top without storing it (an LFO: PARAM_MOD; only
    // for parameters whose flags have CLAP_PARAM_IS_MODULATABLE, checked by the caller on the message thread).
    bool automate(clap_id id, double value, int frame = 0) noexcept;
    bool modulate(clap_id id, double amount, int frame = 0) noexcept;
    bool sounding() const noexcept { return processing_.load(std::memory_order_relaxed) || held_ > 0; }
    bool processingNow() const noexcept { return processing_.load(std::memory_order_relaxed); }
    std::uint64_t droppedEvents() const noexcept { return events_.dropped() + droppedNotes_; }

private:
    friend struct HostCallbacks;
    enum AudioState : std::uint8_t { Idle, Running, DetachRequested, Detached };

    Instance() = default;
    void queryExtensions();
    base::Result<void> queryPorts();
    void queryNotePorts();
    void queryLatency();
    void refreshParams();
    void checkMain(const char* what) const noexcept;
    void checkAudio(const char* what) const noexcept;
    bool detachForMainThread() noexcept; // true when the audio side is detached (may need further idle() calls)
    void advanceRestart();
    void drainFromAudio();
    void pumpTimers(std::uint32_t nowMs);
    bool queueParam(OutputEvents::Param::Kind kind, clap_id id, double value) noexcept;
    // audio side
    bool startProcessing() noexcept;
    void stopProcessing() noexcept;
    void sleepCheck(clap_process_status st, float peak, bool inputActive, std::uint32_t frames,
                    bool noteEnded) noexcept;
    bool pushNote_(const engine::notes::NoteEvent& e, NoteDialect d) noexcept;
    void heldOn(std::int32_t noteId) noexcept;
    void heldOff(std::int32_t noteId) noexcept;

    DsoRegistry* registry_ = nullptr;
    Dso* dso_ = nullptr;
    Role role_ = Role::Instrument;
    PluginInfo info_;
    HostInfo hostInfo_;
    clap_host_t host_ {};
    const clap_plugin_t* plugin_ = nullptr;
    const clap_plugin_params* paramsExt_ = nullptr;
    const clap_plugin_state* stateExt_ = nullptr;
    const clap_plugin_audio_ports* portsExt_ = nullptr;
    const clap_plugin_note_ports* notePortsExt_ = nullptr;
    const clap_plugin_latency* latencyExt_ = nullptr;
    const clap_plugin_tail* tailExt_ = nullptr;
    const clap_plugin_timer_support* timerExt_ = nullptr;
    const clap_plugin_render* renderExt_ = nullptr;
    const void* mainToken_ = nullptr;
    std::atomic<const void*> audioToken_ {nullptr};

    bool inited_ = false, activated_ = false;
    double sampleRate_ = 0.0;
    std::uint32_t maxFrames_ = engine::kBlockFrames;
    PortLayout ports_;
    NoteDialect dialect_ = NoteDialect::None;
    bool midiToo_ = false;
    std::int16_t notePort_ = 0;
    std::uint32_t latency_ = 0;

    std::vector<ParamInfo> params_;
    std::vector<double> values_;
    std::unordered_map<clap_id, std::size_t> paramIndex_;
    std::uint32_t paramsSerial_ = 0;

    struct Timer
    {
        clap_id id;
        std::uint32_t period, next;
    };
    std::vector<Timer> timers_;
    clap_id nextTimer_ = 1;

    // Cross-thread flags (host callbacks may come from any thread).
    std::atomic<bool> restartRequested_ {false}, callbackRequested_ {false}, processRequested_ {false};
    std::atomic<bool> rescanParams_ {false}, rescanNotePorts_ {false}, latencyChanged_ {false},
        tailChanged_ {true}, dirty_ {false}, remoteChanged_ {false}, redraw_ {false}, presetLoaded_ {false};
    std::atomic<clap_id> suggestedPage_ {CLAP_INVALID_ID};
    std::string presetError_;
    mutable std::atomic<std::uint64_t> hostViolations_ {0}, pluginViolations_ {0};
    std::atomic<std::uint64_t> processErrors_ {0};
    bool restarting_ = false;
    std::uint32_t restarts_ = 0;

    // Main ↔ audio.
    std::atomic<std::uint8_t> audio_ {Detached}; // Idle once active
    std::atomic<bool> processing_ {false};
    base::rt::SpscQueue<OutputEvents::Param, 512> toAudio_;
    base::rt::SpscQueue<OutputEvents::Param, 512> fromAudio_;

    // Audio side (written by the audio thread only).
    InputEvents events_;
    OutputEvents out_;
    std::array<std::int32_t, 64> heldIds_ {};
    int held_ = 0;
    int voices_ = 0;         // notes started minus NOTE_END reported
    bool noteEnded_ = false; // a NOTE_END came since the last note on
    bool fadeIn_ = false;
    int quietBlocks_ = 0;
    std::int64_t quietFrames_ = 0;
    std::uint32_t tailFrames_ = 0;
    std::int64_t steadyTime_ = 0;
    std::uint64_t droppedNotes_ = 0;
    // Buffers of every port (activate() sizes them).
    std::vector<std::vector<float>> scratch_;
    std::vector<std::vector<float*>> inPtrs_, outPtrs_;
    std::vector<clap_audio_buffer_t> inBufs_, outBufs_;
};
} // namespace plugin::clap
