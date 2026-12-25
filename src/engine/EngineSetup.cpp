#include "engine/Engine.h"

#include "dsp/SampleBuffer.h"
#include "fx/EffectRegistry.h"
#include "fx/FxMode.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace engine
{
Engine::Engine() // rt-ok: message thread (the engine's buffers are allocated once, here)
                 // clang-format off
    : stripModBusStore_(std::make_unique<mod::StripPlugModBus>()),                             // rt-ok: constructor
      stripModBus_(*stripModBusStore_),                                                        // rt-ok: constructor
      fxScenesStore_(std::make_unique<std::array<fxbank::FxSlotState, kScenes>>()),            // rt-ok: constructor
      fxScenes_(*fxScenesStore_), sidechainGraph_(std::make_unique<fxbank::SidechainGraph>()), // rt-ok: constructor
      flightRecorder_(std::make_unique<RtFlightRecorder>())                                    // rt-ok: constructor
// clang-format on
{
    b_ = std::make_unique<BlockBuffers>();                      // rt-ok: constructor
    inputTap_ = std::make_unique<base::capture::CaptureRing>(); // rt-ok: constructor
    inputTap_->allocate(kInputTapFrames); // rt-ok: constructor (no memory: no tap, never a reading)
    inCollect_ = std::make_unique<std::array<Block, kInputs>>(); // rt-ok: constructor
    inReady_ = std::make_unique<std::array<Block, kInputs>>();   // rt-ok: constructor
    outBlock_ = std::make_unique<std::array<Block, kOutputs>>(); // rt-ok: constructor
    router_.setFocusedTrackMirror(&focusedTrack_);
    midi_.attach(this);
}

Engine::~Engine()
{
    for (auto& sc : samples_)
        for (auto*& b : sc)
        {
            if (b != nullptr)
                dsp::release(b);
            b = nullptr;
        }
}

void Engine::prepare(const EngineConfig& config) // rt-ok: message thread (allocates)
{
    config_ = config;
    const double fs = config.sampleRate > 0.0 ? config.sampleRate : base::kEngineRate;
    config_.sampleRate = fs;
    transport_.prepare(fs);
    preview_.prepare(fs);
    switcher_.reset();
    sequencer_.prepare(fs);
    sequencer_.setConcurrentRacks(true);
    perf_.prepare(fs);
    perf_.setSequencer(&sequencer_);
    sources_.prepare(fs, kBlockFrames);
    sources_.setContext(&ctx_);
    voicePool_.prepare(fs, kBlockFrames);
    sources_.setVoicePool(&voicePool_);
    sources_.setFocusedRack(0);
    stretch_.prepare(fs, kBlockFrames); // the selected backend's 16 stretchers (allocates)
    voicePool_.attachStretchBank(&stretch_);
    for (int t = 0; t < kTracks; ++t)
        sources_.sample(t).voice().attachStretch(&stretch_, t);
    mixer_.prepare(fs, kBlockFrames);
    mixer_.setTrimInMaster(false); // the output stage trims every logical output (MIX-023)
    router_.attach(&sources_, &mixer_);
    router_.prepare();
    router_.setSlicePads(&slicePads_);
    // Recording (PAD-005, SEQ-013): live hits reach the sequencer's recorder; its RecordedHit / ErasedStep events go
    // out through the engine's event queue (domain::Recorder writes them into the pattern).
    router_.setLiveHitSink(&sequencer_);
    sequencer_.setEventSink(&events_);
    matrix_.prepare();
    motion_.reset();
    lfos_.prepare(fs);
    lfos_.setConcurrentRacks(true);
    sequencer_.attachModulation(&lfos_, &matrix_);
    modSink_.attach(&sources_, &mixer_);
    ribbon_.prepare(fs);
    ribbon_.setFocusedRack(0);
    fx_.build(::fx::EffectRegistry::builtin(), {}, config.fxInstances);
    fx_.prepare(fs, kBlockFrames);
    xyFx_.build(::fx::EffectRegistry::builtin(), config.fxInstances);
    xyFx_.prepare(fs, kBlockFrames);
    xyAvailableOutputs_.store(config.topology.outputs, std::memory_order_relaxed);
    xyFx_.routeOutput(config.topology.outputs, 0);
    sidechainGraph_->clear();
    fx_.setSidechainGraph(sidechainGraph_.get());
    mixer_.setSidechainGraph(sidechainGraph_.get());
    slots_.setSidechainGraph(sidechainGraph_.get());
    governor_.reset();
    flightRecorder_->reset();
    measureBlockCycles_ = config.measureBlockCycles;
    measuredCyclesScale_ = (std::isfinite(config.measuredCyclesScale) && config.measuredCyclesScale > 0.0)
                               ? config.measuredCyclesScale
                               : 1.0;
    lastMeasuredBlockCycles_ = 0.0;
    lastMeasuredWallRatio_ = -1.0;
    blockGovIn_ = {};
    blockFastIdle_ = false;
    blockBusFxActive_ = false;
    stretch_.setExternalHold(false);
    voicePool_.setSoftVoiceCap(base::kGlobalVoices);
    slots_.attach(&sources_, &fx_, &mixer_);
    slots_.setVoicePool(&voicePool_);
    slots_.setAnalogFilter(&afs_);
    slots_.setScene(0);
    slots_.setFocusedRack(0);
    slots_.setAwakeMask(mix::TrackSlots::kAllTracks);
    slots_.setHelperTracks(0); // H-7: idle-gating until helper tracks become active
    for (int r = 0; r < kRackBuses; ++r)
    {
        auto& h = rackAfsHooks_[static_cast<std::size_t>(r)];
        h.afs = &afs_;
        h.inner = nullptr;
        h.rack = r;
    }
    for (auto& row : idleBlocks_)
        row.fill(0);
    sleepingTracks_.fill(0);
    sleepingRacks_ = 0;
    for (int r = 0; r < kScenes; ++r)
        lastAudibleTracksMask_[static_cast<std::size_t>(r)] = mixer_.audibleMask(r);
    lastAudibleRackMask_ = mixer_.audibleRackMask();
    lastMixerGatesRev_ = mixer_.gatesRevision();
    fxHooksDirty_ = true;
    emitRacksMask_ = 0xFFFFu;
    prevEmitRacksMask_ = 0xFFFFu;
    mutedClearedRacks_ = 0;
    mixerSettleBlocks_ = 0;
    b_->activeScenesMask = 0;
    b_->activeTracksMask.fill(0);
    b_->activeRacksMask = 0;
    b_->activeTrackPattern.fill(0);
    feedAcc_ = UiFeed{};
    feed_.store(feedAcc_);
    mapFeedAcc_ = PatternFxMapFeed{};
    mapFeed_.store(mapFeedAcc_);
    lastSwitcherMapGen_ = switcher_.mapGeneration();
    lastFxMapGen_ = fx_.mapGeneration();
    outputs_.prepare(fs);
    outputs_.setTopology(config.topology);
    afs_.prepare(fs, config.topology.analogLoop || config.topology.invertAnalogReturn);
    afs_.setLoopLatencyFrames(config.topology.analogLoopLatencyFrames);
    sampling_.prepare(fs);
    midi_.prepare(fs);
    framesOut_ = 0;
    ctx_ = {};
    ctx_.sampleRate = fs;
    blockIndexAtomic_.store(0, std::memory_order_release);
    inFill_ = 0;
    inPresentCollect_.fill(false);
    inPresentReady_.fill(false);
    directOut_.fill(nullptr);
    outValid_.fill(false);
    outPos_ = kBlockFrames;
}

// ---- the scene mirror ----

void Engine::installScene(const scene::SceneImage& im) noexcept
{
    const int s = im.scene & (kScenes - 1);
    const base::Scope sceneScope = base::Scope::ofScene(base::SceneIndex{s});
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& tr = im.tracks[static_cast<std::size_t>(t)];
        using F = notes::TrackField;
        router_.setTrackParam(s, t, F::Type, static_cast<float>(tr.type));
        router_.setTrackParam(s, t, F::TriggerMode, static_cast<float>(tr.triggerMode));
        router_.setTrackParam(s, t, F::ChokeGroup, tr.chokeGroup);
        router_.setTrackParam(s, t, F::Input, tr.input);
        router_.setTrackParam(s, t, F::ScaleType, tr.scaleType);
        router_.setTrackParam(s, t, F::KeyShift, tr.keyShift);
        router_.setTrackParam(s, t, F::ScaleArea, tr.scaleArea);
        router_.setTrackParam(s, t, F::MidiScaleType, tr.midiScaleType);
        router_.setTrackParam(s, t, F::MidiScaleRoot, tr.midiScaleRoot);
        router_.setTrackParam(s, t, F::MidiScaleArea, tr.midiScaleArea);
        router_.setTrackParam(s, t, F::MidiNote1, tr.midiNote);
        router_.setTrackParam(s, t, F::Transpose, tr.transpose);
        mixer_.setStrip(s, t, tr.strip, 0);
        mixer_.setTrackRackBus(s, t, s);
        lfos_.setParams(s, t, tr.lfo);
        perf_.setRetrig(s, t, tr.retrig.count, tr.retrig.speedIndex);
        sequencer_.setGateSteps(s, t, tr.gateSteps);
        sequencer_.setTrackOffset(s, t, tr.offset24);
        const base::Scope ts = base::Scope::ofTrack(base::SceneIndex{s}, base::TrackIndex{t});
        outputs_.set(mix::RoutingParam::OutAssign, ts, tr.outAssign);
        mixer_.setTrackOutput(s, t, tr.outAssign);
        outputs_.set(mix::RoutingParam::ThruBypass, ts, tr.thruBypass ? 1.0f : 0.0f);
        playback_.at(s, t) = tr.playback;
        midi_.setTrack(s, t, tr.midi);
        env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = tr.env;
        sources_.setRackType(s, t, tr.type);
        sources_.setRackInput(s, t, tr.input);
        sources_.setChokeGroup(s, t, tr.chokeGroup);
        sources_.setPlayback(s, t, tr.playback);
        const double bpm = ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm();
        sources_.envelopes().setParams(s, t, tr.env, bpm);
        voicePool_.setEnvParams(s, t, tr.env, bpm);
    }
    for (int p = 0; p < seq::kPatterns; ++p)
    {
        switcher_.setPatternLength(s, p, im.patternLength[static_cast<std::size_t>(p)]);
        switcher_.setPatternMuteSolo(s, p, im.patternMute[static_cast<std::size_t>(p)],
                                     im.patternSolo[static_cast<std::size_t>(p)]);
    }
    switcher_.setSceneBpm(s, im.bpm);
    switcher_.installScenePatterns(s, im.scenePattern, im.trackPatterns);
    sequencer_.syncPatternsFrom(switcher_);
    for (int r = 0; r < kRackBuses; ++r)
        mixer_.setRackBus(s, r, im.rackBuses[static_cast<std::size_t>(r)], 0);
    outputs_.set(mix::RoutingParam::AssignMode, sceneScope, static_cast<float>(im.assignMode));
    outputs_.set(mix::RoutingParam::HeadphoneCue, sceneScope, im.headphoneCue);
    afsScenes_[static_cast<std::size_t>(s)] = im.afs;
    fxScenes_[static_cast<std::size_t>(s)] = im.fx;
    fxScenes_[static_cast<std::size_t>(s)].scene = static_cast<std::uint8_t>(s);
    installedScenes_ = static_cast<std::uint16_t>(installedScenes_ | 1u << s);

    // Wire Track Insert FX for Rack `s` into sparse 64-chain pool without disturbing other Racks.
    for (int t = 0; t < kTracks; ++t)
    {
        const bool hadChain = fx_.trackChainFor(s, t) >= 0;
        bool needChain = false;
        for (int u = 0; u < fxbank::kInsertUnits; ++u)
        {
            const auto& in = im.fx.slot[static_cast<std::size_t>(fxbank::insertSlot(t, u))];
            if (in.type >= 0 || in.sidechain.isActive())
            {
                needChain = true;
                break;
            }
        }
        if (! hadChain && ! needChain)
            continue;
        for (int u = 0; u < fxbank::kInsertUnits; ++u)
        {
            const auto& in = im.fx.slot[static_cast<std::size_t>(fxbank::insertSlot(t, u))];
            fx_.setTrackType(s, t, u, in.type);
            if (fx_.trackChainFor(s, t) < 0)
                continue;
            fx_.setTrackBypass(s, t, u, in.bypass != 0);
            if (in.type >= 0)
            {
                for (int k = 0; k < base::kKnobs; ++k)
                    fx_.setTrackKnob(s, t, u, in.type, k, in.params[k]);
                for (int opt = 0; opt < fxbank::kSlotOptions; ++opt)
                    if (((in.optionMask >> opt) & 1u) != 0)
                        fx_.setTrackOption(s, t, u, in.type, opt, in.options[opt]);
            }
            if (hadChain || in.sidechain.isActive())
                fx_.setTrackSidechain(s, t, u, in.sidechain);
        }
    }

    // Wire Rack `s` Rack FX (96 + s*4 .. 96 + s*4 + 3) concurrently.
    for (int u = 0; u < fxbank::kRackUnits; ++u)
    {
        const int ls = fxbank::rackSlot(s, u);
        const auto& in = im.fx.slot[static_cast<std::size_t>(ls)];
        fx_.setType(ls, in.type);
        fx_.setBypass(ls, in.bypass != 0);
        if (in.type >= 0)
        {
            for (int k = 0; k < base::kKnobs; ++k)
                fx_.setKnob(ls, in.type, k, in.params[k]);
            for (int opt = 0; opt < fxbank::kSlotOptions; ++opt)
                if (((in.optionMask >> opt) & 1u) != 0)
                    fx_.setOption(ls, in.type, opt, in.options[opt]);
        }
        if (in.sidechain.isActive())
            fx_.setSidechain(ls, in.sidechain);
    }

    // Project-global Send/Master FX & AFS apply when currentScene() or explicitly active.
    if (s == currentScene())
    {
        mixer_.setGlobal(mix::GlobalParam::SendBReturnVolume, static_cast<float>(im.sendBReturnVolume));
        mixer_.setSendOutput(0, im.sendAOutput);
        mixer_.setSendOutput(1, im.sendBOutput);
        for (int ls = fxbank::kSendASlotBase; ls < fxbank::kFxSlots; ++ls)
        {
            const auto& in = im.fx.slot[static_cast<std::size_t>(ls)];
            fx_.setType(ls, in.type);
            fx_.setBypass(ls, in.bypass != 0);
            if (in.type >= 0)
            {
                for (int k = 0; k < base::kKnobs; ++k)
                    fx_.setKnob(ls, in.type, k, in.params[k]);
                for (int opt = 0; opt < fxbank::kSlotOptions; ++opt)
                    if (((in.optionMask >> opt) & 1u) != 0)
                        fx_.setOption(ls, in.type, opt, in.options[opt]);
            }
            fx_.setSidechain(ls, in.sidechain);
        }
        fx_.setFxMode(::fx::fxModeFromValue(im.fx.fxMode));
        fx_.setQuirkProfile(im.fx.quirkMask);
        activateScene(s);
    }
    if (im.afs.active || s == currentScene())
        afs_.setConfig(im.afs);
}

void Engine::activateScene(int s) noexcept
{
    // Non-destructive focus update (ADR-TWL-05): never cuts active voices, CLAP instruments, sparse FX chains,
    // or 2D Idle-Sleep masks of other Racks.
    s &= kScenes - 1;
    sources_.setFocusedRack(s);
    ribbon_.setFocusedRack(s);
    fx_.setFocusedRack(s);
    mixer_.setScene(s, 0);
    outputs_.setScene(s);
    router_.setScene(s);
    slots_.setScene(s);
    slots_.setFocusedRack(s);
    for (int t = 0; t < kTracks; ++t)
    {
        const voice::SliceMap* m = sliceMaps_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
        if (sources_.voicePool() == nullptr)
        {
            auto& src = sources_.sample(t);
            src.setSample(samples_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
            src.setPlayback(playback_.at(s, t));
            src.setSliceMap(m);
            sources_.envelopes().setParams(s, t, env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)],
                                           ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm());
        }
        slicePads_.setMap(t, m);
    }
    for (int sl = fxbank::kSendASlotBase; sl < fxbank::kFxSlots; ++sl)
        fx_.setPlugin(sl, fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(sl)]);
}

void Engine::setFocusedRack(int rack) noexcept
{
    // PR-SSOT-RACK (W5) focus parity with activateScene: outputs, track slots and the slice pads re-point to the
    // focused rack too, so focusing a rack during playback keeps outputs, slot access and slice queries 100% on it
    // (non-destructive: no voice, CLAP or FX state is touched, unlike the sample rebind activateScene may do).
    const int r = rack & (kScenes - 1);
    sources_.setFocusedRack(r);
    ribbon_.setFocusedRack(r);
    router_.setFocusedRack(r);
    fx_.setFocusedRack(r);
    mixer_.setScene(r, 0);
    outputs_.setScene(r);
    slots_.setScene(r);
    slots_.setFocusedRack(r);
    for (int t = 0; t < kTracks; ++t)
        slicePads_.setMap(t, sliceMaps_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)]);
}

void Engine::setSample(int s, int t, const voice::SampleBuffer* buffer) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    auto& slot = samples_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
    const voice::SampleBuffer* old = slot;
    slot = buffer;
    sources_.setSample(s, t, buffer); // updates [s][t] and sample_[t] when s == focusedRack_
    if (s == currentScene() && s != sources_.focusedRack())
        sources_.sample(t).setSample(buffer); // the voice retains its own reference
    if (old != nullptr)
        dsp::release(old);
}

void Engine::setSliceMap(int s, int t, const voice::SliceMap* map) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    sliceMaps_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = map;
    sources_.setSliceMap(s, t, map);
    if (s == currentScene())
    {
        if (s != sources_.focusedRack())
            sources_.sample(t).setSliceMap(map);
        slicePads_.setMap(t, map);
    }
}

void Engine::setPlayback(int s, int t, const voice::PlaybackParams& p) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    playback_.at(s, t) = p;
    sources_.setPlayback(s, t, p);
    if (s == currentScene() && s != sources_.focusedRack())
        sources_.sample(t).setPlayback(p);
}

void Engine::setPlaybackField(int s, int t, voice::PlaybackField f, float value) noexcept
{
    auto p = playback_.at(s, t);
    voice::setField(p, f, value);
    setPlayback(s, t, p);
}

void Engine::setEnvelope(int s, int t, const mod::AmpEnvParams& p) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = p;
    const double bpm = ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm();
    voicePool_.setEnvParams(s, t, p, bpm);
    sources_.envelopes().setParams(s, t, p, bpm);
}

int Engine::heardOffset(std::int64_t timeNs) const noexcept
{
    const auto& clock = midi_.clock();
    const auto& a = clock.anchor();
    if (clock.synthetic() || ! a.valid || a.nsPerFrame <= 0.0)
        return 0;
    const double blockStart = static_cast<double>(ctx_.blockIndex) * kBlockFrames;
    const double produced = timeNs > 0 ? clock.frameOf(timeNs) : blockStart; // the frame being rendered then
    const double heard = produced - static_cast<double>(a.leadNs) / a.nsPerFrame;
    return static_cast<int>(std::lround(std::clamp(heard - blockStart, -static_cast<double>(kMaxHeardLag), 0.0)));
}

void Engine::setMeasureBlockCycles(bool on, double scale) noexcept
{
    measureBlockCycles_ = on;
    measuredCyclesScale_ = (std::isfinite(scale) && scale > 0.0) ? scale : 1.0;
}

void Engine::updateDspGovernor(double measuredCycles, double measuredWallRatio) noexcept
{
    const auto toCyclesU32 = [](double c) noexcept -> std::uint32_t
    {
        if (! std::isfinite(c) || c <= 0.0)
            return 0u;
        constexpr double kMaxU32 = 4294967295.0;
        return c >= kMaxU32 ? ~std::uint32_t{0} : static_cast<std::uint32_t>(c);
    };
    const bool wasHigh = governor_.dspHigh();
    const int prevCap = governor_.softVoiceCap();
    const double deadline = governor_.config().deadlineCycles > 0.0 ? governor_.config().deadlineCycles : 1445442.0;
    const bool hasWallRatio = std::isfinite(measuredWallRatio) && measuredWallRatio >= 0.0;
    const int activeVoices = voicePool_.activeCount();
    const auto voices = static_cast<std::uint16_t>(activeVoices);

    if ((hasWallRatio && measuredWallRatio > 1.0) || (! hasWallRatio && measuredCycles > deadline)) [[unlikely]]
    {
        const double recOverrunCycles = hasWallRatio ? (measuredWallRatio * deadline) : measuredCycles;
        flightRecorder_->record(RtFlightEventKind::Xrun, ctx_.blockIndex, toCyclesU32(recOverrunCycles), voices,
                                static_cast<std::uint16_t>(prevCap));
    }

    const bool xyActive = xyFx_.running() || xyFx_.engaged();
    const bool xyPair = xyFx_.pairActive();
    // SSOT-02: the true shared on-demand footprint — the FX slot bank's live OnDemand instances (slot-held +
    // pool-resident) plus the XY FX hybrid ring/tank bytes — one number for the governor's 64 MiB cap and telemetry.
    const std::size_t onDemandBytes = xyFx_.onDemandBytes() + fx_.onDemandBytes();
    if (blockFastIdle_)
    {
        const double pred = blockBusFxActive_ ? stretch_.decision().predictedCycles : 0.0;
        const double cycles = std::max(pred, measuredCycles);
        governor_.setOnDemandBytes(onDemandBytes);
        if (! (blockBusFxActive_ || xyActive || governor_.load() > 0.0f || wasHigh || cycles > 0.0 || hasWallRatio))
            [[likely]]
            return;
        governor_.update({blockGovIn_, 0, 0, cycles, xyActive, xyPair, onDemandBytes, measuredWallRatio});
        voicePool_.setSoftVoiceCap(governor_.softVoiceCap());
        stretch_.setExternalHold(governor_.holdNewStretch());
    }
    else
    {
        governor_.update({blockGovIn_, activeVoices, std::popcount(b_->activeRacksMask), measuredCycles, xyActive,
                          xyPair, onDemandBytes, measuredWallRatio});
        voicePool_.setSoftVoiceCap(governor_.softVoiceCap());
        stretch_.setExternalHold(governor_.holdNewStretch());
    }

    const bool nowHigh = governor_.dspHigh();
    const int nowCap = governor_.softVoiceCap();
    if (nowHigh != wasHigh || nowCap < prevCap) [[unlikely]]
    {
        const std::uint32_t recCycles = toCyclesU32(std::max(measuredCycles, governor_.lastCycles()));
        if (! wasHigh && nowHigh)
        {
            flightRecorder_->record(RtFlightEventKind::DspHighEnter, ctx_.blockIndex, recCycles, voices,
                                    static_cast<std::uint16_t>(nowCap));
        }
        else if (wasHigh && ! nowHigh)
        {
            flightRecorder_->record(RtFlightEventKind::DspHighExit, ctx_.blockIndex, recCycles, voices,
                                    static_cast<std::uint16_t>(nowCap));
        }
        if (nowCap < prevCap)
        {
            flightRecorder_->record(RtFlightEventKind::SoftVoiceCapDrop, ctx_.blockIndex, recCycles, voices,
                                    static_cast<std::uint16_t>(nowCap), -1, -1, static_cast<std::uint16_t>(prevCap));
        }
    }
}
} // namespace engine
