#include "engine/Engine.h"

#include "base/os/Fpu.h"
#include "base/os/Time.h"
#include "base/simd/F32x4.h"
#include "dsp/BlockOps.h"
#include "dsp/SampleBuffer.h"
#include "fx/FxMode.h"

#include "engine/seq/FxLocks.h"
#include "fx/EffectRegistry.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>

namespace engine
{
namespace
{
// Branchless SIMD peak ignoring denormals (< kDenormalThreshold) and non-finite ADC garbage (NaN/Inf).
float sanitizedPeak(const float* x, int n) noexcept
{
    if (x == nullptr)
        return 0.0f;
    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    F32x4 p4 = zero;
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
    {
        const F32x4 a = base::simd::abs(F32x4::load(x + i));
        const M32x4 ok = base::simd::greaterEqual(a, lo) & base::simd::lessEqual(a, hi);
        p4 = base::simd::max(p4, base::simd::select(ok, a, zero));
    }
    float peak = base::simd::horizontalMax(p4);
    for (int i = body; i < n; ++i)
    {
        const float v = x[i];
        const float a = v < 0.0f ? -v : v;
        const float clean = (a >= base::kDenormalThreshold && a <= std::numeric_limits<float>::max()) ? a : 0.0f;
        peak = clean > peak ? clean : peak;
    }
    return peak;
}
} // namespace
Engine::Engine() // rt-ok: message thread (the engine's buffers are allocated once, here)
    : fxScenesStore_(std::make_unique<std::array<fxbank::FxSlotState, kScenes>>()), // rt-ok: constructor
      fxScenes_(*fxScenesStore_),
      sidechainGraph_(std::make_unique<fxbank::SidechainGraph>()), // rt-ok: constructor
      flightRecorder_(std::make_unique<RtFlightRecorder>())        // rt-ok: constructor
{
    b_ = std::make_unique<BlockBuffers>();                    // rt-ok: constructor
    inputTap_ = std::make_unique<base::capture::CaptureRing>(); // rt-ok: constructor
    inputTap_->allocate(kInputTapFrames);                       // rt-ok: constructor (no memory: no tap, never a reading)
    inCollect_ = std::make_unique<std::array<Block, kInputs>>(); // rt-ok: constructor
    inReady_ = std::make_unique<std::array<Block, kInputs>>();   // rt-ok: constructor
    outBlock_ = std::make_unique<std::array<Block, kOutputs>>(); // rt-ok: constructor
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
    lfos_.prepare(fs);
    lfos_.setConcurrentRacks(true);
    modSink_.attach(&sources_, &mixer_);
    ribbon_.prepare(fs);
    ribbon_.setFocusedRack(0);
    fx_.build(::fx::EffectRegistry::builtin(), {}, config.fxInstances);
    fx_.prepare(fs, kBlockFrames);
    xyFx_.build(::fx::EffectRegistry::builtin(), config.fxInstances);
    xyFx_.prepare(fs, kBlockFrames);
    sidechainGraph_->clear();
    fx_.setSidechainGraph(sidechainGraph_.get());
    mixer_.setSidechainGraph(sidechainGraph_.get());
    slots_.setSidechainGraph(sidechainGraph_.get());
    governor_.reset();
    flightRecorder_->reset();
    measureBlockCycles_ = config.measureBlockCycles;
    measuredCyclesScale_ =
        (std::isfinite(config.measuredCyclesScale) && config.measuredCyclesScale > 0.0) ? config.measuredCyclesScale : 1.0;
    lastMeasuredBlockCycles_ = 0.0;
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
    feedAcc_.sceneTriggeredMask = 0;
    feedAcc_.rackClip = 0;
    for (auto& k : feedAcc_.rackPeak)
        k[0] = k[1] = 0.0f;
    std::fill(std::begin(feedAcc_.rackGrDb), std::end(feedAcc_.rackGrDb), 0.0f);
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
    const base::Scope sceneScope = base::Scope::ofScene(base::SceneIndex {s});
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
        const base::Scope ts = base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t});
        outputs_.set(mix::RoutingParam::OutAssign, ts, tr.outAssign);
        outputs_.set(mix::RoutingParam::ThruBypass, ts, tr.thruBypass ? 1.0f : 0.0f);
        playback_.at(s, t) = tr.playback;
        midi_.setTrack(s, t, tr.midi);
        env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = tr.env;
        sources_.setRackType(s, t, tr.type);
        sources_.setRackInput(s, t, tr.input);
        sources_.setChokeGroup(s, t, tr.chokeGroup);
        sources_.setPlayback(s, t, tr.playback);
        voicePool_.setEnvParams(s, t, tr.env, ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm());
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
            sources_.envelopes().setParams(t, env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)],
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

namespace
{
bool validFxSlot(int slot) noexcept { return slot >= 0 && slot < fxbank::kFxSlots; }
} // namespace

void Engine::setFxType(int s, int slot, int type) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    const auto updateMirror = [&](int sceneIdx) noexcept {
        auto& st = fxScenes_[static_cast<std::size_t>(sceneIdx)].slot[static_cast<std::size_t>(slot)];
        if (st.type != type)
        {
            st.type = static_cast<std::int8_t>(type < 0 ? -1 : type);
            st.optionMask = 0; // the old type's options do not apply to the new one
            for (auto& v : st.params)
                v = 0.0f;
            if (type >= 0)
            {
                if (slot < fxbank::kRackSlotBase)
                {
                    const int track = slot / fxbank::kInsertUnits;
                    const int unit = slot % fxbank::kInsertUnits;
                    for (int k = 0; k < base::kKnobs; ++k)
                        st.params[k] = fx_.storedTrack(sceneIdx, track, unit, type, k);
                }
                else
                {
                    for (int k = 0; k < base::kKnobs; ++k)
                        st.params[k] = fx_.stored(slot, type, k);
                }
            }
        }
    };
    if (slot < fxbank::kRackSlotBase)
    {
        const int track = slot / fxbank::kInsertUnits;
        const int unit = slot % fxbank::kInsertUnits;
        updateMirror(s);
        if (fx_.setTrackType(s, track, unit, type) && type >= 0)
        {
            const auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
            if (st.bypass != 0)
                fx_.setTrackBypass(s, track, unit, true);
        }
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        updateMirror(s);
        if (rack != s)
            updateMirror(rack);
        fx_.setType(slot, type);
    }
    else
    {
        for (int r = 0; r < kScenes; ++r)
            updateMirror(r);
        fx_.setType(slot, type);
    }
}

void Engine::setFxBypass(int s, int slot, bool on) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    const std::uint8_t bp = on ? 1 : 0;
    if (slot < fxbank::kRackSlotBase)
    {
        fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].bypass = bp;
        fx_.setTrackBypass(s, slot / fxbank::kInsertUnits, slot % fxbank::kInsertUnits, on);
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].bypass = bp;
        if (rack != s)
            fxScenes_[static_cast<std::size_t>(rack)].slot[static_cast<std::size_t>(slot)].bypass = bp;
        fx_.setBypass(slot, on);
    }
    else
    {
        for (auto& sc : fxScenes_)
            sc.slot[static_cast<std::size_t>(slot)].bypass = bp;
        fx_.setBypass(slot, on);
    }
}

void Engine::setFxKnob(int s, int slot, int type, int k, float v01) noexcept
{
    if (! validFxSlot(slot) || k < 0 || k >= base::kKnobs)
        return;
    s &= kScenes - 1;
    const float clamped = v01 < 0.0f ? 0.0f : (v01 > 1.0f ? 1.0f : v01);
    const auto updateMirror = [&](int sceneIdx) noexcept {
        auto& st = fxScenes_[static_cast<std::size_t>(sceneIdx)].slot[static_cast<std::size_t>(slot)];
        if (st.type == type)
            st.params[k] = clamped;
    };
    if (slot < fxbank::kRackSlotBase)
    {
        updateMirror(s);
        fx_.setTrackKnob(s, slot / fxbank::kInsertUnits, slot % fxbank::kInsertUnits, type, k, v01);
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        updateMirror(s);
        if (rack != s)
            updateMirror(rack);
        fx_.setKnob(slot, type, k, v01);
    }
    else
    {
        for (int r = 0; r < kScenes; ++r)
            updateMirror(r);
        fx_.setKnob(slot, type, k, v01);
    }
}

void Engine::setFxOption(int s, int slot, int type, int which, int v) noexcept
{
    if (! validFxSlot(slot) || which < 0 || which >= fxbank::kSlotOptions)
        return;
    s &= kScenes - 1;
    const auto updateMirror = [&](int sceneIdx) noexcept {
        auto& st = fxScenes_[static_cast<std::size_t>(sceneIdx)].slot[static_cast<std::size_t>(slot)];
        if (st.type == type)
        {
            st.options[which] = static_cast<std::int16_t>(v);
            st.optionMask = static_cast<std::uint8_t>(st.optionMask | 1u << which);
        }
    };
    if (slot < fxbank::kRackSlotBase)
    {
        updateMirror(s);
        fx_.setTrackOption(s, slot / fxbank::kInsertUnits, slot % fxbank::kInsertUnits, type, which, v);
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        updateMirror(s);
        if (rack != s)
            updateMirror(rack);
        fx_.setOption(slot, type, which, v);
    }
    else
    {
        for (int r = 0; r < kScenes; ++r)
            updateMirror(r);
        fx_.setOption(slot, type, which, v);
    }
}

void Engine::setFxSidechain(int s, int slot, model::SidechainSource src) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    const auto clamped = src.clamped();
    if (slot < fxbank::kRackSlotBase)
    {
        fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].sidechain = clamped;
        fx_.setTrackSidechain(s, slot / fxbank::kInsertUnits, slot % fxbank::kInsertUnits, clamped);
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].sidechain = clamped;
        if (rack != s)
            fxScenes_[static_cast<std::size_t>(rack)].slot[static_cast<std::size_t>(slot)].sidechain = clamped;
        fx_.setSidechain(slot, clamped);
    }
    else
    {
        for (auto& sc : fxScenes_)
            sc.slot[static_cast<std::size_t>(slot)].sidechain = clamped;
        fx_.setSidechain(slot, clamped);
    }
}

void Engine::setFxMode(int s, int mode) noexcept
{
    (void) s;
    const auto m = static_cast<std::uint8_t>(mode);
    for (auto& sc : fxScenes_)
        sc.fxMode = m;
    fx_.setFxMode(::fx::fxModeFromValue(mode));
}

void Engine::setInstrument(int s, int t, sources::InstrumentSource* inst) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    auto& slot = instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
    sources::InstrumentSource* old = slot;
    slot = inst;
    sources_.setInstrument(s, t, inst, false); // the old one is being retired: no fade
    if (old != nullptr && old != inst)
        sources_.forget(old);
}

bool Engine::setFxPlugin(int s, int slot, fxbank::FxPlugin* node) noexcept
{
    if (! validFxSlot(slot))
        return false;
    s &= kScenes - 1;
    auto& mirror = fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(slot)];
    auto* prev = mirror;
    if (slot < fxbank::kRackSlotBase)
    {
        const int track = slot / fxbank::kInsertUnits;
        const int unit = slot % fxbank::kInsertUnits;
        if (node != nullptr)
        {
            if (fx_.allocateTrackChain(s, track) < 0)
                return false;
        }
        const int phys = fx_.insertSlotForRack(s, track, unit);
        if (node != nullptr && phys < 0)
            return false;
        if (phys >= 0)
            fx_.setPluginPhysical(phys, node);
        mirror = node;
        return true;
    }
    mirror = node;
    if (node != nullptr || fx_.plugin(slot) == prev)
        fx_.setPlugin(slot, node);
    return true;
}

fxbank::FxPlugin* Engine::fxPlugin(int s, int slot) const noexcept
{
    return validFxSlot(slot) ? fxPlugins_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(slot)]
                             : nullptr;
}

void Engine::clearFxPlugins() noexcept
{
    for (auto& scene : fxPlugins_)
        scene.fill(nullptr);
    fx_.clearPlugins();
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
    if (s == currentScene())
        sources_.envelopes().setParams(t, p, bpm);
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

// ---- the period adapter ----

void Engine::process(const AudioIO& io) noexcept
{
    if (! base::os::isFlushToZeroEnabled()) [[unlikely]]
        base::os::enableFlushToZero();
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
    assert((! base::os::kHasHardwareFlushToZero || base::os::isFlushToZeroEnabled()) &&
           "Engine audio entry missing FPSCR.FZ|DN / MXCSR.FTZ|DAZ");
#endif
    midi_.beginPeriod(framesOut_, io.timeNs, io.frames, io.outputLatencyFrames);
    framesOut_ += io.frames > 0 ? io.frames : 0;
    const int numIn = std::min(io.numIn, kInputs);
    const int numOut = std::min(io.numOut, kOutputs);
    constexpr int fsPort = 2 * static_cast<int>(OutPort::FilterSend);
    filterSendPort_ =
        io.out != nullptr && numOut > fsPort + 1 && io.out[fsPort] != nullptr && io.out[fsPort + 1] != nullptr;
    int done = 0;
    while (done < io.frames)
    {
        bool directBlock = false;
        if (outPos_ == kBlockFrames)
        {
            if (inFill_ == 0 && (io.frames - done) >= kBlockFrames && io.out != nullptr && numOut > 0)
            {
                for (int c = 0; c < numOut; ++c)
                    directOut_[static_cast<std::size_t>(c)] = io.out[c] != nullptr ? io.out[c] + done : nullptr;
                directBlock = true;
            }
            processBlock();
            if (directBlock)
                directOut_.fill(nullptr);
            else
                outPos_ = 0;
        }
        const int n = directBlock
                          ? kBlockFrames
                          : std::min(io.frames - done, std::min(kBlockFrames - outPos_, kBlockFrames - inFill_));
        if (! directBlock)
        {
            // Outputs: the frames of the current engine block not handed out yet.
            for (int c = 0; c < numOut; ++c)
            {
                float* dst = io.out[c];
                if (dst == nullptr)
                    continue;
                if (outValid_[static_cast<std::size_t>(c)])
                    std::memcpy(dst + done, (*outBlock_)[static_cast<std::size_t>(c)].data() + outPos_,
                                sizeof(float) * static_cast<std::size_t>(n));
                else
                    std::memset(dst + done, 0, sizeof(float) * static_cast<std::size_t>(n));
            }
        }
        // Inputs: collected for the next engine block (one block late).
        for (int c = 0; c < kInputs; ++c)
        {
            const float* src = c < numIn && io.in != nullptr ? io.in[c] : nullptr;
            auto& blk = (*inCollect_)[static_cast<std::size_t>(c)];
            if (src != nullptr)
            {
                std::memcpy(blk.data() + inFill_, src + done, sizeof(float) * static_cast<std::size_t>(n));
                inPresentCollect_[static_cast<std::size_t>(c)] = true;
            }
            else if (inPresentCollect_[static_cast<std::size_t>(c)])
                std::memset(blk.data() + inFill_, 0, sizeof(float) * static_cast<std::size_t>(n)); // vanished mid-block
        }
        inFill_ += n;
        if (! directBlock)
            outPos_ += n;
        done += n;
        if (inFill_ == kBlockFrames)
        {
            std::swap(inCollect_, inReady_);
            inPresentReady_ = inPresentCollect_;
            inPresentCollect_.fill(false);
            inFill_ = 0;
        }
    }
    publishFeed();
}

void Engine::accumulateFeed() noexcept
{
    const float* hp = outputs_.phonesPeak();
    feedAcc_.headphonePeak[0] = std::max(feedAcc_.headphonePeak[0], hp[0]);
    feedAcc_.headphonePeak[1] = std::max(feedAcc_.headphonePeak[1], hp[1]);
    feedAcc_.headphoneClip = feedAcc_.headphoneClip || outputs_.phonesClip();
    const auto& m = mixer_.meters();
    if (mixer_.stripOutputMask() == 0 && mixer_.rackOutputMask() == 0 && ! mixer_.hasActiveAudio() &&
        ! afs_.looping() && m.clip == 0 && m.rackClip == 0)
        return;
    for (int k = 0; k < mix::kMeters; ++k)
        for (int c = 0; c < 2; ++c)
            feedAcc_.peak[k][c] = std::max(feedAcc_.peak[k][c], m.peak[k][c]);
    feedAcc_.clip |= m.clip;
    for (int r = 0; r < base::kRacks; ++r)
        for (int c = 0; c < 2; ++c)
            feedAcc_.rackPeak[r][c] = std::max(feedAcc_.rackPeak[r][c], m.rackPeak[r][c]);
    feedAcc_.rackClip |= m.rackClip;
}

void Engine::publishFeed() noexcept
{
    sources_.fillPlayPositions(focusedRack(), feedAcc_.position.data());
    feedAcc_.ppq = transport_.ppq();
    feedAcc_.patternStartPpq = b_->timing.patternStartPpq;
    {
        // The playhead is what is heard: the render's position less the output latency (the MIDI clock's lead).
        const auto& a = midi_.clock().anchor();
        const double lead = midi_.clock().synthetic() || a.nsPerFrame <= 0.0
                                ? 0.0
                                : static_cast<double>(a.leadNs) / a.nsPerFrame;
        const double ppf = transport_.transport().ppqPerFrame();
        feedAcc_.heardPpq = transport_.playing() ? std::max(0.0, feedAcc_.ppq - lead * ppf) : feedAcc_.ppq;
    }
    feedAcc_.bpm = static_cast<float>(transport_.bpm());
    feedAcc_.playing = transport_.playing();
     feedAcc_.transportSeq = transport_.transport().transportSeq();
    feedAcc_.scene = b_->timing.scene;
    feedAcc_.pattern = b_->timing.pattern;
    feedAcc_.pendingScene = switcher_.state().pendingScene;
    feedAcc_.pendingPattern = switcher_.state().pendingPattern;
    const auto row = arranger_.playing();
    feedAcc_.arrangerRow = row.row;
    feedAcc_.arrangerRemaining = row.remaining;
    feedAcc_.blocks = ctx_.blockIndex;
    feedAcc_.afsOver = afs_.overLevel();
    feedAcc_.afsLatency = afs_.measuredLatency();
    feedAcc_.afsPings = afs_.pingCount();
    feedAcc_.afsLoop = afs_.loopAvailable();
    feedAcc_.afsLooping = afs_.looping();
    fx_.publish(feedAcc_.fx);
    for (int r = 0; r < base::kRacks; ++r)
        feedAcc_.rackGrDb[r] = feedAcc_.fx.rackGrDb[static_cast<std::size_t>(r)];
    feedAcc_.syncSource = static_cast<std::uint8_t>(midi_.syncSource());
    feedAcc_.syncBpm = midi_.syncTempo();
    feedAcc_.syncLost = midi_.syncLost();
    feedAcc_.nudgeOffsetMs = midi_.nudgeOffsetMs();
    feedAcc_.periodFrames = midi_.clock().periodFrames();
    {
        const auto& a = midi_.clock().anchor();
        const double lead = midi_.clock().synthetic() || a.nsPerFrame <= 0.0
                                ? 0.0
                                : static_cast<double>(a.leadNs) / a.nsPerFrame;
        feedAcc_.leadFrames = static_cast<std::int32_t>(std::lround(lead));
    }
    feedAcc_.activeScenesMask = b_->activeScenesMask;
    feedAcc_.activeRacksMask = b_->activeRacksMask;
    feedAcc_.playingRacksMask = switcher_.playingRacksMask();
    feedAcc_.sleepingRacksMask = sleepingRacks_;
    {
        std::uint8_t busSleep = 0;
        if (mixer_.masterLifecycleState() == dsp::DspLifecycleState::Sleeping)
            busSleep = static_cast<std::uint8_t>(busSleep | 1u);
        if (mixer_.sendALifecycleState(hooks_.sendFx != nullptr) == dsp::DspLifecycleState::Sleeping)
            busSleep = static_cast<std::uint8_t>(busSleep | 2u);
        if (mixer_.sendBLifecycleState(hooks_.sendBFx != nullptr) == dsp::DspLifecycleState::Sleeping)
            busSleep = static_cast<std::uint8_t>(busSleep | 4u);
        feedAcc_.busSleepMask = busSleep;
    }
    feedAcc_.activeVoices = static_cast<std::uint16_t>(voicePool_.activeCount());
    feedAcc_.voiceDroppedEvents = voicePool_.droppedVoiceEvents();     // SSOT-05: the real 48-lane pool
    feedAcc_.stretchLaneFallbacks = voicePool_.stretchLaneFallbacks(); // SSOT-05: lane pressure telemetry
    feedAcc_.focusedRack = static_cast<std::uint8_t>(focusedRack());
    feedAcc_.dspHigh = governor_.dspHigh();
    feedAcc_.dspLoad = governor_.load();
    feedAcc_.onDemandBytes = static_cast<std::uint32_t>(governor_.onDemandBytes());
    feedAcc_.xyFxActive = xyFx_.running() || xyFx_.engaged();
    feed_.store(feedAcc_);
    feedAcc_.sceneTriggeredMask = 0;
    feedAcc_.clip = 0;
    feedAcc_.headphonePeak[0] = feedAcc_.headphonePeak[1] = 0.0f;
    feedAcc_.headphoneClip = false;
    feedAcc_.rackClip = 0;
    for (auto& k : feedAcc_.peak)
        k[0] = k[1] = 0.0f;
    for (auto& k : feedAcc_.rackPeak)
        k[0] = k[1] = 0.0f;
    std::fill(std::begin(feedAcc_.rackGrDb), std::end(feedAcc_.rackGrDb), 0.0f);
}

// ---- one engine block ----

void Engine::setMeasureBlockCycles(bool on, double scale) noexcept
{
    measureBlockCycles_ = on;
    measuredCyclesScale_ = (std::isfinite(scale) && scale > 0.0) ? scale : 1.0;
}

void Engine::updateDspGovernor(double measuredCycles) noexcept
{
    const auto toCyclesU32 = [](double c) noexcept -> std::uint32_t {
        if (! std::isfinite(c) || c <= 0.0)
            return 0u;
        constexpr double kMaxU32 = 4294967295.0;
        return c >= kMaxU32 ? ~std::uint32_t {0} : static_cast<std::uint32_t>(c);
    };
    const bool wasHigh = governor_.dspHigh();
    const int prevCap = governor_.softVoiceCap();
    const double deadline = governor_.config().deadlineCycles > 0.0 ? governor_.config().deadlineCycles : 700000.0;
    const int activeVoices = voicePool_.activeCount();
    const auto voices = static_cast<std::uint16_t>(activeVoices);

    if (measuredCycles > deadline) [[unlikely]]
    {
        flightRecorder_->record(RtFlightEventKind::Xrun, ctx_.blockIndex, toCyclesU32(measuredCycles), voices,
                                static_cast<std::uint16_t>(prevCap));
    }

    const bool xyActive = xyFx_.running() || xyFx_.engaged();
    const bool xyPair = xyFx_.pairActive();
    // SSOT-02: the true shared on-demand footprint — the FX slot bank's live OnDemand instances (slot-held +
    // pool-resident) plus the XY FX hybrid ring/tank bytes — one number for the governor's 4 MiB cap and telemetry.
    const std::size_t onDemandBytes = xyFx_.onDemandBytes() + fx_.onDemandBytes();
    if (blockFastIdle_)
    {
        const double pred = blockBusFxActive_ ? stretch_.decision().predictedCycles : 0.0;
        const double cycles = std::max(pred, measuredCycles);
        governor_.setOnDemandBytes(onDemandBytes);
        if (! (blockBusFxActive_ || xyActive || governor_.load() > 0.0f || wasHigh || cycles > 0.0)) [[likely]]
            return;
        governor_.update({blockGovIn_, 0, 0, cycles, xyActive, xyPair, onDemandBytes});
        voicePool_.setSoftVoiceCap(governor_.softVoiceCap());
        stretch_.setExternalHold(governor_.holdNewStretch());
    }
    else
    {
        governor_.update(
            {blockGovIn_, activeVoices, std::popcount(b_->activeRacksMask), measuredCycles, xyActive, xyPair, onDemandBytes});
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

void Engine::processBlock() noexcept
{
    const bool measure = measureBlockCycles_;
    const std::int64_t startNs = measure ? base::os::monotonicNs() : 0;
    stepDrain();      // 1
    stepInputs();     // 2
    stepMidiIn();     // 3
    stepTransport();  // 4–5 (the sync correction runs inside the transport's advance)
    stepProducers();  // 6
    stepModulation(); // 7
    stepMidiOut();    // 8
    stepTracks();     // 9
    stepSend();       // 10
    stepMaster();     // 11
    stepOutputs();    // 12
    stepTaps();       // 13 (14: the events are pushed by the stages as they happen)
    accumulateFeed();
    double measuredCycles = 0.0;
    if (measure)
    {
        const std::int64_t deltaNs = base::os::monotonicNs() - startNs;
        if (deltaNs > 0)
            measuredCycles = static_cast<double>(deltaNs) * measuredCyclesScale_;
    }
    lastMeasuredBlockCycles_ = measuredCycles;
    updateDspGovernor(measuredCycles);
    ++ctx_.blockIndex;
    blockIndexAtomic_.store(ctx_.blockIndex, std::memory_order_release);
}

void Engine::stepDrain() noexcept
{
    if (drain_ != nullptr)
        drain_(drainUser_, *this);
}

void Engine::stepInputs() noexcept
{
    auto& b = *b_;
    for (int c = 0; c < kInputs; ++c)
        b.inputs[static_cast<std::size_t>(c)] =
            inPresentReady_[static_cast<std::size_t>(c)] ? (*inReady_)[static_cast<std::size_t>(c)].data() : nullptr;
    sampling_.input(b);
    if (inputTapUsers_.load(std::memory_order_relaxed) > 0) // AUDIO INPUT BPM, AUDIO IN sync
    {
        const auto origin = static_cast<std::int64_t>(ctx_.blockIndex) * kBlockFrames - inputTap_->head();
        if (origin != inputTapOrigin_.load(std::memory_order_relaxed))
            inputTapOrigin_.store(origin, std::memory_order_release); // before the write publishes the head
        auto c = model::input::decode(inputTapSource_.load(std::memory_order_relaxed));
        if (c.special) // L+R summed / RESAMPLE: not a tap source
            c = model::input::decode(model::input::kCodeLine);
        const float* l = b.inputs[static_cast<std::size_t>(c.left)];
        const float* r = b.inputs[static_cast<std::size_t>(c.right)];
        if (l != nullptr && r != nullptr)
            inputTap_->write(l, r, kBlockFrames);
        else
            inputTap_->write(silence_.data(), nullptr, kBlockFrames);
    }
}

void Engine::stepMidiIn() noexcept { midi_.processIn(ctx_); }

void Engine::stepMidiOut() noexcept { midi_.processOut(ctx_); }

void Engine::stepTransport() noexcept
{
    auto& b = *b_;
    ctx_.sampleRate = config_.sampleRate;
    ctx_.frames = kBlockFrames;
    // PAD STARTS SEQ (SEQ-047): the hit the sequencer took on step 1 while stopped starts the transport, as PLAY would
    // (not while a MIDI clock's START owns it: the bridge's drain refuses PLAY then too).
    if (sequencer_.takeStartRequest() && ! midi_.clockStarts() && ! transport_.playing())
        transport_.command(TransportCmd {TransportCmd::Play, 0.0});
    transport_.process(ctx_, b);
    voicePool_.setTempo(ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm());
    switch (transport_.stopAction())
    {
        case transport::StopAction::None: break;
        case transport::StopAction::Loops: // 1st STOP: cut voices/repeats, preserve FX tails and GlobalVoicePool
            sources_.stopPlayback(false);
            sampling_.live().stopPlayback();
            ribbon_.stopRepeats();
            break;
        case transport::StopAction::All: // 2nd STOP (FX-036): HardStop cuts all voices and FX tails
            sources_.stopPlayback(true);
            voicePool_.hardStop();
            sampling_.live().stopPlayback();
            ribbon_.stopRepeats();
            fx_.silenceAndClear();
            xyFx_.stop();
            sidechainGraph_->clear();
            preview_.stop();
            break;
    }
    chain_.setSuspended(arranger_.engaged());
    chain_.process(ctx_, b.timing, switcher_, chainPlan_);
    arranger_.process(ctx_, b.timing, switcher_, transport_, arrangementPlan_);
    const double tempoBefore = transport_.bpm();
    const auto r = switcher_.process(ctx_, b.timing, transport_, mixer_, events_);
    if (arranger_.engaged())
        arranger_.afterSwitch(ctx_, b.timing, transport_, tempoBefore);
    sequencer_.syncPatternsFrom(switcher_);
    const std::uint16_t emitMask =
        static_cast<std::uint16_t>(mixer_.audibleRackMask() & switcher_.playingRacksMask());
    const std::uint16_t gatedEdges = static_cast<std::uint16_t>(prevEmitRacksMask_ & ~emitMask);
    for (std::uint32_t m = gatedEdges; m != 0; m &= m - 1)
        voicePool_.fadeOutRack(__builtin_ctz(m), 0);
    prevEmitRacksMask_ = emitMask;
    emitRacksMask_ = emitMask;
    sequencer_.setEmitRacksMask(emitMask);
    router_.setAudibleRacks(emitMask);
    voicePool_.setGatedRacksMask(static_cast<std::uint16_t>(~emitMask));
    midi_.setGatedRacksMask(static_cast<std::uint16_t>(~emitMask));
    b.activeTrackPattern = b.timing.activeTrackPattern;
    if (r.sceneChanged)
        activateScene(b.timing.scene);
}

void Engine::stepProducers() noexcept
{
    auto& b = *b_;
    const auto& tm = b.timing;
    ribbon_.setGrid(tm.patternStartPpq, switcher_.currentLength() * 0.25, tm.boundary.has, tm.boundary.ppq, tm.preCount);
    ribbon_.quantizePadHits(ctx_, router_); // REPEAT engaged: a pad press plays on the grid (before any stage sees it)
    sampling_.schedule(ctx_, b.timing, switcher_, &router_);
    sequencer_.collect(ctx_, b.timing, router_);
    perf_.process(ctx_, b.timing, router_);
    ribbon_.collect(ctx_, router_);
    ribbon_.collectExpression(ctx_, router_, sources_.pluginTracksMask(ribbon_.focusedRack()));
    if (router_.pending() > 0) [[unlikely]]
    {
        const bool preStealTails = voicePool_.hasActiveStealTails();
        const int preActiveVoices = voicePool_.activeCount();
        std::array<std::uint16_t, kScenes> prePoolTracks {};
        if (preActiveVoices > 0)
        {
            for (int r = 0; r < kScenes; ++r)
                prePoolTracks[static_cast<std::size_t>(r)] = voicePool_.activeTracksMask(r);
        }
        router_.process();
        std::array<std::uint16_t, kScenes> newlyStartedTracks {};
        int newTrackStarts = 0;
        std::int8_t stealRack = -1;
        std::int8_t stealTrack = -1;
        for (const auto& e : router_.blockEvents())
        {
            if (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half)
            {
                const int rackIndex = e.rack & (kScenes - 1);
                feedAcc_.sceneTriggeredMask =
                    static_cast<std::uint16_t>(feedAcc_.sceneTriggeredMask | (1u << rackIndex));
                if (e.kind == notes::NoteKind::On)
                {
                    const int trackIndex = e.track & (kTracks - 1);
                    const auto ri = static_cast<std::size_t>(rackIndex);
                    const auto bit = static_cast<std::uint16_t>(1u << trackIndex);
                    if ((prePoolTracks[ri] & bit) == 0u && (newlyStartedTracks[ri] & bit) == 0u &&
                        (voicePool_.activeTracksMask(rackIndex) & bit) != 0u)
                    {
                        newlyStartedTracks[ri] = static_cast<std::uint16_t>(newlyStartedTracks[ri] | bit);
                        ++newTrackStarts;
                        stealRack = static_cast<std::int8_t>(rackIndex);
                        stealTrack = static_cast<std::int8_t>(trackIndex);
                    }
                }
            }
        }
        const int cap = voicePool_.softVoiceCap();
        const bool newStealTail = ! preStealTails && voicePool_.hasActiveStealTails();
        if (newStealTail || (newTrackStarts > 0 && preActiveVoices + newTrackStarts > cap)) [[unlikely]]
        {
            const int overflow = preActiveVoices + newTrackStarts - cap;
            const std::uint16_t stealCount = static_cast<std::uint16_t>(overflow > 0 ? overflow : 1);
            const std::uint32_t recCycles =
                (std::isfinite(lastMeasuredBlockCycles_) && lastMeasuredBlockCycles_ > 0.0)
                    ? static_cast<std::uint32_t>(std::min(lastMeasuredBlockCycles_, 4294967295.0))
                    : 0u;
            flightRecorder_->record(RtFlightEventKind::CrossTrackSteal, ctx_.blockIndex, recCycles,
                                    static_cast<std::uint16_t>(voicePool_.activeCount()),
                                    static_cast<std::uint16_t>(cap), stealRack, stealTrack, stealCount);
        }
    }
    else
    {
        router_.process();
    }
    perf_.afterRouter(router_);
    ribbon_.observe(router_.blockEvents(), router_.padState());
}

void Engine::stepModulation() noexcept
{
    auto& b = *b_;
    lfos_.process(ctx_, b.timing.scene, router_.blockEvents(), matrix_);
    motion_.process(ctx_, b.timing, matrix_);
    ribbon_.publish(matrix_);
    const int focused = ribbon_.focusedRack();
    ribbon_.collectStripMods(
        [this](int rack, int track, const mod::StripPlugMod& ev) noexcept {
            if (auto* inst = sources_.instrument(rack, track); inst != nullptr)
                inst->pushStripMod(ev);
        },
        [this](int fxSlot, const mod::StripPlugMod& ev) noexcept {
            stripModBus_.pushFx(fxSlot, ev);
        },
        sources_.pluginTracksMask(focused));
    seq::applyFxLocks(router_, fx_);
    matrix_.applyBlock(fx_, modSink_);
}

::fx::ProcessContext Engine::fxContext() const noexcept
{
    ::fx::ProcessContext pc {};
    pc.sampleRate = config_.sampleRate;
    pc.bpm = ctx_.bpm;
    pc.transportRunning = ctx_.playing;
    pc.ppqStart = ctx_.ppqStart; // a hosted effect's CLAP transport
    // The Ducker feed (FX-1240…1242): the router's rule — unmuted On / Half hits only, the later one in frame order.
    pc.triggerMask = router_.duckMask();
    pc.triggerOffset.fill(-1);
    for (std::uint32_t m = pc.triggerMask; m != 0; m &= m - 1)
    {
        const int t = __builtin_ctz(m);
        pc.triggerOffset[static_cast<std::size_t>(t)] = static_cast<std::int16_t>(router_.duckFrame(t));
    }
    const int focused = router_.focusedRack();
    pc.midiTrackMask = static_cast<std::uint16_t>(router_.midiOutMask(focused) & ~router_.as1Mask(focused));
    return pc;
}

bool Engine::canFastIdleMultiRack(std::uint16_t keepAliveRacks, bool mixerSettling) const noexcept
{
    return ! mixerSettling && sleepingRacks_ == 0xFFFFu && voicePool_.activeScenesMask() == 0 &&
           sources_.voicePool() != nullptr && sources_.pluginRacksMask() == 0 && sources_.thruRacksMask() == 0 &&
           ! mixer_.hasAnyBusyRampsOrMutes() && ! fx_.anyAwake() && ! xyFx_.running() && ! xyFx_.engaged() &&
           keepAliveRacks == 0 && sidechainGraph_->ghostKeyRacksMask() == 0 && router_.blockEvents().empty() &&
           ! ribbon_.scratchActive();
}

void Engine::stepTracks() noexcept
{
    auto& b = *b_;
    b.auxActive = false; // the aux writers of this block (preview, metronome) start from nothing
    b.phonesAuxActive = false;
    b.masterAuxActive = false;
    const std::uint32_t mixRev = mixer_.gatesRevision();
    if (mixRev != lastMixerGatesRev_) [[unlikely]]
    {
        lastMixerGatesRev_ = mixRev;
        const std::uint16_t curAudibleRacks = mixer_.audibleRackMask();
        bool audibilityChanged = (curAudibleRacks != lastAudibleRackMask_);
        if (audibilityChanged)
            lastAudibleRackMask_ = curAudibleRacks;
        for (int r = 0; r < kScenes; ++r)
        {
            const std::uint16_t m = mixer_.audibleMask(r);
            if (m != lastAudibleTracksMask_[static_cast<std::size_t>(r)])
            {
                lastAudibleTracksMask_[static_cast<std::size_t>(r)] = m;
                audibilityChanged = true;
            }
        }
        if (audibilityChanged)
        {
            mixerSettleBlocks_ = 3;
            std::array<std::uint16_t, base::kRacks> mutedTracks {};
            for (int r = 0; r < base::kRacks; ++r)
                mutedTracks[static_cast<std::size_t>(r)] =
                    static_cast<std::uint16_t>(~lastAudibleTracksMask_[static_cast<std::size_t>(r)]);
            sidechainGraph_->setMutedMask(static_cast<std::uint16_t>(~curAudibleRacks), mutedTracks);
        }
    }
    const bool mixerSettling = mixerSettleBlocks_ > 0;
    if (mixerSettling)
        --mixerSettleBlocks_;

    fx_.beginBlock(fxContext(), ctx_.startedThisBlock);
    sidechainGraph_->beginBlock();

    // Advance AFS BEFORE reading keepAliveRacksMask() (ADR-DSP-LIFECYCLE §4.4.3: eliminates 1-block lag).
    using model::input::kInReturnL, model::input::kInReturnR;
    afs_.beginBlock(filterSendPort_, b.inputs[kInReturnL], b.inputs[kInReturnR]);

    // Muted-Rack FX tail cleanup (ADR-TWL-05 §5.3): clear FX tails ONCE when a rack mute settles Closed
    // (never re-arming killPhase_ on every block, which would pin muted racks awake at 100% FX CPU).
    {
        const std::uint16_t keepRacks = afs_.keepAliveRacksMask();
        const std::uint16_t ghostRacks = sidechainGraph_->ghostKeyRacksMask();
        const std::uint16_t gatedRacks = static_cast<std::uint16_t>(~emitRacksMask_);
        std::uint16_t settledMutedNow = 0;
        for (std::uint32_t gm = gatedRacks; gm != 0; gm &= gm - 1)
        {
            const int r = __builtin_ctz(gm);
            if (((keepRacks >> r) & 1u) != 0 || ((ghostRacks >> r) & 1u) != 0)
                continue;
            if (mixer_.rackMuteSettledClosed(r))
            {
                const auto bit = static_cast<std::uint16_t>(1u << r);
                settledMutedNow = static_cast<std::uint16_t>(settledMutedNow | bit);
                if ((mutedClearedRacks_ & bit) == 0u && fx_.anyActive() &&
                    (! fx_.rackIdle(r) || ! fx_.rackTracksIdle(r)))
                {
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
                    assert(mixer_.rackMuteSettledClosed(r) && "clearMutedRack invoked before mute ramp settled");
#endif
                    fx_.clearMutedRack(r);
                }
            }
        }
        mutedClearedRacks_ = settledMutedNow;
    }

    const auto govIn = voice::stretch::governorInput(fx_);
    stretch_.beginBlock(govIn);
    const int focused = focusedRack();
    const bool fxActiveAny = fx_.anyActive();
    const bool afsHookNeed = afs_.needsHook();
    if (fxActiveAny || fxHooksDirty_)
    {
        fx_.fillHooks(hooks_);
        fxHooksDirty_ = fxActiveAny;
    }
    xyFx_.setContext(&fx_.context());
    xyFx_.setBlock(&ctx_);
    hooks_.xyFx = (xyFx_.running() || xyFx_.engaged() || xyFx_.needsHistoryWrite()) ? &xyFx_ : nullptr;
    if (afsHookNeed)
    {
        afs_.wrapHooks(hooks_, focused);
        fxHooksDirty_ = true;
    }
    const std::uint16_t keepAliveRacks = afsHookNeed ? afs_.keepAliveRacksMask() : 0u;
    if (afs_.targetKind() == model::AfsTargetKind::Rack && (afs_.active() || afs_.crossfading()) &&
        afs_.targetRack() >= 0 && afs_.targetRack() < kRackBuses)
    {
        const auto ri = static_cast<std::size_t>(afs_.targetRack());
        auto& ah = rackAfsHooks_[ri];
        ah.inner = hooks_.rackFx[ri];
        hooks_.rackFx[ri] = &ah;
        fxHooksDirty_ = true;
    }
    if (afs_.dipActive())
    {
        for (std::uint16_t rm = keepAliveRacks; rm != 0;
             rm = static_cast<std::uint16_t>(rm & static_cast<std::uint16_t>(rm - 1u)))
        {
            const int r = std::countr_zero(rm);
            if (r >= kRackBuses)
                break;
            auto& ah = rackAfsHooks_[static_cast<std::size_t>(r)];
            if (hooks_.rackFx[static_cast<std::size_t>(r)] != &ah)
            {
                ah.inner = hooks_.rackFx[static_cast<std::size_t>(r)];
                hooks_.rackFx[static_cast<std::size_t>(r)] = &ah;
            }
        }
        fxHooksDirty_ = true;
    }

    if (canFastIdleMultiRack(keepAliveRacks, mixerSettling))
    {
        mixer_.beginTracks(b);
        if (auto* fj = slots_.forkJoin(); fj != nullptr)
            fj->recordSkippedWorker();
        b.activeTracks = 0;
        b.activeTracksMask.fill(0);
        b.activeRacksMask = 0;
        const bool busFxActive = (! fx_.sendAIdle() && ! mixer_.sendASleeping()) ||
                                 (! fx_.sendBIdle() && ! mixer_.sendBSleeping()) ||
                                 (! fx_.masterIdle() && ! mixer_.masterFxSleeping());
        b.activeScenesMask = busFxActive ? static_cast<std::uint16_t>(1u << focused) : 0u;
        blockGovIn_ = govIn;
        blockFastIdle_ = true;
        blockBusFxActive_ = busFxActive;
        return;
    }

    const bool scratchMode = ribbon_.scratchActive();
    const float scratchPos = ribbon_.scratchPos01();
    const bool scratchContact = ribbon_.scratchContact();
    const bool scratchHold = ribbon_.scratchHold();
    const bool scratchDirect = ribbon_.scratchDirect();
    const std::uint16_t scratchTargets = ribbon_.scratchTargets();
    voicePool_.prepareBlock(ctx_.bpm, stretch_, focused, scratchMode, scratchPos, scratchContact, scratchHold,
                            scratchDirect, scratchTargets);

    std::array<std::uint16_t, kScenes> triggeredMasks {};
    std::uint16_t triggeredRacks = 0;
    for (const auto& ev : router_.blockEvents())
    {
        const int r = ev.rack & (kScenes - 1);
        const int t = ev.track & (kTracks - 1);
        triggeredMasks[static_cast<std::size_t>(r)] =
            static_cast<std::uint16_t>(triggeredMasks[static_cast<std::size_t>(r)] | (1u << t));
        triggeredRacks = static_cast<std::uint16_t>(triggeredRacks | (1u << r));
        idleBlocks_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)] = 0;
        sleepingTracks_[static_cast<std::size_t>(r)] =
            static_cast<std::uint16_t>(sleepingTracks_[static_cast<std::size_t>(r)] & ~(1u << t));
        sleepingRacks_ = static_cast<std::uint16_t>(sleepingRacks_ & ~(1u << r));
    }

    std::uint16_t fxTrackRacks = 0;
    if (fx_.allocatedChainsMask() != 0)
    {
        const auto& sm = fx_.sparseActiveSlotsMask();
        std::uint64_t trackWords = 0;
        for (int w = 0; w < (fxbank::kSparseInsertSlots >> 6); ++w)
            trackWords |= sm[static_cast<std::size_t>(w)];
        if (trackWords != 0)
        {
            for (int r = 0; r < kScenes; ++r)
                if (! fx_.rackTracksSleeping(r))
                    fxTrackRacks = static_cast<std::uint16_t>(fxTrackRacks | (1u << r));
        }
    }

    std::uint16_t rackFxActiveMask = 0;
    for (int r = 0; r < kRackBuses; ++r)
        if (hooks_.rackFx[static_cast<std::size_t>(r)] != nullptr)
            rackFxActiveMask = static_cast<std::uint16_t>(rackFxActiveMask | (1u << r));

    const std::uint16_t awakeRacks = static_cast<std::uint16_t>(~sleepingRacks_);
    const std::uint16_t poolRacks = voicePool_.activeScenesMask();
    const std::uint16_t pluginRacks = sources_.pluginRacksMask();
    const std::uint16_t thruRacks = sources_.thruRacksMask();
    const std::uint16_t ghostRacks = sidechainGraph_->ghostKeyRacksMask();
    const std::uint16_t candidateRacks = static_cast<std::uint16_t>(
        awakeRacks | poolRacks | pluginRacks | thruRacks | keepAliveRacks | ghostRacks | triggeredRacks |
        fxTrackRacks | mixer_.unsettledRacksMask());

    const bool hasFj = slots_.forkJoin() != nullptr;
    std::array<std::uint16_t, kScenes> awakeMasks {};
    std::array<std::uint16_t, kScenes> keepAliveMasks {};
    std::array<std::uint16_t, kScenes> ghostMasks {};
    std::array<std::uint16_t, kScenes> preFxTrackMasks {};
    std::array<std::array<std::uint16_t, kTracks>, kScenes> trackCosts {};
    std::array<std::uint16_t, kRackBuses> rackCosts {};
    std::uint16_t workRacksMask = 0;

    for (std::uint16_t rm = candidateRacks; rm != 0;
         rm = static_cast<std::uint16_t>(rm & static_cast<std::uint16_t>(rm - 1u)))
    {
        const int r = std::countr_zero(rm);
        if (r >= kScenes)
            break;
        const auto ri = static_cast<std::size_t>(r);
        const std::uint16_t poolTrackMask = voicePool_.activeTracksMask(r);
        const std::uint16_t keepAlive = afs_.keepAliveMask(r);
        const std::uint16_t ghostMask = sidechainGraph_->ghostKeyMask(r);
        keepAliveMasks[ri] = keepAlive;
        ghostMasks[ri] = ghostMask;

        const bool checkThru = ((thruRacks >> r) & 1u) != 0;
        const bool checkPlugin = ((pluginRacks >> r) & 1u) != 0;
        const bool checkFx = ((fxTrackRacks >> r) & 1u) != 0;
        const bool hasTrig = ((triggeredRacks >> r) & 1u) != 0;
        const bool hasPool = ((poolRacks >> r) & 1u) != 0;
        const bool hasKeep = ((keepAliveRacks >> r) & 1u) != 0;
        const bool hasGhost = ((ghostRacks >> r) & 1u) != 0;
        const bool hasRamps = ((mixer_.unsettledRacksMask() >> r) & 1u) != 0;
        const bool rackMutedSettled =
            mixer_.rackMuteSettledClosed(r) && ! hasKeep && ! hasGhost && ! hasRamps && ! mixer_.rackRampsBusy(r) &&
            ! sidechainGraph_->hasSubscribedRackTap(r);

        if (! hasTrig && ! hasPool && ! checkThru && ! checkPlugin && ! checkFx && ! hasKeep && ! hasGhost &&
            ! hasRamps && sleepingTracks_[ri] == 0xFFFFu)
            continue;

        std::uint16_t trackMask = 0;
        std::uint16_t fxMask = 0;
        std::uint16_t rackCost = 0;
        for (int t = 0; t < kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            const auto type = sources_.type(r, t);
            const bool hasTrigger = ((triggeredMasks[ri] >> t) & 1u) != 0;
            const bool poolSounding = ((poolTrackMask >> t) & 1u) != 0;
            auto* inst = checkPlugin ? sources_.instrument(r, t) : nullptr;
            const bool pluginActive =
                inst != nullptr && (type == notes::TrackType::Plugin || inst->sounding());
            const bool fadingInst = checkPlugin && sources_.fadingInstruments(r, t) > 0;
            const bool thruActive = checkThru && type == notes::TrackType::Thru && sources_.thru(r, t).active();
            const bool fxActive = checkFx && ! rackMutedSettled && ! fx_.insertSleeping(r, t);
            const bool keepAliveBit = ((keepAlive >> t) & 1u) != 0;
            const bool ghostBit = ((ghostMask >> t) & 1u) != 0;
            if (fxActive)
                fxMask = static_cast<std::uint16_t>(fxMask | (1u << t));

            // Safe vol == 0 track culling (PR-E1C-1 T1.3): skip DSP when fader is settled at 0.0f with no active
            // pre-fader send, sidechain tap/ghost key, AFS route/keep-alive, active insert FX, or fading plugin.
            const bool scSub = sidechainGraph_->hasSubscribedTrackTap(r, t);
            const bool afsTrackRoute =
                afs_.dipActive() ||
                ((afs_.active() || afs_.crossfading()) && afs_.targetKind() == model::AfsTargetKind::Track &&
                 afs_.targetRack() == r && afs_.targetTrack() == t);
            const bool volZeroCulled = ! ghostBit && ! scSub && ! keepAliveBit && ! afsTrackRoute && ! fxActive &&
                                       ! fadingInst && mixer_.trackVolumeSettledZeroNoSend(r, t);
            if (volZeroCulled)
            {
                if (poolSounding)
                    voicePool_.cullTrack(r, t);
                mixer_.setTrackPeak(r, t, 0.0f);
                continue;
            }

            if (thruActive)
            {
                const auto& choice = sources_.thru(r, t).input();
                const float* inL = choice.left < kInputs ? b.inputs[static_cast<std::size_t>(choice.left)] : nullptr;
                const float* inR = choice.right < kInputs ? b.inputs[static_cast<std::size_t>(choice.right)] : nullptr;
                const float inPeak = (inL != nullptr && inR != nullptr)
                                         ? std::max(sanitizedPeak(inL, kBlockFrames), sanitizedPeak(inR, kBlockFrames))
                                         : 0.0f;
                if (inPeak > base::kIdleSleepThreshold)
                {
                    idleBlocks_[ri][ti] = 0;
                    sleepingTracks_[ri] = static_cast<std::uint16_t>(sleepingTracks_[ri] & ~(1u << t));
                    sleepingRacks_ = static_cast<std::uint16_t>(sleepingRacks_ & ~(1u << r));
                }
            }
            if (hasTrigger || fxActive || keepAliveBit || pluginActive || fadingInst || poolSounding)
            {
                idleBlocks_[ri][ti] = 0;
                sleepingTracks_[ri] = static_cast<std::uint16_t>(sleepingTracks_[ri] & ~(1u << t));
                sleepingRacks_ = static_cast<std::uint16_t>(sleepingRacks_ & ~(1u << r));
            }

            const bool sleeping = ((sleepingTracks_[ri] >> t) & 1u) != 0;
            const bool canSound =
                poolSounding || thruActive || pluginActive || fadingInst || fxActive || keepAliveBit || hasTrigger;
            if ((sleeping && ! ghostBit) || ! canSound)
                continue;

            trackMask = static_cast<std::uint16_t>(trackMask | (1u << t));
            if (hasFj)
            {
                std::uint16_t cost = 0;
                if (poolSounding)
                {
                    cost = static_cast<std::uint16_t>(cost + 2u);
                    if (sources_.stretching(r, t))
                        cost = static_cast<std::uint16_t>(cost + 4u);
                }
                else if (thruActive)
                {
                    cost = static_cast<std::uint16_t>(cost + 1u);
                }
                if (pluginActive || fadingInst)
                    cost = static_cast<std::uint16_t>(cost + 8u);
                if (fxActive)
                {
                    cost = static_cast<std::uint16_t>(cost + 1u);
                    const int chain = fx_.trackChainFor(r, t);
                    if (chain >= 0)
                        for (int u = 0; u < fxbank::kInsertUnits; ++u)
                            if (! fx_.physicalSlot(fxbank::sparseInsertSlot(chain, u)).idle())
                                cost = static_cast<std::uint16_t>(cost + 3u);
                }
                if (keepAliveBit || ghostBit)
                    cost = static_cast<std::uint16_t>(cost + 1u);
                trackCosts[ri][ti] = cost;
                rackCost = static_cast<std::uint16_t>(rackCost + cost);
            }
        }
        preFxTrackMasks[ri] = fxMask;
        awakeMasks[ri] = trackMask;
        if (trackMask != 0 || hasRamps)
        {
            workRacksMask = static_cast<std::uint16_t>(workRacksMask | (1u << r));
            if (hasFj)
                rackCosts[ri] = rackCost > 0 ? rackCost : 1u;
        }
    }

    mixer_.beginTracks(b);
    b.activeTracks = 0;
    voicePool_.setDeferredReap(hasFj);
    const int activeRackCount = std::popcount(workRacksMask);
    if (activeRackCount == 0)
    {
        if (hasFj)
            slots_.forkJoin()->recordSkippedWorker();
    }
    else if (activeRackCount == 1)
    {
        const int singleRack = std::countr_zero(workRacksMask);
        const auto sri = static_cast<std::size_t>(singleRack);
        const std::uint32_t helper = hasFj ? mix::computeHelperPartition(trackCosts[sri]) : 0u;
        slots_.processSingleRack(singleRack, b, awakeMasks[sri], keepAliveMasks[sri], ghostMasks[sri], helper);
    }
    else
    {
        if (hasFj && ! sidechainGraph_->hasActiveEdges())
        {
            slots_.processMultiRack(workRacksMask, b, awakeMasks, keepAliveMasks, ghostMasks, trackCosts);
        }
        else
        {
            const std::uint32_t rackHelper = hasFj ? mix::computeRackHelperPartition(rackCosts) : 0u;
            slots_.processMultiRack(workRacksMask, b, awakeMasks, keepAliveMasks, ghostMasks, rackHelper);
        }
    }
    if (hasFj)
    {
        voicePool_.reapFinished();
        voicePool_.setDeferredReap(false);
    }

    fx_.claimTailRacks(b);
    rackFxActiveMask = 0;
    for (int r = 0; r < kRackBuses; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        if (hooks_.rackFx[ri] == nullptr)
            continue;
        const bool rackAfsRoute =
            ((keepAliveRacks >> r) & 1u) != 0 ||
            (afs_.targetKind() == model::AfsTargetKind::Rack && (afs_.active() || afs_.crossfading()) &&
             afs_.targetRack() == r);
        const bool hasRackAudio = ((b.activeRacksMask >> r) & 1u) != 0;
        if (! hasRackAudio && ! rackAfsRoute && (mixer_.rackMuteSettledClosed(r) || fx_.rackSleeping(r)))
        {
            hooks_.rackFx[ri] = nullptr;
            fxHooksDirty_ = true;
            continue;
        }
        rackFxActiveMask = static_cast<std::uint16_t>(rackFxActiveMask | (1u << r));
    }
    const bool parallelRackFx =
        hasFj && slots_.forkJoin()->hasWorker() && std::popcount(static_cast<unsigned>(rackFxActiveMask)) >= 2;
    if (parallelRackFx)
        fx_.setParallelProcessing(true);
    mixer_.processRacks(b, hooks_, slots_.forkJoin());
    if (parallelRackFx)
    {
        fx_.commitParallelSlotUpdates();
        fx_.setParallelProcessing(false);
    }

    const std::uint16_t postPoolRacks = voicePool_.activeScenesMask();
    b.activeTracksMask.fill(0);
    std::uint16_t scenesMask = 0;
    const std::uint16_t sleepUpdateMask =
        static_cast<std::uint16_t>(candidateRacks | workRacksMask | rackFxActiveMask | postPoolRacks);

    for (std::uint16_t rm = sleepUpdateMask; rm != 0;
         rm = static_cast<std::uint16_t>(rm & static_cast<std::uint16_t>(rm - 1u)))
    {
        const int r = std::countr_zero(rm);
        if (r >= kScenes)
            break;
        const auto ri = static_cast<std::size_t>(r);
        const std::uint16_t awakeM = awakeMasks[ri];
        const std::uint16_t poolM = voicePool_.activeTracksMask(r);
        const bool rackMutedSettled =
            mixer_.rackMuteSettledClosed(r) && ((keepAliveRacks >> r) & 1u) == 0 &&
            ((ghostRacks >> r) & 1u) == 0 && ((mixer_.unsettledRacksMask() >> r) & 1u) == 0 &&
            ! mixer_.rackRampsBusy(r) && ! sidechainGraph_->hasSubscribedRackTap(r);
        for (int t = 0; t < kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            const bool rendered = ((awakeM >> t) & 1u) != 0;
            const bool fxActive = ! rackMutedSettled &&
                ((((preFxTrackMasks[ri] | keepAliveMasks[ri]) >> t) & 1u) != 0 || ! fx_.insertSleeping(r, t));
            const bool triggered = ((triggeredMasks[ri] >> t) & 1u) != 0;
            const bool poolOn = ((poolM >> t) & 1u) != 0;
            if (triggered || fxActive || poolOn)
            {
                idleBlocks_[ri][ti] = 0;
                sleepingTracks_[ri] = static_cast<std::uint16_t>(sleepingTracks_[ri] & ~(1u << t));
                continue;
            }
            if (! rendered)
            {
                idleBlocks_[ri][ti] = kIdleSleepHoldBlocks;
                sleepingTracks_[ri] = static_cast<std::uint16_t>(sleepingTracks_[ri] | (1u << t));
                continue;
            }
            const float peak = mixer_.trackPeak(r, t);
            if (! dsp::isSilentBelow(peak, base::kIdleSleepThreshold))
            {
                idleBlocks_[ri][ti] = 0;
                sleepingTracks_[ri] = static_cast<std::uint16_t>(sleepingTracks_[ri] & ~(1u << t));
            }
            else
            {
                auto& hold = idleBlocks_[ri][ti];
                if (hold < kIdleSleepHoldBlocks)
                    ++hold;
                if (hold >= kIdleSleepHoldBlocks)
                    sleepingTracks_[ri] = static_cast<std::uint16_t>(sleepingTracks_[ri] | (1u << t));
            }
        }
        const std::uint16_t awakeRendered = static_cast<std::uint16_t>(awakeM & ~sleepingTracks_[ri]);
        b.activeTracksMask[ri] = static_cast<std::uint16_t>(awakeRendered | poolM);

        const bool rackFxAsleep = rackMutedSettled || (fx_.rackSleeping(r) && fx_.rackTracksSleeping(r));
        const bool rackReadySleep =
            sleepingTracks_[ri] == 0xFFFFu && rackFxAsleep &&
            ! mixer_.rackRampsBusy(r) && ((mixer_.unsettledRacksMask() >> r) & 1u) == 0 &&
            ((keepAliveRacks >> r) & 1u) == 0 && ((ghostRacks >> r) & 1u) == 0 &&
            ((postPoolRacks >> r) & 1u) == 0 && ((pluginRacks >> r) & 1u) == 0;
        if (rackReadySleep)
            sleepingRacks_ = static_cast<std::uint16_t>(sleepingRacks_ | (1u << r));
        else
            sleepingRacks_ = static_cast<std::uint16_t>(sleepingRacks_ & ~(1u << r));

        if (b.activeTracksMask[ri] != 0 || ((sleepingRacks_ >> r) & 1u) == 0)
            scenesMask = static_cast<std::uint16_t>(scenesMask | (1u << r));
    }

    const bool busFxActive = (! fx_.sendAIdle() && ! mixer_.sendASleeping()) ||
                             (! fx_.sendBIdle() && ! mixer_.sendBSleeping()) ||
                             (! fx_.masterIdle() && ! mixer_.masterFxSleeping());
    if (busFxActive)
        scenesMask = static_cast<std::uint16_t>(scenesMask | (1u << focused));
    b.activeScenesMask = scenesMask;

    blockGovIn_ = govIn;
    blockFastIdle_ = false;
    blockBusFxActive_ = false;
}

void Engine::stepSend() noexcept { mixer_.processSend(*b_, hooks_); }

void Engine::stepMaster() noexcept
{
    auto& b = *b_;
    outputs_.monitor(b, mixer_);
    b.phonesAuxActive = false;
    if (preview_.active())
    {
        if (previewPhonesOnly_ && outputs_.hasPhones())
        {
            b.phonesAux.clear();
            preview_.render(b.phonesAux.l, b.phonesAux.r);
            b.phonesAuxActive = true;
        }
        else
        {
            if (! b.auxActive)
                b.aux.clear();
            preview_.render(b.aux.l, b.aux.r);
            b.auxActive = true;
        }
    }
    transport_.renderClick(ctx_, b, metronomeMonitor_, outputs_.hasPhones());
    // SSOT-06: the master's idle sleep respects the XY FX's own sleep state, so a sleeping or idle XY FX no
    // longer blocks the master's idle sleep permanently while its hook is installed.
    hooks_.xyFxAwake = ! xyFx_.sleeping() || xyFx_.running() || xyFx_.engaged();
    mixer_.processMaster(b, hooks_);
    const bool afsMasterKeepAlive = afs_.keepAliveMaster();
    // The XY FX's bus-sleep signal is the master's own idle state (SSOT-06), never its XY-induced awakeness:
    // setBusSleeping(false) resets the XY FX's idle drain, and hasActiveAudio() is true exactly while the XY
    // FX keeps the master awake, so feeding it back here would wedge both awake on each other.
    xyFx_.setBusSleeping(mixer_.masterIdleForXy() && ! xyFx_.running() && ! xyFx_.engaged() &&
                         ! afsMasterKeepAlive);
    const bool afsIdle = ! afs_.needsHook() && ! afsMasterKeepAlive;
    if (mixer_.hasActiveAudio() || ! afsIdle)
        afs_.processMaster(b); // MASTER → ANALOG FILTER → MAIN OUT (and the DRIVE gain on the master with ACTIVE off)
    sidechainGraph_->endBlock();
}

void Engine::stepOutputs() noexcept { outputs_.process(*b_, mixer_); }

void Engine::stepTaps() noexcept
{
    auto& b = *b_;
    outputs_.output(b);
    afs_.routeOutputs(b);
    afs_.endBlock();
    for (int c = 0; c < kOutputs; ++c)
    {
        const float* p = b.port[static_cast<std::size_t>(c)];
        float* direct = directOut_[static_cast<std::size_t>(c)];
        if (direct != nullptr)
        {
            if (p != nullptr)
                std::memcpy(direct, p, sizeof(float) * kBlockFrames);
            else
                std::memset(direct, 0, sizeof(float) * kBlockFrames);
            continue;
        }
        outValid_[static_cast<std::size_t>(c)] = p != nullptr;
        if (p != nullptr)
            std::memcpy((*outBlock_)[static_cast<std::size_t>(c)].data(), p, sizeof(float) * kBlockFrames);
    }
    sampling_.capture(ctx_, b, outputs_.resampleTap(0), outputs_.resampleTap(1), transport_.startFrame());
}
} // namespace engine
