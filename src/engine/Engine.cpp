#include "engine/Engine.h"

#include "base/os/Fpu.h"
#include "base/os/Time.h"
#include "engine/seq/FxLocks.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>

namespace engine
{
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
    feedAcc_.focusedTrackOriginPpq = sequencer_.trackOriginPpq(focusedRack(), focusedTrack());
    {
        // The playhead is what is heard: the render's position less the output latency (the MIDI clock's lead).
        const auto& a = midi_.clock().anchor();
        const double lead =
            midi_.clock().synthetic() || a.nsPerFrame <= 0.0 ? 0.0 : static_cast<double>(a.leadNs) / a.nsPerFrame;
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
    const std::uint32_t switcherGen = switcher_.mapGeneration();
    const std::uint32_t fxGen = fx_.mapGeneration();
    if (switcherGen != lastSwitcherMapGen_ || fxGen != lastFxMapGen_) [[unlikely]]
    {
        if (switcherGen != lastSwitcherMapGen_)
        {
            for (int r = 0; r < base::kRacks; ++r)
            {
                const auto ri = static_cast<std::size_t>(r);
                for (int t = 0; t < base::kTracks; ++t)
                {
                    const auto ti = static_cast<std::size_t>(t);
                    mapFeedAcc_.activeTrackPattern[ri][ti] = static_cast<std::int8_t>(switcher_.activePatternFor(r, t));
                    mapFeedAcc_.queuedTrackPattern[ri][ti] = switcher_.queuedPatternFor(r, t);
                }
            }
            lastSwitcherMapGen_ = switcherGen;
        }
        if (fxGen != lastFxMapGen_)
        {
            for (int r = 0; r < base::kRacks; ++r)
            {
                const auto ri = static_cast<std::size_t>(r);
                for (int t = 0; t < base::kTracks; ++t)
                {
                    const auto ti = static_cast<std::size_t>(t);
                    mapFeedAcc_.fxMap[ri][ti] = static_cast<std::int8_t>(fx_.trackChainFor(r, t));
                }
            }
            lastFxMapGen_ = fxGen;
        }
        mapFeed_.store(mapFeedAcc_);
    }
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
    const int focused = focusedRack() & (kScenes - 1);
    if (focused == static_cast<int>(b_->timing.scene & (kScenes - 1)))
    {
        matrix_.fillFocusedSnapshot(focused, focusedTrack(), modSink_, fx_, fx_.meteredLogicalSlot(),
                                    feedAcc_.focusedMod);
    }
    else
    {
        const int metered = fx_.meteredLogicalSlot();
        feedAcc_.focusedMod = {};
        feedAcc_.focusedMod.rack = static_cast<std::uint8_t>(focused);
        feedAcc_.focusedMod.track = static_cast<std::uint8_t>(focusedTrack() & (kTracks - 1));
        feedAcc_.focusedMod.valid = 1;
        feedAcc_.focusedMod.fxSlot =
            (metered >= 0 && metered < fxbank::kFxSlots) ? static_cast<std::uint16_t>(metered) : 0xFFFFu;
    }
    for (int r = 0; r < base::kRacks; ++r)
        feedAcc_.rackGrDb[r] = feedAcc_.fx.rackGrDb[static_cast<std::size_t>(r)];
    feedAcc_.syncSource = static_cast<std::uint8_t>(midi_.syncSource());
    feedAcc_.syncBpm = midi_.syncTempo();
    feedAcc_.syncLost = midi_.syncLost();
    feedAcc_.nudgeOffsetMs = midi_.nudgeOffsetMs();
    feedAcc_.periodFrames = midi_.clock().periodFrames();
    {
        const auto& a = midi_.clock().anchor();
        const double lead =
            midi_.clock().synthetic() || a.nsPerFrame <= 0.0 ? 0.0 : static_cast<double>(a.leadNs) / a.nsPerFrame;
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
    feedAcc_.activeChains = static_cast<std::uint16_t>(fx_.allocatedChainCount());
    feedAcc_.voiceDroppedEvents = voicePool_.droppedVoiceEvents();     // SSOT-05: the real 64-lane pool
    feedAcc_.stretchLaneFallbacks = voicePool_.stretchLaneFallbacks(); // SSOT-05: lane pressure telemetry
    feedAcc_.focusedRack = static_cast<std::uint8_t>(focusedRack());
    feedAcc_.dspHigh = governor_.dspHigh();
    feedAcc_.dspLoad = governor_.load();
    feedAcc_.onDemandBytes = static_cast<std::uint32_t>(governor_.onDemandBytes());
    feedAcc_.xyFxActive = xyFx_.running() || xyFx_.engaged();
    feedAcc_.muteLatchCommitSeq = muteLatchCommitSeq_;
    feedAcc_.muteLatchCommittedRackMask = lastCommittedRackMuteMask_;
    feedAcc_.muteLatchCommittedTrackMask = lastCommittedTrackMuteMask_;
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

void Engine::processBlock() noexcept
{
    const bool measure = measureBlockCycles_;
    const std::int64_t startNs = measure ? base::os::monotonicNs() : 0;
    stepDrain(); // 1
    xyFx_.drainPendingBuffers(ctx_.blockIndex);
    xyFx_.routeOutput(xyAvailableOutputs_.load(std::memory_order_relaxed), 0);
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
    double measuredWallRatio = -1.0;
    if (measure)
    {
        const std::int64_t deltaNs = base::os::monotonicNs() - startNs;
        if (deltaNs >= 0)
        {
            const double elapsedNs = static_cast<double>(deltaNs) * measuredCyclesScale_;
            measuredCycles = elapsedNs;
            const double rate = config_.sampleRate > 0.0 ? config_.sampleRate : base::kEngineRate;
            const double periodNs = (static_cast<double>(kBlockFrames) * 1.0e9) / rate;
            if (kBlockFrames > 0 && rate > 0.0 && periodNs > 0.0 && std::isfinite(elapsedNs))
                measuredWallRatio = elapsedNs / periodNs;
        }
    }
    lastMeasuredBlockCycles_ = measuredCycles;
    lastMeasuredWallRatio_ = measuredWallRatio;
    updateDspGovernor(measuredCycles, measuredWallRatio);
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

void Engine::stepMidiIn() noexcept
{
    midi_.processIn(ctx_);
}

void Engine::stepMidiOut() noexcept
{
    midi_.processOut(ctx_);
}

void Engine::stepTransport() noexcept
{
    auto& b = *b_;
    ctx_.sampleRate = config_.sampleRate;
    ctx_.frames = kBlockFrames;
    // PAD STARTS SEQ (SEQ-047): the hit the sequencer took on step 1 while stopped starts the transport, as PLAY would
    // (not while a MIDI clock's START owns it: the bridge's drain refuses PLAY then too).
    if (sequencer_.takeStartRequest() && ! midi_.clockStarts() && ! transport_.playing())
        transport_.command(TransportCmd{TransportCmd::Play, 0.0});
    transport_.process(ctx_, b);
    voicePool_.setTempo(ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm());
    switch (transport_.stopAction())
    {
    case transport::StopAction::None:
        break;
    case transport::StopAction::Loops: // 1st STOP: cut voices/repeats, preserve FX tails and GlobalVoicePool
        sources_.stopPlayback(false);
        sampling_.live().stopPlayback();
        ribbon_.stopRepeats();
        fx_.clearStepLocks();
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
    if (r.muteLatchCommitted)
    {
        for (int rack = 0; rack < base::kRacks; ++rack)
        {
            if ((r.committedRackMuteMask & (1u << rack)) != 0u)
            {
                auto rp = mixer_.rackBus(rack);
                rp.mute = ! rp.mute;
                mixer_.setRackBus(rack, rack, rp, r.frame);
            }
            std::uint32_t tm = r.committedTrackMuteMask[static_cast<std::size_t>(rack)];
            for (; tm != 0u; tm &= tm - 1u)
            {
                const int t = __builtin_ctz(tm);
                auto sp = mixer_.strip(rack, t);
                sp.mute = ! sp.mute;
                mixer_.setStrip(rack, t, sp, r.frame);
            }
        }
        ++muteLatchCommitSeq_;
        lastCommittedRackMuteMask_ = r.committedRackMuteMask;
        lastCommittedTrackMuteMask_ = r.committedTrackMuteMask;
    }
    if (arranger_.engaged())
        arranger_.afterSwitch(ctx_, b.timing, transport_, tempoBefore);
    sequencer_.syncPatternsFrom(switcher_);
    fx_.flushSidechainGraph();
    const std::uint16_t audibleEmitMask =
        static_cast<std::uint16_t>(mixer_.audibleRackMask() & switcher_.playingRacksMask());
    const std::uint16_t ghostKeyRacks = sidechainGraph_->ghostKeyRacksMask();
    const std::uint16_t emitMask =
        static_cast<std::uint16_t>((mixer_.audibleRackMask() | ghostKeyRacks) & switcher_.playingRacksMask());
    const std::uint16_t gatedEdges = static_cast<std::uint16_t>(prevEmitRacksMask_ & ~emitMask);
    for (std::uint32_t m = gatedEdges; m != 0; m &= m - 1)
        voicePool_.fadeOutRack(__builtin_ctz(m), 0);
    prevEmitRacksMask_ = emitMask;
    emitRacksMask_ = emitMask;
    sequencer_.setEmitRacksMask(emitMask);
    router_.setAudibleRacks(emitMask);
    voicePool_.setGatedRacksMask(static_cast<std::uint16_t>(~(emitMask | ghostKeyRacks)));
    midi_.setGatedRacksMask(static_cast<std::uint16_t>(~audibleEmitMask));
    b.activeTrackPattern = b.timing.activeTrackPattern;
    for (std::uint16_t m = r.switchedRacksMask; m != 0; m = static_cast<std::uint16_t>(m & (m - 1u)))
    {
        const int rIdx = std::countr_zero(m);
        fx_.clearRackStepLocks(rIdx);
        sources_.resetPlaybackLocksForRack(rIdx);
    }
    if (r.sceneChanged)
        activateScene(b.timing.scene);
}

void Engine::stepProducers() noexcept
{
    auto& b = *b_;
    const auto& tm = b.timing;
    ribbon_.setGrid(tm.patternStartPpq, switcher_.currentLength() * 0.25, tm.boundary.has, tm.boundary.ppq,
                    tm.preCount);
    ribbon_.quantizePadHits(ctx_, router_); // REPEAT engaged: a pad press plays on the grid (before any stage sees it)
    sampling_.schedule(ctx_, b.timing, switcher_, &router_);
    lfos_.prepareSeqModBlock(ctx_, emitRacksMask_);
    sequencer_.collect(ctx_, b.timing, router_);
    perf_.process(ctx_, b.timing, router_);
    ribbon_.collect(ctx_, router_);
    ribbon_.collectExpression(ctx_, router_, sources_.pluginTracksMask(ribbon_.focusedRack()));
    if (router_.pending() > 0) [[unlikely]]
    {
        const bool preStealTails = voicePool_.hasActiveStealTails();
        const int preActiveVoices = voicePool_.activeCount();
        std::array<std::uint16_t, kScenes> prePoolTracks{};
        if (preActiveVoices > 0)
        {
            for (int r = 0; r < kScenes; ++r)
                prePoolTracks[static_cast<std::size_t>(r)] = voicePool_.activeTracksMask(r);
        }
        router_.process();
        std::array<std::uint16_t, kScenes> newlyStartedTracks{};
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
    modSink_.setRack(b.timing.scene);
    lfos_.process(
        ctx_, b.timing.scene, router_.blockEvents(), matrix_,
        [](void* user, int rack, int track, const mod::StripPlugMod& ev) noexcept
        {
            auto* self = static_cast<Engine*>(user);
            if (auto* inst = self->sources_.instrument(rack, track); inst != nullptr)
                inst->pushStripMod(ev);
        },
        [](void* user, int fxSlot, const mod::StripPlugMod& ev) noexcept
        {
            auto* self = static_cast<Engine*>(user);
            const int busSlot = mod::busFxSlotFor(static_cast<int>(ev.scene), fxSlot);
            if (busSlot >= 0)
            {
                mod::StripPlugMod routed = ev;
                routed.fxSlot = static_cast<std::uint16_t>(busSlot);
                self->stripModBus_.pushFx(busSlot, routed);
            }
        },
        this, &fx_);
    if (lfos_.concurrentRacks())
        lfos_.processBackgroundRacks(
            ctx_, b.timing.scene, router_.blockEvents(), fx_, modSink_,
            [](void* user, int rack, int track, const mod::StripPlugMod& ev) noexcept
            {
                auto* self = static_cast<Engine*>(user);
                if (auto* inst = self->sources_.instrument(rack, track); inst != nullptr)
                    inst->pushStripMod(ev);
            },
            [](void* user, int fxSlot, const mod::StripPlugMod& ev) noexcept
            {
                auto* self = static_cast<Engine*>(user);
                const int busSlot = mod::busFxSlotFor(static_cast<int>(ev.scene), fxSlot);
                if (busSlot >= 0)
                {
                    mod::StripPlugMod routed = ev;
                    routed.fxSlot = static_cast<std::uint16_t>(busSlot);
                    self->stripModBus_.pushFx(busSlot, routed);
                }
            },
            this);
    const int focusedScene = b.timing.scene & (kScenes - 1);
    std::array<std::uint8_t, kTracks> focusedTrackPatterns{};
    for (int t = 0; t < kTracks; ++t)
        focusedTrackPatterns[static_cast<std::size_t>(t)] = sequencer_.activePattern(focusedScene, t);
    motion_.process(ctx_, b.timing, matrix_, sequencer_.rackOriginsPpq(focusedScene), &focusedTrackPatterns);
    if (lfos_.concurrentRacks())
    {
        std::array<std::array<std::uint8_t, kTracks>, kScenes> bgRackPatterns{};
        std::array<const double*, kScenes> bgRackOrigins{};
        for (int r = 0; r < kScenes; ++r)
        {
            const auto ri = static_cast<std::size_t>(r);
            if (r == focusedScene)
                bgRackPatterns[ri] = focusedTrackPatterns;
            else
                for (int t = 0; t < kTracks; ++t)
                    bgRackPatterns[ri][static_cast<std::size_t>(t)] = sequencer_.activePattern(r, t);
            bgRackOrigins[ri] = sequencer_.rackOriginsPpq(r);
        }
        if (motion_.processBackgroundRacks(ctx_, b.timing, focusedScene, emitRacksMask_, bgRackPatterns, bgRackOrigins,
                                           fx_, modSink_))
            matrix_.touchAll();
    }
    ribbon_.publish(matrix_);
    const int focused = ribbon_.focusedRack();
    ribbon_.collectStripMods(
        [this](int rack, int track, const mod::StripPlugMod& ev) noexcept
        {
            if (auto* inst = sources_.instrument(rack, track); inst != nullptr)
                inst->pushStripMod(ev);
        },
        [this](int fxSlot, const mod::StripPlugMod& ev) noexcept
        {
            const int busSlot = mod::busFxSlotFor(static_cast<int>(ev.scene), fxSlot);
            if (busSlot >= 0)
            {
                mod::StripPlugMod routed = ev;
                routed.fxSlot = static_cast<std::uint16_t>(busSlot);
                stripModBus_.pushFx(busSlot, routed);
            }
        },
        sources_.pluginTracksMask(focused));
    sources_.advancePlaybackGlides(kBlockFrames);
    seq::applyFxLocks(router_, fx_);
    matrix_.applyBlock(fx_, modSink_, b.timing.scene);
}

void Engine::stepSend() noexcept
{
    mixer_.processSend(*b_, hooks_);
}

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
    const int xyTargetRack = xyFx_.targetRack();
    hooks_.xyFxTargetRack = xyTargetRack;
    hooks_.xyFxAwake = ! xyFx_.sleeping() || xyFx_.running() || xyFx_.engaged();
    mixer_.processMaster(b, hooks_);
    const bool afsMasterKeepAlive = afs_.keepAliveMaster();
    // The XY FX's bus-sleep signal is its target bus's own idle state (SSOT-06), never its XY-induced awakeness:
    // setBusSleeping(false) resets the XY FX's idle drain, so feeding XY-induced awakeness back would wedge both.
    const bool xyBusIdle = xyTargetRack >= 0 ? (blockFastIdle_ || mixer_.rackMuteSettledClosed(xyTargetRack) ||
                                                mixer_.rackIdleForXy(xyTargetRack))
                                             : (mixer_.masterIdleForXy() && ! afsMasterKeepAlive);
    xyFx_.setBusSleeping(xyBusIdle && ! xyFx_.running() && ! xyFx_.engaged());
    const bool afsIdle = ! afs_.needsHook() && ! afsMasterKeepAlive;
    if (mixer_.hasActiveAudio() || ! afsIdle)
        afs_.processMaster(b); // MASTER → ANALOG FILTER → MAIN OUT (and the DRIVE gain on the master with ACTIVE off)
    sidechainGraph_->endBlock();
}

void Engine::stepOutputs() noexcept
{
    outputs_.process(*b_, mixer_);
}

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
