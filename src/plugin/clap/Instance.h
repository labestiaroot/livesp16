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
//            frames of quiet (never for INT32_MAX or more); SLEEP at once. A note, a parameter edit, a state or preset
//            load, request_process, the transport starting or (effects) a non-silent input wakes it (sp16plugins 11.5):
//            start_processing on the audio thread. A plug-in whose start_processing fails is not asked again
//            until it is activated again: silent, given no notes, its edits and requested flushes delivered by
//            params.flush on the audio thread (active, not processing); idle() logs it once.
//
// Detach     The block that lets go of the audio thread (restart, unmount) chokes the notes the plug-in holds, so a
//            note whose note-off is dropped while it is detached is not left held after attach(). A block that calls
//            into a plug-in that is not processing (start_processing, or the flush of one that cannot start) holds the
//            audio side for that call, so the main thread's detach waits for it. An instance destroyed or deactivated
//            while still processing (installed in an engine that is torn down) is stopped by that call, the calling
//            thread being its audio thread for it.
//
// Restart    request_restart (any thread), and the rescans that need it (audio ports, note ports, latency while
//            active): idle() detaches the audio side (a lock-free handshake: the next render fades the block out
//            and calls stop_processing), deactivates, re-queries ports / note dialect / latency / parameters,
//            re-activates and re-attaches (the first block fades in). An instance the audio thread is not using
//            detaches at once.
//
// Parameters The info list and a value cache (main thread). Host edits are queued to the audio thread as gesture
//            begin / value / end events (frame 0 of the next block); the plug-in's own output events update the
//            cache (no mirror instance). An instance that is not active is flushed on the main thread directly, and
//            so is its request_flush, by the next idle() (sp16plugins 6.7 / 10.3); its output values reach the cache.
//            The engine's automation (automate()) is the plug-in's value while it plays and reaches the cache, but it
//            is not an edit: the sequence plays it again, so it does not mark the state dirty. A save taken while it
//            plays records the value it left, as a plug-in's own clap.state does (the host cannot tell those apart).
//
// State      saveState() asks the plug-in for its clap.state (or writes params-v1 from the cache). Host edits still
//            queued for the audio thread are not in a plug-in's own state until the block (or flush) that takes them
//            has returned: the edits are counted (queued on the main thread, delivered by the audio thread after that
//            call), and a save taken while some are undelivered keeps the dirty flag, so the next autosave writes
//            them. An explicit save (SAVE, a user preset) uses saveSettledState(): it waits a bounded time for the
//            audio thread to deliver them, and if it does not (detached, nothing renders), a temporary inactive
//            instance of the plug-in takes the state and the undelivered values by a main-thread flush (as CLAP
//            allows for an inactive plug-in; PR #16's state editor) and its state is the one saved.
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
    bool setValue(clap_id id, double value) noexcept;
    bool editsPending() const noexcept { return toAudio_.sizeApprox() != 0; }
    std::uint32_t paramsChanged() const noexcept { return paramsSerial_; } // bumps on rescans and value changes
    // SSOT-03: the audio thread's immutable view of one parameter, copied out under inAudioCall_. refreshParams()
    // rebuilds params_/values_/paramIndex_ on the main thread and publishes a snapshot by an atomic pointer; the
    // audio thread (automate/modulate/flushInstead and the adapters' strip-mod paths) never reads those containers.
    // A superseded snapshot is freed only once no guarded read can be in flight, so the copy is always live.
    struct RtParamView
    {
        void* cookie = nullptr;
        double minValue = 0.0, maxValue = 1.0, defaultValue = 0.0;
        double value = 0.0; // the audio-side mirror of the value cache
        std::uint32_t flags = 0;
        bool readOnly() const noexcept; // CLAP_PARAM_IS_READONLY
        bool stepped() const noexcept;  // CLAP_PARAM_IS_STEPPED
    };
    // Audio thread: id's cookie, range, flags and mirrored value (false = unknown id, `out` untouched). No
    // allocation, no lock: a binary search over the published snapshot plus the copy above.
    bool rtParam(clap_id id, RtParamView& out) const noexcept;
    // Any thread: a queued host edit or a CLAP request_process / preset wake is waiting for the next process().
    bool wakePending() const noexcept
    {
        return processRequested_.load(std::memory_order_acquire) || editsPending();
    }
    // The plug-in's own values (params.get_value; the cache where it gives none), in params() order.
    void pluginValues(std::vector<double>& out) const;
    // After input the plug-in handled on the main thread (org.sixteen.screen/1, which reports nothing to the host):
    // every parameter whose own value now differs from `before` (pluginValues() taken before the input) is taken into
    // the cache, marks the state dirty and, when writable, goes to the plug-in as a value after any host edit of it
    // still queued (PR #16: a touch supersedes a queued encoder turn). The number taken in; 0 when `before` does not
    // match the parameter list.
    int adoptPluginValues(std::span<const double> before);

    // The plug-in's clap.state; for a plug-in without it but with clap.params, its writable parameters as the
    // params-v1 text of sp16plugins 7.2 (ParamsState.h), which loadState() applies in array order: before activation by
    // a main-thread flush, while active as edits to the audio thread (one with no parameter it still has changes
    // nothing). Clears the dirty flag unless host edits were still undelivered (State).
    base::Result<std::vector<std::byte>> saveState();
    // The state with every host edit queued so far in it (State): waits up to `waitMs` (clamped to kMaxSettleWaitMs)
    // for the audio thread to deliver the undelivered ones, else saves through a temporary inactive instance. Blocks
    // the calling (main) thread for at most `waitMs` plus that instance's creation; returns at once when nothing is
    // undelivered.
    static constexpr std::uint32_t kSettleWaitMs = 50; // ≈ 34 blocks of 64 frames at 44.1 kHz
    static constexpr std::uint32_t kMaxSettleWaitMs = 500;
    base::Result<std::vector<std::byte>> saveSettledState(std::uint32_t waitMs = kSettleWaitMs);
    // Host edits queued and not yet delivered by a process() or flush() that returned (State).
    bool editsUndelivered() const noexcept { return delivered_.load(std::memory_order_acquire) != queued_; }
    bool undeliveredOverflow() const noexcept { return undeliveredOverflow_; }
    base::Result<void> loadState(std::span<const std::byte> bytes);
    // preset-load: a preset the plug-in's preset-discovery declared (kind FILE: `location` is the file; PLUGIN: the
    // plug-in's own, location unused). Re-reads the parameters afterwards; marks the state dirty.
    base::Result<void> loadPreset(std::uint32_t kind, const std::string& location, const std::string& loadKey);
    bool canLoadPresets() const noexcept; // it has preset-load
    bool stateDirty() const noexcept { return dirty_.load(std::memory_order_acquire); }
    void clearDirty() noexcept { dirty_.store(false, std::memory_order_release); }

    // The render extension (false: the plug-in has none). Set before activate(): an instance in offline mode may
    // allocate in its audio-thread calls (CLAP's offline render), which APP_RT_CHECKS then allows for those calls.
    bool setOfflineRender(bool offline);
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
    const HostInfo& hostInfo() const noexcept { return hostInfo_; }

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
    // start_processing failed (until the next activation): silent, still takes its parameters.
    bool startRefused() const noexcept { return startFailed_.load(std::memory_order_acquire); }
    bool processingNow() const noexcept { return processing_.load(std::memory_order_relaxed); }
    // The engine stops running it for now (an FX slot's plug-in replaced by another scene's): stop_processing here,
    // on the audio thread, if it is processing; the next block that wakes it starts it again. Its queued edits wait.
    void stopNow() noexcept;
    // reset() of a processing plug-in, here on the audio thread (CLAP: active and processing): its buffers, voices and
    // tails cleared, its parameter values kept. Nothing when it is not processing.
    void resetNow() noexcept;
    std::uint64_t droppedEvents() const noexcept
    {
        return events_.dropped() + out_.dropped() + droppedNotes_ +
               droppedFromAudio_.load(std::memory_order_relaxed);
    }
    std::uint64_t droppedOutputEvents() const noexcept
    {
        return out_.dropped() + droppedFromAudio_.load(std::memory_order_relaxed);
    }

private:
    friend struct HostCallbacks;
    class MainThreadAudioGuard;
    enum AudioState : std::uint8_t { Idle, Running, DetachRequested, Detached };

    Instance() = default;
    void queryExtensions();
    base::Result<void> queryPorts();
    void queryNotePorts();
    void queryLatency();
    void refreshParams();
    // SSOT-03: rebuilds the audio-side snapshot from params_/values_ and publishes it (main thread).
    void publishSnapshot() noexcept;
    // SSOT-03: frees superseded snapshots once no guarded audio read can be in flight (main thread).
    void pruneRetiredSnapshots() noexcept;
    // Bounded spin wait for in-flight audio calls to exit during teardown/deactivate (false = timed out).
    bool waitForAudioQuiesce() noexcept;
    // SSOT-03: values_[k] = v and the audio-side mirror of it in one place (main thread).
    void cacheValueAt(std::size_t k, double v) noexcept;
    base::Result<std::vector<std::byte>> saveParamsState();
    // state.save; `delivered` = the edits delivered before it was called (an edit delivered during it may or may not
    // be in it).
    base::Result<std::vector<std::byte>> saveClapState(std::uint64_t& delivered);
    base::Result<std::vector<std::byte>> saveThroughCopy(std::span<const std::byte> live, std::uint64_t delivered);
    base::Result<void> loadParamsState(std::span<const std::byte> bytes);
    void checkMain(const char* what) const noexcept;
    void checkAudio(const char* what) const noexcept;
    bool detachForMainThread() noexcept; // true when the audio side is detached (may need further idle() calls)
    void advanceRestart();
    void drainFromAudio();
    void drainPresetError();
    void pumpTimers(std::uint32_t nowMs);
    bool queueParam(OutputEvents::Param::Kind kind, clap_id id, double value) noexcept;
    void flushInactive(const InputEvents& in); // params.flush on the main thread (not active); its values cached
    void resumeGestures(std::uint64_t delivered) noexcept; // after a restart's activate (gestures_)
    // audio side
    bool startProcessing() noexcept; // claimed (Running): start_processing; false = refused (startFailed_)
    void stopProcessing() noexcept;
    void letGo() noexcept;        // Running → Idle, or Detached when a detach was asked meanwhile
    void flushInstead() noexcept; // claimed: the edits and flush requests of a plug-in that cannot process
    void dropEvents() noexcept;   // a block that does not reach the plug-in: its notes are not delivered, none held
    void sleepCheck(clap_process_status st, float peak, bool inputActive, std::uint32_t frames,
                    bool noteEnded) noexcept;
    bool pushNote_(const engine::notes::NoteEvent& e, NoteDialect d) noexcept;
    void heldOn(std::int32_t noteId) noexcept;
    void heldOff(std::int32_t noteId) noexcept;

    DsoRegistry* registry_ = nullptr;
    std::shared_ptr<Dso> dso_;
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
    std::atomic<bool> offline_ {false}; // clap.render set to offline before activation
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

    // SSOT-03: the immutable audio-side parameter table. Built by refreshParams on the main thread, published by
    // an atomic pointer (release), read by the audio thread's rtParam() under inAudioCall_ (acquire). A superseded
    // snapshot waits in retiredSnapshots_ until the audio side is observed out of every such read — so nothing
    // the audio thread touches is ever cleared or freed under it, and destruction frees what remains (no leak).
    struct ParamSnapshot
    {
        struct Entry // plain data: rtParam copies it out under the guard, so no pointer outlives the guard
        {
            clap_id id = 0;
            void* cookie = nullptr;
            double minValue = 0.0, maxValue = 1.0, defaultValue = 0.0;
            std::uint32_t flags = 0;
        };
        std::vector<Entry> entries;                    // params() order: entries[k] mirrors values_[k]
        std::unique_ptr<std::atomic<double>[]> values; // the audio-side value mirror (index k ↔ values_[k])
        std::vector<std::uint32_t> order;              // entry indices sorted by id (rtParam's binary search)
    };
    std::unique_ptr<ParamSnapshot> snapshot_;                  // current (main thread owns it)
    std::atomic<const ParamSnapshot*> snapshotPub_ {nullptr};  // published to the audio thread
    std::vector<std::unique_ptr<ParamSnapshot>> retiredSnapshots_; // superseded, freed once quiesced

    struct Timer
    {
        clap_id id;
        std::uint32_t period, next;
    };
    std::vector<Timer> timers_;
    clap_id nextTimer_ = 1;

    // Cross-thread flags (host callbacks may come from any thread).
    std::atomic<bool> restartRequested_ {false}, callbackRequested_ {false}, processRequested_ {false};
    std::atomic<bool> flushRequested_ {false}; // request_flush: an inactive instance is flushed by idle()
    std::atomic<bool> rescanParams_ {false}, rescanNotePorts_ {false}, latencyChanged_ {false},
        tailChanged_ {true}, dirty_ {false}, remoteChanged_ {false}, redraw_ {false}, presetLoaded_ {false};
    std::atomic<bool> pluginEdited_ = false; // the plug-in's output events changed a value (audio → main)
    std::atomic<bool> startFailed_ = false;  // start_processing failed since the last activate (audio → main)
    bool startFailLogged_ = false;
    std::atomic<clap_id> suggestedPage_ {CLAP_INVALID_ID};
    std::string presetError_;
    std::array<char, 256> presetErrorBuf_ {};
    std::atomic<std::uint8_t> presetErrorState_ {0}; // 0=empty, 1=writing, 2=ready (lock-free off-main-thread slot)
    mutable std::atomic<std::uint64_t> hostViolations_ {0}, pluginViolations_ {0};
    std::atomic<std::uint64_t> processErrors_ {0};
    bool restarting_ = false;
    std::uint32_t restarts_ = 0;

    // Main ↔ audio.
    std::atomic<std::uint8_t> audio_ {Detached}; // Idle once active
    std::atomic<bool> processing_ {false};
    // Active audio-side calls: process()/stopNow()/resetNow() plus rtParam()'s copy-out (SSOT-03) — the main
    // thread's deactivate()/destruction wait and the retired-snapshot prune key on this counter.
    mutable std::atomic<std::uint32_t> inAudioCall_ {0};
    base::rt::SpscQueue<OutputEvents::Param, 512> toAudio_;
    base::rt::SpscQueue<OutputEvents::Param, 512> fromAudio_;
    // Delivery of host edits (State): events pushed to toAudio_ (main) / taken by a process() or flush() that has
    // returned (audio; toAudio_ is FIFO, so the first `delivered_` pushed are the delivered ones). The values pushed
    // and not known delivered, in order, for saveThroughCopy (main; reserved at creation, pruned as they go).
    struct Queued
    {
        std::uint64_t seq; // queued_ after its push
        clap_id id;
        double value;
    };
    std::uint64_t queued_ = 0;
    std::atomic<std::uint64_t> delivered_ {0};
    std::vector<Queued> undelivered_;
    bool undeliveredOverflow_ = false;
    // Host gestures begun and not ended yet (main): the parameter and the queued_ of its GESTURE_BEGIN. A restart
    // deactivates the plug-in, which forgets them (CLAP pairs gestures within an activation): one whose begin it had
    // taken is begun again once it is active again, so its end is not unmatched.
    std::vector<Queued> gestures_;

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
    std::atomic<std::uint64_t> droppedFromAudio_ {0}; // fromAudio_ drops (PR-F0)
    // Buffers of every port (activate() sizes them).
    std::vector<std::vector<float>> scratch_;
    std::vector<std::vector<float*>> inPtrs_, outPtrs_;
    std::vector<clap_audio_buffer_t> inBufs_, outBufs_;
};
} // namespace plugin::clap
