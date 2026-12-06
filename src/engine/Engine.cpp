#include "engine/Engine.h"

#include "dsp/BlockOps.h"
#include "dsp/SampleBuffer.h"
#include "fx/FxMode.h"

#include "engine/seq/FxLocks.h"
#include "fx/EffectRegistry.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace engine
{
namespace
{
float sanitizedPeak(const float* x, int n) noexcept
{
    if (x == nullptr)
        return 0.0f;
    float peak = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float v = x[i];
        if (! std::isfinite(v))
            continue;
        const float a = v < 0.0f ? -v : v;
        if (a >= base::kDenormalThreshold && a > peak)
            peak = a;
    }
    return peak;
}
} // namespace
Engine::Engine() // rt-ok: message thread (the engine's buffers are allocated once, here)
    : fxScenesStore_(std::make_unique<std::array<fxbank::FxSlotState, kScenes>>()), // rt-ok: constructor
      fxScenes_(*fxScenesStore_),
      sidechainGraph_(std::make_unique<fxbank::SidechainGraph>()) // rt-ok: constructor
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
    sidechainGraph_->clear();
    fx_.setSidechainGraph(sidechainGraph_.get());
    mixer_.setSidechainGraph(sidechainGraph_.get());
    slots_.setSidechainGraph(sidechainGraph_.get());
    governor_.reset();
    voicePool_.setSoftVoiceCap(base::kGlobalVoices);
    slots_.attach(&sources_, &fx_, &mixer_);
    slots_.setVoicePool(&voicePool_);
    slots_.setScene(0);
    slots_.setAwakeMask(mix::TrackSlots::kAllTracks);
    slots_.setHelperTracks(0); // H-7: idle-gating until helper tracks become active
    idleBlocks_.fill(0);
    sleepingTracks_ = 0;
    lastAudibleMask_ = mixer_.audibleMask();
    lastAudibleRackMask_ = mixer_.audibleRackMask();
    emitRacksMask_ = 0xFFFFu;
    prevEmitRacksMask_ = 0xFFFFu;
    mixerSettleBlocks_ = 0;
    b_->activeScenesMask = 0;
    b_->activeTracksMask.fill(0);
    b_->activeRacksMask = 0;
    b_->activeTrackPattern.fill(0);
    feedAcc_.sceneTriggeredMask = 0;
    outputs_.prepare(fs);
    outputs_.setTopology(config.topology);
    afs_.prepare(fs, config.topology.analogLoop || config.topology.invertAnalogReturn);
    afs_.setLoopLatencyFrames(config.topology.analogLoopLatencyFrames);
    sampling_.prepare(fs);
    midi_.prepare(fs);
    framesOut_ = 0;
    ctx_ = {};
    ctx_.sampleRate = fs;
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
    if (s == currentScene())
        activateScene(s);
}

void Engine::activateScene(int s) noexcept
{
    s &= kScenes - 1;
    sources_.setFocusedRack(s);
    ribbon_.setFocusedRack(s);
    for (int t = 0; t < kTracks; ++t)
    {
        auto& src = sources_.sample(t);
        src.setSample(samples_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
        src.setPlayback(playback_.at(s, t));
        sources_.envelopes().setParams(t, env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)],
                                       ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm());
    }
    for (int t = 0; t < kTracks; ++t)
    {
        const voice::SliceMap* m = sliceMaps_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
        sources_.sample(t).setSliceMap(m);
        slicePads_.setMap(t, m);
    }
    for (int t = 0; t < kTracks; ++t) // the outgoing scene's instruments fade (InstrumentSource.h)
        sources_.setInstrument(t, instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)], true);
    for (int sl = 0; sl < fxbank::kFxSlots; ++sl) // PLUGIN slots: this scene's hosted effects (the others let go)
        fx_.setPlugin(sl, fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(sl)]);
    if (((installedScenes_ >> s) & 1u) != 0)
    {
        fx_.applyScene(fxScenes_[static_cast<std::size_t>(s)]);
        afs_.setConfig(afsScenes_[static_cast<std::size_t>(s)]); // AFS-007: the analog filter's routing per scene
    }
    mixer_.setScene(s, 0);
    outputs_.setScene(s);
    router_.setScene(s); // the new scene's track types, triggers, scales (and the MIDI stage's per-scene values)
    slots_.setScene(s);
    idleBlocks_.fill(0);
    sleepingTracks_ = 0;
    mixerSettleBlocks_ = 3;
}

void Engine::setFocusedRack(int rack) noexcept
{
    const int r = rack & (kScenes - 1);
    sources_.setFocusedRack(r);
    ribbon_.setFocusedRack(r);
    router_.setFocusedRack(r);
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
    auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    if (st.type != type)
    {
        st.type = static_cast<std::int8_t>(type < 0 ? -1 : type);
        st.optionMask = 0; // the old type's options do not apply to the new one
        for (auto& v : st.params)
            v = 0.0f;
        if (type >= 0)
            for (int k = 0; k < base::kKnobs; ++k)
                st.params[k] = fx_.stored(slot, type, k); // the bank's stored values of that type (FX-006)
    }
    if (s == currentScene())
        fx_.setType(slot, type);
}

void Engine::setFxBypass(int s, int slot, bool on) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].bypass = on ? 1 : 0;
    if (s == currentScene())
        fx_.setBypass(slot, on);
}

void Engine::setFxKnob(int s, int slot, int type, int k, float v01) noexcept
{
    if (! validFxSlot(slot) || k < 0 || k >= base::kKnobs)
        return;
    s &= kScenes - 1;
    auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    if (st.type == type)
        st.params[k] = v01 < 0.0f ? 0.0f : (v01 > 1.0f ? 1.0f : v01);
    if (s == currentScene())
        fx_.setKnob(slot, type, k, v01);
}

void Engine::setFxOption(int s, int slot, int type, int which, int v) noexcept
{
    if (! validFxSlot(slot) || which < 0 || which >= fxbank::kSlotOptions)
        return;
    s &= kScenes - 1;
    auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    if (st.type == type)
    {
        st.options[which] = static_cast<std::int16_t>(v);
        st.optionMask = static_cast<std::uint8_t>(st.optionMask | 1u << which);
    }
    if (s == currentScene())
        fx_.setOption(slot, type, which, v);
}

void Engine::setFxSidechain(int s, int slot, model::SidechainSource src) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    const auto clamped = src.clamped();
    fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].sidechain = clamped;
    if (s == currentScene())
        fx_.setSidechain(slot, clamped);
}

void Engine::setFxMode(int s, int mode) noexcept
{
    s &= kScenes - 1;
    fxScenes_[static_cast<std::size_t>(s)].fxMode = static_cast<std::uint8_t>(mode);
    if (s == currentScene())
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

void Engine::setFxPlugin(int s, int slot, fxbank::FxPlugin* node) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(slot)] = node;
    if (s == currentScene())
        fx_.setPlugin(slot, node);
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
    if (mixer_.stripOutputMask() == 0 && ! mixer_.hasActiveAudio() && ! afs_.looping() && mixer_.meters().clip == 0)
        return;
    const auto& m = mixer_.meters();
    for (int k = 0; k < mix::kMeters; ++k)
        for (int c = 0; c < 2; ++c)
            feedAcc_.peak[k][c] = std::max(feedAcc_.peak[k][c], m.peak[k][c]);
    feedAcc_.clip |= m.clip;
}

void Engine::publishFeed() noexcept
{
    for (int t = 0; t < kTracks; ++t)
        feedAcc_.position[static_cast<std::size_t>(t)] = sources_.playPosition(focusedRack(), t);
    feedAcc_.ppq = transport_.ppq();
    feedAcc_.patternStartPpq = b_->timing.patternStartPpq;
    {
        // The playhead is what is heard: the render's position less the output latency (the MIDI clock's lead).
        const auto& a = midi_.clock().anchor();
        const double lead = midi_.clock().synthetic() || a.nsPerFrame <= 0.0
                                ? 0.0
                                : static_cast<double>(a.leadNs) / a.nsPerFrame;
        const double ppf = transport_.bpm() / (60.0 * config_.sampleRate);
        feedAcc_.heardPpq = transport_.playing() ? std::max(0.0, feedAcc_.ppq - lead * ppf) : feedAcc_.ppq;
    }
    feedAcc_.bpm = static_cast<float>(transport_.bpm());
    feedAcc_.playing = transport_.playing();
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
    feedAcc_.activeVoices = static_cast<std::uint16_t>(voicePool_.activeCount());
    feedAcc_.dspHigh = governor_.dspHigh();
    feedAcc_.dspLoad = governor_.load();
    feed_.store(feedAcc_);
    feedAcc_.sceneTriggeredMask = 0;
    feedAcc_.clip = 0;
    for (auto& k : feedAcc_.peak)
        k[0] = k[1] = 0.0f;
}

// ---- one engine block ----

void Engine::processBlock() noexcept
{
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
    ++ctx_.blockIndex;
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
            sidechainGraph_->clear();
            preview_.stop();
            break;
    }
    chain_.process(ctx_, b.timing, switcher_, chainPlan_);
    arranger_.process(ctx_, b.timing, switcher_, transport_, arrangementPlan_);
    const auto r = switcher_.process(ctx_, b.timing, transport_, mixer_, events_);
    sequencer_.syncPatternsFrom(switcher_);
    const std::uint16_t emitMask =
        static_cast<std::uint16_t>(mixer_.audibleRackMask() & switcher_.playingRacksMask());
    const std::uint16_t gatedEdges = static_cast<std::uint16_t>(prevEmitRacksMask_ & ~emitMask);
    for (std::uint32_t m = gatedEdges; m != 0; m &= m - 1)
        voicePool_.releaseRack(__builtin_ctz(m), 0);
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
    router_.process();
    for (const auto& e : router_.blockEvents())
    {
        if (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half)
        {
            const int rackIndex = e.rack & (kScenes - 1);
            feedAcc_.sceneTriggeredMask =
                static_cast<std::uint16_t>(feedAcc_.sceneTriggeredMask | (1u << rackIndex));
        }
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
    std::uint16_t midi = 0;
    for (int t = 0; t < kTracks; ++t)
        if (sources_.type(t) == notes::TrackType::Midi)
            midi = static_cast<std::uint16_t>(midi | 1u << t);
    pc.midiTrackMask = midi;
    return pc;
}

bool Engine::canFastIdleTracks(std::uint16_t insertActiveMask, std::uint16_t rackActiveMask, std::uint32_t keepAlive,
                               bool mixerSettling) const noexcept
{
    if (mixerSettling || sleepingTracks_ != 0xFFFFu || voicePool_.activeScenesMask() != 0 ||
        sources_.pluginRacksMask() != 0 || ribbon_.scratchActive() || ! router_.blockEvents().empty() ||
        keepAlive != 0 || insertActiveMask != 0 || rackActiveMask != 0)
        return false;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto type = sources_.type(t);
        if (type == notes::TrackType::Thru ||
            (type == notes::TrackType::Plugin && sources_.instrument(t) != nullptr) ||
            sources_.sounding(t) || sources_.sample(t).voice().deferred() ||
            sources_.sample(t).masterTempoStarts() > 0 ||
            hooks_.insert[static_cast<std::size_t>(t)] != nullptr)
            return false;
    }
    return true;
}

void Engine::stepTracks() noexcept
{
    auto& b = *b_;
    b.auxActive = false; // the aux writers of this block (preview, metronome) start from nothing
    const std::uint16_t curAudible = mixer_.audibleMask();
    const std::uint16_t curAudibleRacks = mixer_.audibleRackMask();
    if (curAudible != lastAudibleMask_ || curAudibleRacks != lastAudibleRackMask_)
    {
        lastAudibleMask_ = curAudible;
        lastAudibleRackMask_ = curAudibleRacks;
        mixerSettleBlocks_ = 3;
    }
    const bool mixerSettling = mixerSettleBlocks_ > 0;
    if (mixerSettling)
        --mixerSettleBlocks_;

    fx_.beginBlock(fxContext(), ctx_.startedThisBlock);
    sidechainGraph_->beginBlock();
    // Time stretch (step 8a): a queued backend swap, the governor (FX load + last block's MASTER TEMPO voices), the
    // tempo pair of every voice, and the priming budget handed out in track order before the parallel render.
    const auto govIn = voice::stretch::governorInput(fx_);
    stretch_.beginBlock(govIn);
    const int scene = router_.scene();
    fx_.fillHooks(hooks_);
    std::uint16_t insertActiveMask = 0;
    std::uint16_t rackActiveMask = 0;
    if (fx_.anyActive())
    {
        for (int t = 0; t < kTracks; ++t)
            if (hooks_.insert[static_cast<std::size_t>(t)] != nullptr)
                insertActiveMask = static_cast<std::uint16_t>(insertActiveMask | (1u << t));
        for (int r = 0; r < kRackBuses; ++r)
            if (hooks_.rackFx[static_cast<std::size_t>(r)] != nullptr)
                rackActiveMask = static_cast<std::uint16_t>(rackActiveMask | (1u << r));
    }
    // The analog filter (step 9 to 13): its ports this block, its track point around that track's inserts.
    using model::input::kInReturnL, model::input::kInReturnR;
    afs_.beginBlock(filterSendPort_, b.inputs[kInReturnL], b.inputs[kInReturnR]);
    afs_.wrapHooks(hooks_);
    const std::uint32_t keepAlive = afs_.keepAliveMask();

    if (canFastIdleTracks(insertActiveMask, rackActiveMask, keepAlive, mixerSettling))
    {
        mixer_.beginTracks(b);
        if (auto* fj = slots_.forkJoin(); fj != nullptr)
            fj->recordSkippedWorker();
        b.activeTracks = 0;
        b.activeTracksMask.fill(0);
        b.activeRacksMask = 0;
        const bool busFxActive = ! fx_.sendIdle() || ! fx_.masterIdle();
        b.activeScenesMask = busFxActive ? static_cast<std::uint16_t>(1u << scene) : 0u;
        if (busFxActive || governor_.load() > 0.0f || governor_.dspHigh()) [[unlikely]]
        {
            governor_.update({govIn, 0, 0, busFxActive ? stretch_.decision().predictedCycles : 0.0});
            voicePool_.setSoftVoiceCap(governor_.softVoiceCap());
        }
        return;
    }

    const bool scratchMode = ribbon_.scratchActive();
    const float scratchPos = ribbon_.scratchPos01();
    const bool scratchContact = ribbon_.scratchContact();
    const bool scratchHold = ribbon_.scratchHold();
    const bool scratchDirect = ribbon_.scratchDirect();
    const std::uint16_t scratchTargets = ribbon_.scratchTargets();
    voicePool_.prepareBlock(ctx_.bpm, stretch_, focusedRack(), scratchMode, scratchPos, scratchContact, scratchHold,
                            scratchDirect, scratchTargets);
    for (int t = 0; t < kTracks; ++t)
    {
        auto& src = sources_.sample(t);
        const bool scratch = scratchMode && ((scratchTargets & (1u << t)) != 0);
        src.voice().setScratch(scratch, scratchPos, scratchContact, scratchHold, scratchDirect);
        src.voice().setTempo(ctx_.bpm, stretch_.sampleTempo(scene, t));
        src.voice().grantPrimes(stretch_.grantPrimes(src.masterTempoStarts()));
    }
    const std::uint16_t poolTrackMask = voicePool_.activeTracksMask(scene);
    const bool hasFj = slots_.forkJoin() != nullptr;
    std::array<std::uint16_t, kTracks> costs {};
    std::uint32_t awakeMask = 0;
    const std::uint16_t fxOrKeepAliveMask = static_cast<std::uint16_t>(insertActiveMask | (keepAlive & 0xFFFFu));
    std::uint16_t triggeredMask = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const auto type = sources_.type(t);
        const bool hasTrigger = router_.hits(t) != 0;
        const bool poolSounding = ((poolTrackMask >> t) & 1u) != 0;
        const bool sampleSounding = sources_.sample(t).sounding();
        const bool pluginActive = type == notes::TrackType::Plugin && sources_.instrument(t) != nullptr;
        const bool fadingInst = sources_.fadingInstruments(t) > 0;
        const bool thruActive = type == notes::TrackType::Thru && sources_.thru(t).active();
        const bool fxActive = ((insertActiveMask >> t) & 1u) != 0;
        const bool keepAliveBit = ((keepAlive >> t) & 1u) != 0;
        if (hasTrigger)
            triggeredMask = static_cast<std::uint16_t>(triggeredMask | (1u << t));

        if (thruActive)
        {
            const auto& choice = sources_.thru(t).input();
            const float* inL = choice.left < kInputs ? b.inputs[static_cast<std::size_t>(choice.left)] : nullptr;
            const float* inR = choice.right < kInputs ? b.inputs[static_cast<std::size_t>(choice.right)] : nullptr;
            const float inPeak = (inL != nullptr && inR != nullptr)
                                     ? std::max(sanitizedPeak(inL, kBlockFrames), sanitizedPeak(inR, kBlockFrames))
                                     : 0.0f;
            if (inPeak > base::kIdleSleepThreshold)
            {
                idleBlocks_[ti] = 0;
                sleepingTracks_ = static_cast<std::uint16_t>(sleepingTracks_ & ~(1u << t));
            }
        }
        if (hasTrigger || fxActive || keepAliveBit || pluginActive || fadingInst)
        {
            idleBlocks_[ti] = 0;
            sleepingTracks_ = static_cast<std::uint16_t>(sleepingTracks_ & ~(1u << t));
        }

        const bool sleeping = ((sleepingTracks_ >> t) & 1u) != 0;
        const bool canSound = sampleSounding || poolSounding || thruActive || pluginActive || fadingInst ||
                              fxActive || keepAliveBit || hasTrigger;
        if (sleeping || ! canSound)
        {
            costs[ti] = 0;
            continue;
        }

        awakeMask |= (1u << t);
        if (hasFj)
        {
            std::uint16_t cost = 0;
            const bool sounding = sources_.sounding(t) || poolSounding;
            const bool stretching =
                sources_.sample(t).voice().stretching() || sources_.sample(t).masterTempoStarts() > 0;
            if (sounding)
                cost = static_cast<std::uint16_t>(cost + 2u);
            else if (thruActive)
                cost = static_cast<std::uint16_t>(cost + 1u);
            if (pluginActive)
                cost = static_cast<std::uint16_t>(cost + 8u);
            if (stretching)
                cost = static_cast<std::uint16_t>(cost + 4u);
            if (fxActive)
            {
                cost = static_cast<std::uint16_t>(cost + 1u);
                for (int u = 0; u < fxbank::kInsertUnits; ++u)
                    if (! fx_.slot(fxbank::insertSlot(t, u)).idle())
                        cost = static_cast<std::uint16_t>(cost + 3u);
            }
            if (keepAliveBit)
                cost = static_cast<std::uint16_t>(cost + 1u);
            costs[ti] = cost;
        }
    }
    slots_.setScene(scene);
    slots_.setAwakeMask(awakeMask);
    // GlobalVoicePool::renderTrack uses shared scratch/mask state; keep active pool tracks on the main thread.
    const std::uint32_t helper =
        hasFj ? (mix::computeHelperPartition(costs) & ~static_cast<std::uint32_t>(poolTrackMask)) : 0u;
    slots_.setHelperTracks(helper);
    slots_.setKeepAlive(keepAlive);
    slots_.process(b, hooks_);
    fx_.claimTailRacks(b);
    mixer_.processRacks(b, hooks_, slots_.forkJoin());

    const std::uint16_t poolScenes = voicePool_.activeScenesMask();
    if (poolScenes != 0)
    {
        for (std::uint32_t ps = poolScenes; ps != 0; ps &= ps - 1)
        {
            const int s = __builtin_ctz(ps);
            if (s == scene)
                continue;
            for (std::uint32_t tm = voicePool_.activeTracksMask(s); tm != 0; tm &= tm - 1)
            {
                const int t = __builtin_ctz(tm);
                alignas(16) float tmpL[kBlockFrames] {};
                alignas(16) float tmpR[kBlockFrames] {};
                if (voicePool_.renderTrack(s, t, tmpL, tmpR))
                {
                    dsp::add(b.mainBus.l, tmpL, kBlockFrames);
                    dsp::add(b.mainBus.r, tmpR, kBlockFrames);
                }
            }
        }
    }

    std::uint16_t pluginRenderedScenes = 0;
    std::array<std::uint16_t, kScenes> pluginRenderedTracks {};
    const std::uint16_t pluginScenes = sources_.pluginRacksMask();
    if (pluginScenes != 0)
    {
        for (std::uint32_t ps = pluginScenes; ps != 0; ps &= ps - 1)
        {
            const int s = __builtin_ctz(ps);
            if (s == scene)
                continue;
            for (std::uint32_t tm = sources_.pluginTracksMask(s); tm != 0; tm &= tm - 1)
            {
                const int t = __builtin_ctz(tm);
                if (! sources_.sounding(s, t) && sources_.fadingInstruments(s, t) == 0 && router_.hits(s, t) == 0)
                    continue;
                alignas(16) float tmpL[kBlockFrames] {};
                alignas(16) float tmpR[kBlockFrames] {};
                if (sources_.render(s, t, b.inputs.data(), kInputs, tmpL, tmpR))
                {
                    dsp::add(b.mainBus.l, tmpL, kBlockFrames);
                    dsp::add(b.mainBus.r, tmpR, kBlockFrames);
                    pluginRenderedScenes = static_cast<std::uint16_t>(pluginRenderedScenes | (1u << s));
                    pluginRenderedTracks[static_cast<std::size_t>(s)] = static_cast<std::uint16_t>(
                        pluginRenderedTracks[static_cast<std::size_t>(s)] | (1u << t));
                }
            }
        }
    }

    const std::uint16_t postPoolScenes = voicePool_.activeScenesMask();
    if (awakeMask == 0 && b.activeTracks == 0 && postPoolScenes == 0 && pluginRenderedScenes == 0 &&
        sleepingTracks_ == 0xFFFFu)
    {
        b.activeTracksMask.fill(0);
        b.activeRacksMask = 0;
        b.activeScenesMask = (! fx_.sendIdle() || ! fx_.masterIdle()) ? static_cast<std::uint16_t>(1u << scene) : 0u;
        return;
    }

    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const bool rendered = ((b.activeTracks >> t) & 1u) != 0;
        const bool fxActive = ((fxOrKeepAliveMask >> t) & 1u) != 0 || ! fx_.insertIdle(t);
        const bool triggered = ((triggeredMask >> t) & 1u) != 0;
        if (triggered || fxActive)
        {
            idleBlocks_[ti] = 0;
            sleepingTracks_ = static_cast<std::uint16_t>(sleepingTracks_ & ~(1u << t));
            continue;
        }
        if (! rendered)
        {
            idleBlocks_[ti] = kIdleSleepHoldBlocks;
            sleepingTracks_ = static_cast<std::uint16_t>(sleepingTracks_ | (1u << t));
            continue;
        }
        const auto& pk = mixer_.meters().peak[ti];
        const float peak = std::isfinite(pk[0] + pk[1])
                               ? std::max(pk[0], pk[1])
                               : std::max(sanitizedPeak(b.track[ti].l, kBlockFrames),
                                          sanitizedPeak(b.track[ti].r, kBlockFrames));
        if (peak > base::kIdleSleepThreshold)
        {
            idleBlocks_[ti] = 0;
            sleepingTracks_ = static_cast<std::uint16_t>(sleepingTracks_ & ~(1u << t));
        }
        else
        {
            auto& hold = idleBlocks_[ti];
            if (hold < kIdleSleepHoldBlocks)
                ++hold;
            if (hold >= kIdleSleepHoldBlocks)
                sleepingTracks_ = static_cast<std::uint16_t>(sleepingTracks_ | (1u << t));
        }
    }

    b.activeTracksMask.fill(0);
    const std::uint16_t awakeRendered = static_cast<std::uint16_t>(b.activeTracks & ~sleepingTracks_);
    b.activeTracksMask[static_cast<std::size_t>(scene)] = awakeRendered;
    if (postPoolScenes != 0)
    {
        for (std::uint32_t ps = postPoolScenes; ps != 0; ps &= ps - 1)
        {
            const int s = __builtin_ctz(ps);
            b.activeTracksMask[static_cast<std::size_t>(s)] = static_cast<std::uint16_t>(
                b.activeTracksMask[static_cast<std::size_t>(s)] | voicePool_.activeTracksMask(s));
        }
    }
    if (pluginRenderedScenes != 0)
    {
        for (std::uint32_t ps = pluginRenderedScenes; ps != 0; ps &= ps - 1)
        {
            const int s = __builtin_ctz(ps);
            b.activeTracksMask[static_cast<std::size_t>(s)] = static_cast<std::uint16_t>(
                b.activeTracksMask[static_cast<std::size_t>(s)] | pluginRenderedTracks[static_cast<std::size_t>(s)]);
        }
    }
    std::uint16_t activeRacks = rackActiveMask;
    if (((mixer_.sceneHasRackBusMask() >> scene) & 1u) != 0)
    {
        for (std::uint32_t m = awakeRendered; m != 0; m &= m - 1)
        {
            const int t = __builtin_ctz(m);
            const int r = mixer_.trackRackBus(scene, t);
            if (r >= 0 && r < kRackBuses)
                activeRacks = static_cast<std::uint16_t>(activeRacks | (1u << r));
        }
    }
    b.activeRacksMask = activeRacks;

    std::uint16_t scenesMask = static_cast<std::uint16_t>(postPoolScenes | pluginRenderedScenes);
    if (awakeRendered != 0 || b.activeRacksMask != 0 || ! fx_.sendIdle() || ! fx_.masterIdle())
        scenesMask = static_cast<std::uint16_t>(scenesMask | (1u << scene));
    b.activeScenesMask = scenesMask;

    governor_.update({govIn, voicePool_.activeCount(), std::popcount(b.activeRacksMask), 0.0});
    voicePool_.setSoftVoiceCap(governor_.softVoiceCap());
}

void Engine::stepSend() noexcept { mixer_.processSend(*b_, hooks_); }

void Engine::stepMaster() noexcept
{
    auto& b = *b_;
    outputs_.monitor(b, mixer_);
    if (preview_.active()) // the preview clears aux: before the click, which adds to it
    {
        if (! b.auxActive)
            b.aux.clear();
        preview_.render(b.aux.l, b.aux.r);
        b.auxActive = true;
    }
    transport_.renderClick(ctx_, b);
    mixer_.processMaster(b, hooks_);
    const bool afsIdle = ! afs_.active() && ! afs_.dipping() && ! afs_.crossfading() && ! afs_.loop().pinging();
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
