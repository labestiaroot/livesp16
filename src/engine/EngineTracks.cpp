#include "engine/Engine.h"

#include "base/simd/F32x4.h"
#include "dsp/BlockOps.h"

#include <algorithm>
#include <bit>
#include <cassert>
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
            std::array<std::uint16_t, base::kRacks> mutedTracks{};
            for (int r = 0; r < base::kRacks; ++r)
                mutedTracks[static_cast<std::size_t>(r)] =
                    static_cast<std::uint16_t>(~lastAudibleTracksMask_[static_cast<std::size_t>(r)]);
            sidechainGraph_->setMutedMask(static_cast<std::uint16_t>(~curAudibleRacks), mutedTracks);
        }
    }
    const bool mixerSettling = mixerSettleBlocks_ > 0;
    if (mixerSettling)
        --mixerSettleBlocks_;

    fx_.beginBlock(fxContext(), fxRackMasks(), ctx_.startedThisBlock);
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
    hooks_.xyFxTargetRack = xyFx_.targetRack();
    hooks_.xyFxAwake = ! xyFx_.sleeping() || xyFx_.running() || xyFx_.engaged();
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

    std::array<std::uint16_t, kScenes> triggeredMasks{};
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
    if (fx_.hasAllocatedChains())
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
    const std::uint16_t candidateRacks =
        static_cast<std::uint16_t>(awakeRacks | poolRacks | pluginRacks | thruRacks | keepAliveRacks | ghostRacks |
                                   triggeredRacks | fxTrackRacks | mixer_.unsettledRacksMask());

    const bool hasFj = slots_.forkJoin() != nullptr;
    std::array<std::uint16_t, kScenes> awakeMasks{};
    std::array<std::uint16_t, kScenes> keepAliveMasks{};
    std::array<std::uint16_t, kScenes> ghostMasks{};
    std::array<std::uint16_t, kScenes> preFxTrackMasks{};
    std::array<std::array<std::uint16_t, kTracks>, kScenes> trackCosts{};
    std::array<std::uint16_t, kRackBuses> rackCosts{};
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
        const bool rackMutedSettled = mixer_.rackMuteSettledClosed(r) && ! hasKeep && ! hasGhost && ! hasRamps &&
                                      ! mixer_.rackRampsBusy(r) && ! sidechainGraph_->hasSubscribedRackTap(r);
        if (rackMutedSettled && fx_.rackIdle(r) && fx_.rackTracksIdle(r))
        {
            // Zero-Cost Gate (BOMB #1): muted & settled rack with no Ghost Key, AFS keepAlive, live FX tails, or busy
            // ramps skips rendering all child tracks completely.
            for (int t = 0; t < kTracks; ++t)
                mixer_.setTrackPeak(r, t, 0.0f);
            continue;
        }
        const bool rackSettledOnlyGhost = mixer_.rackMuteSettledClosed(r) && ! hasKeep && ! hasRamps &&
                                          ! mixer_.rackRampsBusy(r) && ! sidechainGraph_->hasSubscribedRackTap(r);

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
            const bool pluginActive = inst != nullptr && (type == notes::TrackType::Plugin || inst->sounding());
            const bool fadingInst = checkPlugin && sources_.fadingInstruments(r, t) > 0;
            const bool thruActive = checkThru && type == notes::TrackType::Thru && sources_.thru(r, t).active();
            const bool fxActive = checkFx && ! rackMutedSettled && ! fx_.insertSleeping(r, t);
            const bool keepAliveBit = ((keepAlive >> t) & 1u) != 0;
            const bool ghostBit = ((ghostMask >> t) & 1u) != 0;
            if (rackSettledOnlyGhost && ! ghostBit && ! fxActive)
            {
                mixer_.setTrackPeak(r, t, 0.0f);
                continue;
            }
            if (fxActive)
                fxMask = static_cast<std::uint16_t>(fxMask | (1u << t));

            // Safe vol == 0 track culling (PR-E1C-1 T1.3): skip DSP when fader is settled at 0.0f with no active
            // pre-fader send, sidechain tap/ghost key, AFS route/keep-alive, active insert FX, or fading plugin.
            const bool scSub = sidechainGraph_->hasSubscribedTrackTap(r, t);
            const bool afsTrackRoute = afs_.dipActive() || ((afs_.active() || afs_.crossfading()) &&
                                                            afs_.targetKind() == model::AfsTargetKind::Track &&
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
            ((keepAliveRacks >> r) & 1u) != 0 || (afs_.targetKind() == model::AfsTargetKind::Rack &&
                                                  (afs_.active() || afs_.crossfading()) && afs_.targetRack() == r);
        const bool hasRackAudio = ((b.activeRacksMask >> r) & 1u) != 0;
        const bool rackGhostTap = ((ghostRacks >> r) & 1u) != 0 && sidechainGraph_->hasSubscribedRackTap(r);
        if (! hasRackAudio && ! rackAfsRoute && ! rackGhostTap &&
            (mixer_.rackMuteSettledClosed(r) || fx_.rackSleeping(r)))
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
        const bool rackMutedSettled = mixer_.rackMuteSettledClosed(r) && ((keepAliveRacks >> r) & 1u) == 0 &&
                                      ((ghostRacks >> r) & 1u) == 0 && ((mixer_.unsettledRacksMask() >> r) & 1u) == 0 &&
                                      ! mixer_.rackRampsBusy(r) && ! sidechainGraph_->hasSubscribedRackTap(r);
        for (int t = 0; t < kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            const bool rendered = ((awakeM >> t) & 1u) != 0;
            const bool fxActive =
                ! rackMutedSettled &&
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
        const bool rackReadySleep = sleepingTracks_[ri] == 0xFFFFu && rackFxAsleep && ! mixer_.rackRampsBusy(r) &&
                                    ((mixer_.unsettledRacksMask() >> r) & 1u) == 0 &&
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
} // namespace engine
