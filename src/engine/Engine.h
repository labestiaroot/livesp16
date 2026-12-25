// The engine (plan §5.1): every stage of the block in its fixed order, behind a period adapter.
//
//   process(io)       the device callback (audio thread): any period 1…kMaxPeriod frames, cut into 64-frame engine
//                     blocks. Inputs are one block late (a block reads the 64 input frames the device delivered before
//                     it: the latency the sampler compensates, SMP-027); outputs have no extra latency when the period
//                     is a multiple of 64, otherwise the remainder of a block waits for the next callback.
//   processBlock()    one engine block, steps 1–14 (one function per step in Engine.cpp):
//      1 drain        the bridge's messages and swaps (drainHook; engine/bridge wires it)
//      2 inputs       BlockBuffers::inputs ← the previous device block; SamplingStage::input (limiter, meters,
//                     the monitored input)
//      3 MIDI in      midi_rt::MidiStage::processIn (Appendix A.3: notes, CCs, scene select, Start / Stop / SPP,
//                     the clock follower's ticks)
//      4 sync         the transport's correction hook (MIDI clock follower / PRO DJ LINK beat grid), run by step 5
//      5 transport    TransportStage; ChainPlayer / Arranger; ScenePatternSwitcher (PATTERN QUANTIZE)
//      6 producers    Ribbon REPEAT quantising pad presses, live sampling boundaries, Sequencer, PerfStage
//                     (ratchets), Ribbon REPEAT hits, live pads →
//                     NoteRouter::process (choke, mute, scale, transpose → the sources)
//      7 modulation   LFO, MotionPlayer, Ribbon contributions, the FX step locks, ModMatrix::applyBlock
//      8 MIDI out     midi_rt::MidiStage::processOut (Appendix A.4: MIDI / AS-1 tracks, bank / program, clock out)
//      9 tracks       FxSlotBank::beginBlock + hooks; TrackSlots (source → FX1 → FX2 → strip), fork-join
//     10 send         Mixer::processSend
//     11 master       the input monitor, the metronome click (aux), Mixer::processMaster
//     12 outputs      OutputRouterStage::process (MAIN, OUT 3-4/5-6/7-8, PHONES / cue)
//     13 taps         OutputRouterStage::output (trim, mute-all), SamplingStage::capture (ring)
//     14 publish      events (EngineEvent queue), feeds (later)
//
// Threads: the constructor, prepare() and the stage set-up on the message thread before the audio starts; process()
// on the audio thread; the fork-join helper (optional) runs ForkJoin::workerLoop() on its own thread.
#pragma once

#include "base/rt/CaptureHub.h"
#include "base/rt/SeqLock.h"
#include "base/rt/SpscQueue.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/DspBudgetGovernor.h"
#include "engine/EngineEvent.h"
#include "engine/RtFlightRecorder.h"
#include "engine/Topology.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxPlugin.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/fx/XyFx.h"
#include "engine/midi_rt/MidiStage.h"
#include "engine/mix/Mixer.h"
#include "engine/mix/OutputRouterStage.h"
#include "engine/mix/TrackSlot.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/mod/Ribbon.h"
#include "engine/mod/StripPluginMod.h"
#include "engine/notes/NoteRouter.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/Arranger.h"
#include "engine/seq/ChainPlayer.h"
#include "engine/seq/PerfStage.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/seq/Sequencer.h"
#include "engine/sources/SourceBank.h"
#include "engine/taps/SamplingStage.h"
#include "engine/transport/TransportStage.h"
#include "engine/voice/GlobalVoicePool.h"
#include "engine/voice/PreviewVoice.h"
#include "engine/voice/SlicePadLocks.h"
#include "engine/voice/stretch/StretcherBank.h"
#include "model/InputCodes.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>

namespace engine
{
// One device callback's buffers: logical channels only (the app maps the device's physical channels).
//   in[c]   engine input channel c (model/InputCodes.h order), null = absent; numIn ≤ kMaxInputs
//   out[c]  logical output channel c = OutPort c / 2, side c % 2 (Topology.h order), null = not present
struct AudioIO
{
    const float* const* in = nullptr;
    int numIn = 0;
    float* const* out = nullptr;
    int numOut = 0;
    int frames = 0;
    // The MIDI time anchor (plan §9.1): the callback's monotonic time (0 = none: synthetic time, offline renders and
    // tests) and the frames until the period's first output frame is heard (0 = unknown: two periods).
    std::int64_t timeNs = 0;
    int outputLatencyFrames = 0;
};

// The engine's events to the message thread (lossless as long as the UI drains them; a full queue counts drops).
class EventQueue final : public EventSink
{
public:
    static constexpr std::size_t kCapacity = 1024;
    bool pushEvent(const EngineEvent& e) noexcept override
    {
        if (queue_.push(e))
            return true;
        ++dropped_;
        return false;
    }
    bool pop(EngineEvent& e) noexcept { return queue_.pop(e); } // message thread
    std::uint64_t dropped() const noexcept { return dropped_; }

private:
    base::rt::SpscQueue<EngineEvent, kCapacity> queue_;
    std::uint64_t dropped_ = 0;
};

struct EngineConfig
{
    static constexpr bool defaultMeasureBlockCycles() noexcept
    {
#if defined(APP_PLATFORM_headless) || ! defined(NDEBUG) || defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
        return false;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
        return false;
#else
        return true;
#endif
#else
        return true;
#endif
    }

    double sampleRate = base::kEngineRate;
    AudioTopology topology{};
    // D7: AllTypes pre-allocates every FX type in every slot (tests, goldens, the desktop); OnDemand holds the live,
    // the fading and one prefetched instance per slot (the unit) — the bridge then makes the instances (collect()).
    ::fx::Instances fxInstances = ::fx::Instances::AllTypes;
    // Measure real wall-clock duration of processBlock() via base::os::monotonicNs() for DspBudgetGovernor
    // (1 ns ≈ 1 cycle at 996 MHz). Enabled by default only on real-hardware Release builds without ASan/TSan;
    // disabled by default on headless/QEMU/Debug/Sanitizer builds (tests opt in via setMeasureBlockCycles(true)).
    bool measureBlockCycles = defaultMeasureBlockCycles();
    double measuredCyclesScale = 1.0;
};

namespace detail
{
constexpr std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> filledTrackGrid(std::int8_t v) noexcept
{
    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> grid{};
    for (auto& row : grid)
        row.fill(v);
    return grid;
}
} // namespace detail

// What the UI shows of the engine (meters, play positions, transport), published once per device period through a
// SeqLock (wait-free for the audio thread; the UI's load() retries over a concurrent store). Peaks are the max |x|
// over the period's blocks (tracks post-fader, the send return, the master after the limiter; mix::MeterBlock order),
// clip bit m = meter m reached 1.0 in the period.
struct UiFeed
{
    float peak[mix::kMeters][2]{};
    std::uint32_t clip = 0;
    float headphonePeak[2]{}; // post-cue/monitor/headphoneVolume stereo peak from OutputRouterStage
    bool headphoneClip = false;
    std::array<float, kTracks> position{}; // play position 0–1 of each track's sample voice, −1 idle
    double ppq = 0.0;                      // the transport's position (the render's)
    double heardPpq = 0.0;                 // the position being heard (ppq less the output latency): the playhead
    double patternStartPpq = 0.0;          // where the current pattern's pass started (its step 1)
    double focusedTrackOriginPpq = 0.0;    // focused rack/track own-grid loop origin PPQ (PR-B6A)
    float bpm = 0.0f;                      // the stored tempo
    bool playing = false;
    std::uint8_t scene = 0, pattern = 0;                // current scene / pattern (0-based)
    std::int8_t pendingScene = -1, pendingPattern = -1; // the switch the switcher has queued (−1 none)
    std::int16_t arrangerRow = -1;                      // the arrangement row the song plays (−1 none, ARR-007)
    std::uint8_t arrangerRemaining = 0;                 // passes left in it, the current one included
    std::uint64_t blocks = 0;                           // engine blocks since prepare
    std::uint32_t transportSeq = 0;                     // monotonic counter bumped on bridge transport/scene commands
    float afsOver = 0.0f;        // the analog filter's drive output peak, held (OVER ≥ afs::kOverThreshold)
    std::int32_t afsLatency = 0; // the loop's measured latency in frames (0 none, −1 failed)
    std::uint32_t afsPings = 0;  // measurements finished so far
    bool afsLoop = false;        // the send and the return ports are there (else the filter passes through)
    bool afsLooping = false;     // ACTIVE and the loop in use
    fxbank::FxMeterFeed fx{};    // the metered FX slot's peaks and telemetry (the effect panel's visual)
    mod::FocusedModFeed focusedMod{};
    std::uint8_t syncSource = 0;   // midi_rt::SyncSource
    float syncBpm = 0.0f;          // the followed tempo shown (0 = INTERNAL, or none yet)
    bool syncLost = false;         // the followed source is lost now (the transport keeps its tempo)
    std::int32_t periodFrames = 0; // the device's period (the audio input's latency estimate)
    std::int32_t leadFrames = 0;   // frames from render to heard (the output latency; 0 = unknown)
    float nudgeOffsetMs = 0.0f;    // external sync nudge phase offset in ms (0 when centered or internal)
    std::uint16_t activeScenesMask = 0;
    std::uint16_t activeRacksMask = 0;
    std::uint16_t playingRacksMask = 0;
    std::uint16_t sleepingRacksMask{0};
    std::uint8_t busSleepMask{0}; // bit 0 = master Sleep, bit 1 = sendA Sleep, bit 2 = sendB Sleep
    std::uint16_t sceneTriggeredMask = 0;
    std::uint16_t activeVoices = 0;
    std::uint16_t activeChains = 0;
    float rackPeak[base::kRacks][2]{};
    float rackGrDb[base::kRacks]{};
    std::uint16_t rackClip = 0;
    std::uint8_t focusedRack = 0;
    bool dspHigh = false;
    float dspLoad = 0.0f;
    std::uint32_t onDemandBytes = 0;        // shared FxSlotBank OnDemand + XyFx hybrid bytes (ADR-DSP-LIFECYCLE §6.3)
    bool xyFxActive = false;                // XY FX running or engaged (PR-HF4)
    std::uint64_t voiceDroppedEvents = 0;   // SSOT-05: the 64-lane pool's voice event-queue drops (droppedVoiceEvents)
    std::uint64_t stretchLaneFallbacks = 0; // SSOT-05: MASTER TEMPO notes that fell back to RESAMPLE (no lane)
    std::uint32_t muteLatchCommitSeq = 0;
    std::uint16_t muteLatchCommittedRackMask = 0;
    std::array<std::uint16_t, base::kRacks> muteLatchCommittedTrackMask{};
};
static_assert(std::is_trivially_copyable_v<UiFeed>);

// Cold snapshot of per-rack/track active & queued patterns plus sparse FX chain assignments, published via its own
// SeqLock only when switcher or FX map generation changes (0 ns steady-state overhead in publishFeed()).
struct PatternFxMapFeed
{
    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> activeTrackPattern = detail::filledTrackGrid(0);
    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> queuedTrackPattern = detail::filledTrackGrid(-1);
    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap = detail::filledTrackGrid(-1);
};
static_assert(std::is_trivially_copyable_v<PatternFxMapFeed>);

class Engine
{
public:
    static constexpr int kMaxPeriod = 4096;
    static constexpr int kInputs = model::input::kMaxInputs;
    static constexpr int kOutputs = 2 * kPorts;
    using DrainHook = void (*)(void* user, Engine&) noexcept;

    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // ---- message thread ----
    void prepare(const EngineConfig& config); // builds and prepares every stage (allocates)
    void setDrainHook(DrainHook hook, void* user) noexcept
    {
        drain_ = hook;
        drainUser_ = user;
    }
    void setForkJoin(parallel::ForkJoin* fj) noexcept { slots_.setForkJoin(fj); } // null = single-threaded
    double sampleRate() const noexcept { return config_.sampleRate; }

    // ---- audio thread ----
    void process(const AudioIO& io) noexcept;
    void processBlock() noexcept; // one engine block (process() calls it; tests may drive it directly)

    // ---- the stages (set-up and the bridge's typed setters run against these; tests inspect them) ----
    transport::TransportStage& transport() noexcept { return transport_; }
    seq::ScenePatternSwitcher& switcher() noexcept { return switcher_; }
    seq::ChainPlayer& chain() noexcept { return chain_; }
    seq::Arranger& arranger() noexcept { return arranger_; }
    seq::Sequencer& sequencer() noexcept { return sequencer_; }
    seq::PerfStage& perf() noexcept { return perf_; }
    notes::NoteRouter& router() noexcept { return router_; }
    sources::SourceBank& sources() noexcept { return sources_; }
    mod::ModMatrix& matrix() noexcept { return matrix_; }
    mod::LfoStage& lfos() noexcept { return lfos_; }
    mod::MotionPlayer& motion() noexcept { return motion_; }
    mod::Ribbon& ribbon() noexcept { return ribbon_; }
    mod::StripPlugModBus& stripModBus() noexcept { return stripModBus_; }
    const mod::StripPlugModBus& stripModBus() const noexcept { return stripModBus_; }
    afs::AnalogFilterSlot& analogFilter() noexcept { return afs_; }
    fxbank::FxSlotBank& fx() noexcept { return fx_; }
    const fxbank::FxSlotBank& fx() const noexcept { return fx_; }
    fxbank::XyFx& xyFx() noexcept { return xyFx_; }
    const fxbank::XyFx& xyFx() const noexcept { return xyFx_; }
    void setXyAvailableOutputs(std::uint16_t mask) noexcept
    {
        xyAvailableOutputs_.store(mask, std::memory_order_relaxed);
    }
    fxbank::SpectrumTap& spectrumTap() noexcept { return fx_.spectrumTap(); }
    const fxbank::SpectrumTap& spectrumTap() const noexcept { return fx_.spectrumTap(); }
    fxbank::SidechainGraph& sidechainGraph() noexcept { return *sidechainGraph_; }
    const fxbank::SidechainGraph& sidechainGraph() const noexcept { return *sidechainGraph_; }
    DspBudgetGovernor& dspGovernor() noexcept { return governor_; }
    const DspBudgetGovernor& dspGovernor() const noexcept { return governor_; }
    RtFlightRecorder& flightRecorder() noexcept { return *flightRecorder_; }
    const RtFlightRecorder& flightRecorder() const noexcept { return *flightRecorder_; }
    void recordFlightEvent(const RtFlightEvent& ev) noexcept { flightRecorder_->record(ev); }
    std::size_t snapshotFlightRecorder(std::span<RtFlightEvent> out) const noexcept
    {
        return flightRecorder_->snapshot(out);
    }
    std::size_t drainFlightRecorder(std::span<RtFlightEvent> out) noexcept { return flightRecorder_->drain(out); }
    void setMeasureBlockCycles(bool on, double scale = 1.0) noexcept;
    bool measureBlockCycles() const noexcept { return measureBlockCycles_; }
    double lastMeasuredBlockCycles() const noexcept { return lastMeasuredBlockCycles_; }
    double lastMeasuredWallRatio() const noexcept { return lastMeasuredWallRatio_; }
    voice::stretch::StretcherBank& stretchBank() noexcept { return stretch_; }
    mix::Mixer& mixer() noexcept { return mixer_; }
    mix::TrackSlots& tracks() noexcept { return slots_; }
    mix::OutputRouterStage& outputs() noexcept { return outputs_; }
    taps::SamplingStage& sampling() noexcept { return sampling_; }
    voice::GlobalVoicePool& voicePool() noexcept { return voicePool_; }
    const voice::GlobalVoicePool& voicePool() const noexcept { return voicePool_; }
    voice::PreviewVoice& preview() noexcept { return preview_; }
    void setPreviewPhonesOnly(bool on) noexcept { previewPhonesOnly_ = on; }
    bool previewPhonesOnly() const noexcept { return previewPhonesOnly_; }
    void setMetronomePhonesOnly(bool on) noexcept
    {
        metronomePhonesOnly_ = on;
        metronomeMonitor_ = on ? 2 : 0;
    }
    bool metronomePhonesOnly() const noexcept { return metronomePhonesOnly_; }
    void setMetronomeMonitor(int mode) noexcept
    {
        metronomeMonitor_ = mode < 0 ? 0 : mode;
        metronomePhonesOnly_ = (metronomeMonitor_ == 2);
    }
    int metronomeMonitor() const noexcept { return metronomeMonitor_; }
    midi_rt::MidiStage& midi() noexcept { return midi_; }
    const midi_rt::MidiStage& midi() const noexcept { return midi_; }
    EventQueue& events() noexcept { return events_; }
    const BlockBuffers& buffers() const noexcept { return *b_; }
    const BlockContext& context() const noexcept { return ctx_; }
    std::uint64_t blocks() const noexcept { return ctx_.blockIndex; }
    std::uint64_t blockIndex() const noexcept { return blockIndexAtomic_.load(std::memory_order_acquire); }

    // ---- the scene mirror (audio thread; the bridge calls these) ----
    // Copies the image into the per-scene tables; the current scene's single-scene stages follow at once.
    void installScene(const scene::SceneImage& image) noexcept;
    // Applies scene `s`'s tables to the single-scene stages (sample, playback, envelope, FX, routing scene). The
    // engine calls it at a scene switch; installScene calls it for the current scene.
    void activateScene(int s) noexcept;
    void setFocusedRack(int rack) noexcept;
    int focusedRack() const noexcept { return router_.focusedRack(); }
    void setFocusedTrack(int track) noexcept
    {
        focusedTrack_.store(static_cast<std::uint8_t>(track & (kTracks - 1)), std::memory_order_relaxed);
    }
    int focusedTrack() const noexcept { return static_cast<int>(focusedTrack_.load(std::memory_order_relaxed)); }
    std::uint16_t emitRacksMask() const noexcept { return emitRacksMask_; }
    std::uint16_t sleepingRacksMask() const noexcept { return sleepingRacks_; }
    std::uint16_t sleepingTracksMask(int rack) const noexcept
    {
        return (rack >= 0 && rack < kScenes) ? sleepingTracks_[static_cast<std::size_t>(rack)] : 0xFFFFu;
    }
    dsp::DspLifecycleState trackLifecycleState(int rack, int track) const noexcept
    {
        if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
            return dsp::DspLifecycleState::Off;
        const auto ri = static_cast<std::size_t>(rack);
        const auto ti = static_cast<std::size_t>(track);
        if (((sleepingTracks_[ri] >> track) & 1u) != 0)
            return dsp::DspLifecycleState::Sleeping;
        if (idleBlocks_[ri][ti] > 0)
            return dsp::DspLifecycleState::Draining;
        return dsp::DspLifecycleState::Active;
    }
    dsp::DspLifecycleState rackLifecycleState(int rack) const noexcept
    {
        if (rack < 0 || rack >= kScenes)
            return dsp::DspLifecycleState::Off;
        const auto bit = static_cast<std::uint16_t>(1u << rack);
        if ((mutedClearedRacks_ & bit) != 0)
            return dsp::DspLifecycleState::MutedBypassed;
        if ((sleepingRacks_ & bit) != 0)
            return dsp::DspLifecycleState::Sleeping;
        return dsp::DspLifecycleState::Active;
    }
    int currentScene() const noexcept { return b_->timing.scene; }
    // Live edits of the mirror (scene s, track t): applied to the stage when s is current.
    // setSample adopts one reference of `buffer` (the poster retained it) and releases the one it held (RT-safe: the
    // pool frees at refs 0, never the audio thread); the engine's destructor releases what is left.
    void setSample(int s, int t, const voice::SampleBuffer* buffer) noexcept;
    void setPlayback(int s, int t, const voice::PlaybackParams& p) noexcept;
    void setPlaybackField(int s, int t, voice::PlaybackField f, float value) noexcept;
    void setEnvelope(int s, int t, const mod::AmpEnvParams& p) noexcept;
    // The PLUGIN instrument of (scene s, track t) (null = none; owned by the bridge, which retires the one replaced).
    void setInstrument(int s, int t, sources::InstrumentSource* inst) noexcept;
    sources::InstrumentSource* instrument(int s, int t) const noexcept
    {
        return instruments_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    // The PLUGIN effect of (scene s, FX slot) (null = none; owned by the bridge, which retires the one replaced). The
    // current scene's runs in the FX bank (FxSlotBank::setPlugin: the one it replaces there lets go at once).
    bool setFxPlugin(int s, int slot, fxbank::FxPlugin* node) noexcept;
    fxbank::FxPlugin* fxPlugin(int s, int slot) const noexcept;
    void clearFxPlugins() noexcept; // message thread, the engine stopped (the bridge's teardown): nothing is called
    // The slice table of (scene s, track t) (null = the default grid; owned by the bridge, which retires it).
    void setSliceMap(int s, int t, const voice::SliceMap* map) noexcept;
    const voice::SliceMap* sliceMap(int s, int t) const noexcept
    {
        return sliceMaps_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    const voice::PlaybackParams& playback(int s, int t) const noexcept { return playback_.at(s, t); }
    const mod::AmpEnvParams& envelope(int s, int t) const noexcept
    {
        return env_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    const voice::SampleBuffer* sample(int s, int t) const noexcept
    {
        return samples_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    const fxbank::FxSlotState& fxScene(int s) const noexcept
    {
        return fxScenes_[static_cast<std::size_t>(s & (kScenes - 1))];
    }
    // FX edits of scene s: the scene's snapshot follows, the bank too when s is current (FX-004: FX are per scene).
    void setFxType(int s, int slot, int type) noexcept;
    void setFxBypass(int s, int slot, bool on) noexcept;
    void setFxKnob(int s, int slot, int type, int k, float v01) noexcept;
    void setFxOption(int s, int slot, int type, int which, int v) noexcept;
    void setFxSidechain(int s, int slot, model::SidechainSource src) noexcept;
    void setFxMode(int s, int mode) noexcept;
    // project.ribbon.pitchBottom / Top (cents): the ribbon takes both at once.
    void setRibbonPitch(bool top, int cents) noexcept
    {
        (top ? ribbonTop_ : ribbonBottom_) = cents;
        ribbon_.setPitchRange(ribbonBottom_, ribbonTop_);
    }

    // Plans installed with the chain / arrangement (bridge swaps; null = none).
    void setChainPlan(const seq::ChainPlan* p) noexcept { chainPlan_ = p; }
    void setArrangementPlan(const seq::ArrangementPlan* p) noexcept
    {
        arrangementPlan_ = p;
        arranger_.install(p);
    }

    // ---- live recording (audio thread) ----
    // Frames from the current block's start back to the frame that was being heard at monotonic time `timeNs` (0 =
    // now): the device clock's anchor (the MIDI stage's AudioClock) and its lead, the output latency. 0 without a
    // device clock (tests, offline renders); at most kMaxHeardLag back.
    static constexpr int kMaxHeardLag = 44100;
    int heardOffset(std::int64_t timeNs) const noexcept;

    // ---- the UI feed (any thread) ----
    UiFeed uiFeed() const noexcept { return feed_.load(); }
    PatternFxMapFeed patternFxMapFeed() const noexcept { return mapFeed_.load(); }

    // ---- the input tap (AUDIO INPUT BPM: domain/InputBpm; AUDIO IN sync: app/AudioBeatSync) ----
    // AUDIO IN SOURCE (an input code, model/InputCodes.h; UTILITY › SYNC, not the sampler's SOURCE; a mono code is
    // heard on both sides, code 3 means LINE IN; silence while its channels are missing), one engine block at a
    // time, written by the audio thread while anyone uses it (any thread; every acquire is released once).
    // kInputTapFrames long. inputTapOrigin(): the engine frame of tap frame 0 (tap frame f was processed in the
    // block that rendered frame f + origin), published before the head; it changes when the tap starts again.
    static constexpr int kInputTapFrames = 65536; // ≈ 1.5 s at 44.1 kHz
    void acquireInputTap() noexcept { inputTapUsers_.fetch_add(1, std::memory_order_relaxed); }
    void releaseInputTap() noexcept { inputTapUsers_.fetch_sub(1, std::memory_order_relaxed); }
    bool inputTapOn() const noexcept { return inputTapUsers_.load(std::memory_order_relaxed) > 0; }
    void setInputTapSource(int code) noexcept { inputTapSource_.store(code, std::memory_order_relaxed); }
    int inputTapSource() const noexcept { return inputTapSource_.load(std::memory_order_relaxed); }
    const base::capture::CaptureRing& inputTap() const noexcept { return *inputTap_; }
    std::int64_t inputTapOrigin() const noexcept { return inputTapOrigin_.load(std::memory_order_acquire); }

private:
    void accumulateFeed() noexcept; // end of every block
    void publishFeed() noexcept;    // end of every process()
    base::rt::SeqLock<UiFeed> feed_{};
    UiFeed feedAcc_{};
    base::rt::SeqLock<PatternFxMapFeed> mapFeed_{};
    PatternFxMapFeed mapFeedAcc_{};
    std::uint32_t lastSwitcherMapGen_ = 0;
    std::uint32_t lastFxMapGen_ = 0;
    std::unique_ptr<base::capture::CaptureRing> inputTap_;
    std::atomic<int> inputTapUsers_{0};
    std::atomic<int> inputTapSource_{0}; // LINE IN
    std::atomic<std::int64_t> inputTapOrigin_{0};
    std::array<float, kBlockFrames> silence_{};
    void stepDrain() noexcept;
    void stepInputs() noexcept;
    void stepMidiIn() noexcept;
    void stepTransport() noexcept;
    void stepProducers() noexcept;
    void stepModulation() noexcept;
    void stepMidiOut() noexcept;
    void stepTracks() noexcept;
    bool canFastIdleMultiRack(std::uint16_t keepAliveRacks, bool mixerSettling) const noexcept;
    void stepSend() noexcept;
    void stepMaster() noexcept;
    void stepOutputs() noexcept;
    void stepTaps() noexcept;
    void updateDspGovernor(double measuredCycles, double measuredWallRatio) noexcept;
    ::fx::ProcessContext fxContext() const noexcept;
    fxbank::RackBlockMasks fxRackMasks() const noexcept;

    EngineConfig config_{};
    DrainHook drain_ = nullptr;
    void* drainUser_ = nullptr;

    // Stages (declaration order = construction order; the router and the sinks before their users).
    transport::TransportStage transport_;
    seq::ScenePatternSwitcher switcher_;
    seq::ChainPlayer chain_;
    seq::Arranger arranger_;
    seq::Sequencer sequencer_;
    seq::PerfStage perf_;
    sources::SourceBank sources_;
    mix::Mixer mixer_;
    notes::NoteRouter router_;
    mod::ModMatrix matrix_;
    mod::LfoStage lfos_;
    mod::TrackModSink modSink_;
    mod::MotionPlayer motion_;
    mod::Ribbon ribbon_;
    std::unique_ptr<mod::StripPlugModBus> stripModBusStore_;
    mod::StripPlugModBus& stripModBus_;
    fxbank::FxSlotBank fx_;
    fxbank::XyFx xyFx_;
    std::atomic<std::uint16_t> xyAvailableOutputs_{1};
    mix::Hooks hooks_{};
    afs::AnalogFilterSlot afs_;
    std::array<afs::AfsConfig, kScenes> afsScenes_{};
    struct RackAfsHook final : mix::BusInsert
    {
        afs::AnalogFilterSlot* afs = nullptr;
        mix::BusInsert* inner = nullptr;
        int rack = 0;
        void process(float* l, float* r) noexcept override
        {
            afs->processRack(rack, false, l, r);
            if (inner != nullptr)
                inner->process(l, r);
            afs->processRack(rack, true, l, r);
        }
    };
    std::array<RackAfsHook, kRackBuses> rackAfsHooks_{};
    bool filterSendPort_ = false; // this period's device has the FilterSend output
    mix::TrackSlots slots_;
    mix::OutputRouterStage outputs_;
    taps::SamplingStage sampling_;
    voice::PreviewVoice preview_; // the BROWSE preview (LIB-011), added into aux before the click
    EventQueue events_;
    midi_rt::MidiStage midi_;
    std::int64_t framesOut_ = 0; // engine frames handed to the device (the MIDI anchor's frame)
    const seq::ChainPlan* chainPlan_ = nullptr;
    const seq::ArrangementPlan* arrangementPlan_ = nullptr;

    // The per-scene tables of the single-scene stages (the rest keep their own per-scene tables).
    voice::PlaybackParamBlock playback_;
    std::array<std::array<mod::AmpEnvParams, kTracks>, kScenes> env_{};
    std::array<std::array<const voice::SampleBuffer*, kTracks>, kScenes> samples_{};
    std::array<std::array<const voice::SliceMap*, kTracks>, kScenes> sliceMaps_{};
    std::array<std::array<sources::InstrumentSource*, kTracks>, kScenes> instruments_{};
    std::array<std::array<fxbank::FxPlugin*, fxbank::kFxSlots>, kScenes> fxPlugins_{};
    voice::SlicePadLocks slicePads_;
    voice::stretch::StretcherBank stretch_;
    voice::GlobalVoicePool voicePool_;
    std::array<std::array<std::uint8_t, kTracks>, kScenes> idleBlocks_{};
    std::array<std::uint16_t, kScenes> sleepingTracks_{};
    std::uint16_t sleepingRacks_ = 0;
    std::uint32_t lastMixerGatesRev_ = 0;
    bool fxHooksDirty_ = true;
    std::array<std::uint16_t, kScenes> lastAudibleTracksMask_{};
    std::uint16_t lastAudibleRackMask_ = 0xFFFFu;
    std::uint16_t emitRacksMask_ = 0xFFFFu;
    std::uint16_t prevEmitRacksMask_ = 0xFFFFu;
    std::uint16_t mutedClearedRacks_ = 0;
    std::uint8_t mixerSettleBlocks_ = 0;
    std::unique_ptr<std::array<fxbank::FxSlotState, kScenes>> fxScenesStore_;
    std::array<fxbank::FxSlotState, kScenes>& fxScenes_;
    std::unique_ptr<fxbank::SidechainGraph> sidechainGraph_;
    DspBudgetGovernor governor_;
    std::unique_ptr<RtFlightRecorder> flightRecorder_;
    bool measureBlockCycles_ = EngineConfig::defaultMeasureBlockCycles();
    double measuredCyclesScale_ = 1.0;
    double lastMeasuredBlockCycles_ = 0.0;
    double lastMeasuredWallRatio_ = -1.0;
    voice::stretch::GovernorInput blockGovIn_{};
    bool blockFastIdle_ = false;
    bool blockBusFxActive_ = false;
    bool previewPhonesOnly_ = false;
    bool metronomePhonesOnly_ = false;
    int metronomeMonitor_ = 0;
    std::uint16_t installedScenes_ = 0;
    int ribbonBottom_ = -200, ribbonTop_ = 200; // model::RibbonSettings defaults
    std::uint32_t muteLatchCommitSeq_ = 0;
    std::uint16_t lastCommittedRackMuteMask_ = 0;
    std::array<std::uint16_t, base::kRacks> lastCommittedTrackMuteMask_{};

    std::unique_ptr<BlockBuffers> b_;
    BlockContext ctx_{};
    std::atomic<std::uint64_t> blockIndexAtomic_{0};
    std::atomic<std::uint8_t> focusedTrack_{0};

    // The period adapter: the device input of the block being collected and of the previous block (read by the
    // next engine block), and the output of the last block not yet handed to the device.
    using Block = std::array<float, kBlockFrames>;
    std::unique_ptr<std::array<Block, kInputs>> inCollect_, inReady_;
    std::array<bool, kInputs> inPresentCollect_{}, inPresentReady_{};
    int inFill_ = 0;
    std::unique_ptr<std::array<Block, kOutputs>> outBlock_;
    std::array<float*, kOutputs> directOut_{};
    std::array<bool, kOutputs> outValid_{};
    int outPos_ = kBlockFrames; // frames of outBlock_ already handed out (kBlockFrames = none left)
};
} // namespace engine
