#include "engine/mix/TrackSlot.h"

#include "dsp/BlockOps.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/GlobalVoicePool.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace engine::mix
{
namespace
{
inline void sanitizeStereoBlockIfNeeded(StereoBlock& blk) noexcept
{
    using base::simd::F32x4;
    static_assert(kBlockFrames % 4 == 0);
    const auto zero = F32x4::zero();
    const auto thresh = F32x4::splat(base::kDenormalThreshold);
    const auto maxFin = F32x4::splat(std::numeric_limits<float>::max());
    auto ok = lessEqual(zero, maxFin);
    for (int i = 0; i < kBlockFrames; i += 4)
    {
        const auto al = abs(F32x4::load(blk.l + i));
        const auto ar = abs(F32x4::load(blk.r + i));
        const auto okL = (lessEqual(al, maxFin) & greaterEqual(al, thresh)) | lessEqual(al, zero);
        const auto okR = (lessEqual(ar, maxFin) & greaterEqual(ar, thresh)) | lessEqual(ar, zero);
        ok = ok & okL & okR;
    }
    if (all(ok)) [[likely]]
        return;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        const float l = blk.l[i];
        const float r = blk.r[i];
        const float al = l < 0.0f ? -l : l;
        const float ar = r < 0.0f ? -r : r;
        blk.l[i] = (std::isfinite(l) && al >= base::kDenormalThreshold) ? l : 0.0f;
        blk.r[i] = (std::isfinite(r) && ar >= base::kDenormalThreshold) ? r : 0.0f;
    }
}
} // namespace
struct TrackSlots::SplitTrackCell
{
    StereoBlock trackBuf{};
    StereoBlock sendBuf{};
    StereoBlock sendBBuf{};
    Mixer::TrackResult tr{};
    bool on = false;
};

struct TrackSlots::SplitScratch
{
    std::array<SplitTrackCell, kMaxSplitTracks> cells{};
};

TrackSlots::TrackSlots() : splitScratch_(std::make_unique<SplitScratch>()) // rt-ok: message thread, construction
{
}

TrackSlots::~TrackSlots() = default;
void TrackSlots::renderTrack(int track) noexcept
{
    const auto t = static_cast<std::size_t>(track & (kTracks - 1));
    auto& blk = b_->track[t];
    const bool awake = ((awakeMask_ >> t) & 1u) != 0;
    const bool trySources =
        sources_ != nullptr && (voicePool_ == nullptr || sources_->hasNonPoolSource(scene_, static_cast<int>(t)));
    bool on =
        awake && trySources &&
        sources_->render(static_cast<int>(t), b_->inputs.data(), static_cast<int>(b_->inputs.size()), blk.l, blk.r);
    if (awake && voicePool_ != nullptr && ((voicePool_->activeTracksMask(scene_) >> t) & 1u) != 0)
    {
        if (! on)
        {
            if (voicePool_->renderTrack(scene_, static_cast<int>(t), blk.l, blk.r))
                on = true;
        }
        else
        {
            alignas(16) float poolL[kBlockFrames]{};
            alignas(16) float poolR[kBlockFrames]{};
            if (voicePool_->renderTrack(scene_, static_cast<int>(t), poolL, poolR))
            {
                dsp::add(blk.l, poolL, kBlockFrames);
                dsp::add(blk.r, poolR, kBlockFrames);
            }
        }
    }
    if (! on && awake && ((fx_ != nullptr && ! fx_->insertIdle(static_cast<int>(t))) || ((keepAlive_ >> t) & 1u) != 0))
    {
        blk.clear(); // the inserts still ring, or the analog filter's return sounds: they run on silence
        on = true;
    }
    active_[t] = on;
    if (mixer_ != nullptr)
        mixer_->stripTrack(static_cast<int>(t), *b_, *hooks_, on);
}

void TrackSlots::job(void* self, std::uint32_t mask) noexcept
{
    auto* s = static_cast<TrackSlots*>(self);
    for (std::uint32_t m = mask; m != 0; m &= m - 1)
        s->renderTrack(__builtin_ctz(m));
}

void TrackSlots::process(BlockBuffers& b, const Hooks& hooks) noexcept
{
    b_ = &b;
    hooks_ = &hooks;
    if (mixer_ != nullptr)
        mixer_->beginTracks(b);
    const bool hasWorker = forkJoin_ != nullptr && forkJoin_->hasWorker();
    const bool multiAwake = std::popcount(static_cast<unsigned>(awakeMask_)) > 1;
    if (sidechain_ != nullptr && sidechain_->trackWaveCount() > 1)
    {
        bool anyFork = false;
        if (hasWorker && multiAwake && helper_ != 0u)
        {
            for (int w = 0; w < sidechain_->trackWaveCount(); ++w)
            {
                const std::uint32_t wave = sidechain_->trackWave(w);
                const std::uint32_t hMask = helper_ & wave;
                const std::uint32_t aMask = wave & ~hMask;
                if (hMask != 0u && aMask != 0u)
                {
                    anyFork = true;
                    break;
                }
            }
        }
        const bool managedParallel = fx_ != nullptr && anyFork && ! fx_->parallelProcessing();
        if (managedParallel)
            fx_->setParallelProcessing(true);
        for (int w = 0; w < sidechain_->trackWaveCount(); ++w)
        {
            const std::uint32_t wave = sidechain_->trackWave(w);
            if (wave == 0u)
                continue;
            const std::uint32_t hMask = (hasWorker && multiAwake) ? (helper_ & wave) : 0u;
            const std::uint32_t aMask = wave & ~hMask;
            if (hasWorker && hMask != 0u && aMask != 0u)
                forkJoin_->run(&TrackSlots::job, this, aMask, hMask);
            else
            {
                if (forkJoin_ != nullptr)
                    forkJoin_->recordSkippedWorker();
                job(this, wave);
            }
            if (sources_ != nullptr)
                sources_->reconcileFadeMasks();
        }
        if (managedParallel)
        {
            fx_->commitParallelSlotUpdates();
            fx_->setParallelProcessing(false);
        }
    }
    else
    {
        const std::uint32_t helper = (hasWorker && multiAwake) ? helper_ : 0u;
        const std::uint32_t core = kAllTracks & ~helper;
        const bool willFork = hasWorker && helper != 0u && core != 0u;
        const bool managedParallel = fx_ != nullptr && willFork && ! fx_->parallelProcessing();
        if (managedParallel)
            fx_->setParallelProcessing(true);
        if (willFork)
            forkJoin_->run(&TrackSlots::job, this, core, helper);
        else
        {
            if (forkJoin_ != nullptr)
                forkJoin_->recordSkippedWorker();
            job(this, kAllTracks);
        }
        if (sources_ != nullptr)
            sources_->reconcileFadeMasks();
        if (managedParallel)
        {
            fx_->commitParallelSlotUpdates();
            fx_->setParallelProcessing(false);
        }
    }
    std::uint32_t active = 0;
    for (int t = 0; t < kTracks; ++t)
        active |= active_[static_cast<std::size_t>(t)] ? 1u << t : 0u;
    b.activeTracks = active;
    if (mixer_ != nullptr)
        mixer_->endTracks(b);
}

void TrackSlots::renderSingleRackTrack(int track) noexcept
{
    const int t = track & (kTracks - 1);
    const auto ti = static_cast<std::size_t>(t);
    auto& blk = b_->track[ti];
    const bool awake = ((awakeMask_ >> t) & 1u) != 0;
    const bool trySources = sources_ != nullptr && (voicePool_ == nullptr || sources_->hasNonPoolSource(scene_, t));
    bool on = awake && trySources &&
              sources_->render(scene_, t, b_->inputs.data(), static_cast<int>(b_->inputs.size()), blk.l, blk.r);
    if (awake && voicePool_ != nullptr && ((voicePool_->activeTracksMask(scene_) >> t) & 1u) != 0)
    {
        if (! on)
        {
            if (voicePool_->renderTrack(scene_, t, blk.l, blk.r))
                on = true;
        }
        else
        {
            alignas(16) float poolL[kBlockFrames]{};
            alignas(16) float poolR[kBlockFrames]{};
            if (voicePool_->renderTrack(scene_, t, poolL, poolR))
            {
                dsp::add(blk.l, poolL, kBlockFrames);
                dsp::add(blk.r, poolR, kBlockFrames);
            }
        }
    }
    if (! on && awake && ((fx_ != nullptr && ! fx_->insertIdle(scene_, t)) || ((keepAlive_ >> t) & 1u) != 0))
    {
        blk.clear();
        on = true;
    }
    active_[ti] = on;
    if (mixer_ != nullptr)
        mixer_->stripTrackCell(scene_, t, blk, mixer_->trackSendTapScratch(t), &mixer_->trackSendBTapScratch(t),
                               mixer_->trackGainsScratch(t).data(), mixer_->trackMuteScratch(t).data(), fx_, afs_,
                               nullptr, on, ((ghostMask_ >> t) & 1u) != 0, mixer_->trackResultSlot(t));
}

void TrackSlots::singleRackJob(void* self, std::uint32_t mask) noexcept
{
    auto* s = static_cast<TrackSlots*>(self);
    for (std::uint32_t m = mask; m != 0; m &= m - 1)
        s->renderSingleRackTrack(__builtin_ctz(m));
}

void TrackSlots::processSingleRack(int rack, BlockBuffers& b, std::uint16_t awakeMask, std::uint16_t keepAliveMask,
                                   std::uint16_t ghostMask, std::uint32_t helperMask) noexcept
{
    scene_ = rack & (kScenes - 1);
    b_ = &b;
    awakeMask_ = awakeMask;
    keepAlive_ = keepAliveMask;
    ghostMask_ = ghostMask;
    helper_ = helperMask & kAllTracks;
    active_.fill(false);

    const bool hasWorker = forkJoin_ != nullptr && forkJoin_->hasWorker();
    const bool multiAwake = std::popcount(static_cast<unsigned>(awakeMask_)) > 1;
    if (sidechain_ != nullptr && sidechain_->trackWaveCount(scene_) > 1)
    {
        bool anyFork = false;
        if (hasWorker && multiAwake && helper_ != 0u)
        {
            for (int w = 0; w < sidechain_->trackWaveCount(scene_); ++w)
            {
                const std::uint32_t wave = sidechain_->trackWave(scene_, w);
                const std::uint32_t hMask = helper_ & wave;
                const std::uint32_t aMask = wave & ~hMask;
                if (hMask != 0u && aMask != 0u)
                {
                    anyFork = true;
                    break;
                }
            }
        }
        const bool managedParallel = fx_ != nullptr && anyFork && ! fx_->parallelProcessing();
        if (managedParallel)
            fx_->setParallelProcessing(true);
        for (int w = 0; w < sidechain_->trackWaveCount(scene_); ++w)
        {
            const std::uint32_t wave = sidechain_->trackWave(scene_, w);
            if (wave == 0u)
                continue;
            const std::uint32_t hMask = (hasWorker && multiAwake) ? (helper_ & wave) : 0u;
            const std::uint32_t aMask = wave & ~hMask;
            if (hasWorker && hMask != 0u && aMask != 0u)
                forkJoin_->run(&TrackSlots::singleRackJob, this, aMask, hMask);
            else
            {
                if (forkJoin_ != nullptr)
                    forkJoin_->recordSkippedWorker();
                singleRackJob(this, wave);
            }
            if (sources_ != nullptr)
                sources_->reconcileFadeMasks();
        }
        if (managedParallel)
        {
            fx_->commitParallelSlotUpdates();
            fx_->setParallelProcessing(false);
        }
    }
    else
    {
        const std::uint32_t helper = (hasWorker && multiAwake) ? helper_ : 0u;
        const std::uint32_t core = kAllTracks & ~helper;
        const bool willFork = hasWorker && helper != 0u && core != 0u;
        const bool managedParallel = fx_ != nullptr && willFork && ! fx_->parallelProcessing();
        if (managedParallel)
            fx_->setParallelProcessing(true);
        if (willFork)
            forkJoin_->run(&TrackSlots::singleRackJob, this, core, helper);
        else
        {
            if (forkJoin_ != nullptr)
                forkJoin_->recordSkippedWorker();
            singleRackJob(this, kAllTracks);
        }
        if (sources_ != nullptr)
            sources_->reconcileFadeMasks();
        if (managedParallel)
        {
            fx_->commitParallelSlotUpdates();
            fx_->setParallelProcessing(false);
        }
    }

    std::uint32_t active = 0;
    if (scene_ == focusedRack_)
    {
        for (int t = 0; t < kTracks; ++t)
            active |= active_[static_cast<std::size_t>(t)] ? 1u << t : 0u;
    }
    b.activeTracks = active;
    if (mixer_ != nullptr)
        mixer_->endTracksSingleRack(scene_, b);
}

void TrackSlots::renderRackAllTracks(int rack, const MultiRackCtx& ctx) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    const std::uint16_t awakeMask = (*ctx.awakeMasks)[ri];
    const std::uint16_t keepAlive = (*ctx.keepAliveMasks)[ri];
    const std::uint16_t ghostMask = (*ctx.ghostMasks)[ri];
    const bool isFocused = static_cast<int>(ri) == focusedRack_;
    const std::uint16_t poolTracks = voicePool_ != nullptr ? voicePool_->activeTracksMask(rack) : 0u;

    // UBSan-safe zero-init audit (PR-E1C-4 T4.1):
    // - scratch (StageAScratch, 1 KB) stays zero-initialized once per rack so stripTrackCell() never observes
    //   uninitialized floats when on == false or a source partially writes trackBuf.
    // - rackSendAccum / rackSendBAccum are only read after summary.sendUsed / summary.sendBUsed is latched via
    //   memcpy(), and kept zero-initialized once per rack for deterministic MSan/UBSan cleanliness.
    StageAScratch scratch{};
    alignas(16) float gains[kBlockFrames * kernels::kLanes]{};
    alignas(16) float muteGain[kBlockFrames]{};
    StereoBlock trackSendBBuf{};
    StereoBlock rackSendAccum{};
    StereoBlock rackSendBAccum{};
    std::array<kernels::StereoMeter, kTracks> focusedMeters{};
    Mixer::RackTrackSummary summary{};

    auto processOneTrack = [&](int t) noexcept
    {
        const auto ti = static_cast<std::size_t>(t);
        const bool awake = ((awakeMask >> t) & 1u) != 0;
        const bool keep = ((keepAlive >> t) & 1u) != 0;
        const bool ghost = ((ghostMask >> t) & 1u) != 0;
        const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedTrackTap(rack, t);
        const bool rampBusy = mixer_ != nullptr && mixer_->trackRampsBusy(rack, t);
        if (! awake && ! rampBusy && ! scSub)
        {
            if (mixer_ != nullptr)
                mixer_->setTrackPeak(rack, t, 0.0f);
            return;
        }

        const bool trySources = sources_ != nullptr && (voicePool_ == nullptr || sources_->hasNonPoolSource(rack, t));
        bool on = awake && trySources &&
                  sources_->render(rack, t, ctx.b->inputs.data(), static_cast<int>(ctx.b->inputs.size()),
                                   scratch.trackBuf.l, scratch.trackBuf.r);
        if (awake && voicePool_ != nullptr && ((poolTracks >> t) & 1u) != 0)
        {
            if (! on)
            {
                if (voicePool_->renderTrack(rack, t, scratch.trackBuf.l, scratch.trackBuf.r))
                    on = true;
            }
            else
            {
                alignas(16) float poolL[kBlockFrames]{};
                alignas(16) float poolR[kBlockFrames]{};
                if (voicePool_->renderTrack(rack, t, poolL, poolR))
                {
                    dsp::add(scratch.trackBuf.l, poolL, kBlockFrames);
                    dsp::add(scratch.trackBuf.r, poolR, kBlockFrames);
                }
            }
        }
        if (! on && awake && ((fx_ != nullptr && ! fx_->insertIdle(rack, t)) || keep))
        {
            scratch.trackBuf.clear();
            on = true;
        }
        if (isFocused && on)
            summary.focusedActiveTracks |= (1u << t);

        if (mixer_ == nullptr)
            return;

        Mixer::TrackResult tr{};
        mixer_->stripTrackCell(rack, t, scratch.trackBuf, scratch.sendBuf, &trackSendBBuf, gains, muteGain, fx_, afs_,
                               nullptr, on, ghost, tr);
        if (tr.rampsIdle)
            summary.rampsIdleMask = static_cast<std::uint16_t>(summary.rampsIdleMask | (1u << t));
        if (tr.sendBRampIdle)
            summary.sendBRampsIdleMask = static_cast<std::uint16_t>(summary.sendBRampsIdleMask | (1u << t));
        if (! tr.muteSettled)
            summary.settledMuteMask = static_cast<std::uint16_t>(summary.settledMuteMask & ~(1u << t));
        if (! tr.out)
        {
            mixer_->setTrackPeak(rack, t, 0.0f);
            return;
        }

        const bool needSanitize = ! std::isfinite(tr.meter.sumL + tr.meter.sumR) ||
                                  (tr.meter.peakL > 0.0f && tr.meter.peakL < base::kDenormalThreshold) ||
                                  (tr.meter.peakR > 0.0f && tr.meter.peakR < base::kDenormalThreshold);
        if (needSanitize)
        {
            for (int i = 0; i < kBlockFrames; ++i)
            {
                const float l = scratch.trackBuf.l[i];
                const float r = scratch.trackBuf.r[i];
                const float al = l < 0.0f ? -l : l;
                const float ar = r < 0.0f ? -r : r;
                scratch.trackBuf.l[i] = (std::isfinite(l) && al >= base::kDenormalThreshold) ? l : 0.0f;
                scratch.trackBuf.r[i] = (std::isfinite(r) && ar >= base::kDenormalThreshold) ? r : 0.0f;
            }
        }

        // BOMB #2 exclusivity: direct-out tracks bypass parent rackBus (no double-output to MAIN + OUT 3/4..7/8).
        if (! mixer_->isTrackDirectOut(rack, t))
        {
            if (! summary.rackHasOut)
            {
                std::memcpy(&ctx.b->rackBus[ri], &scratch.trackBuf, sizeof(StereoBlock));
                summary.rackHasOut = true;
            }
            else
            {
                dsp::add(ctx.b->rackBus[ri].l, scratch.trackBuf.l, kBlockFrames);
                dsp::add(ctx.b->rackBus[ri].r, scratch.trackBuf.r, kBlockFrames);
            }
        }
        // BOMB #1 + #2: populate all-16-rack direct-out storage for every audible rack independent of isFocused.
        const bool rackAudible = ((mixer_->audibleRackMask() >> rack) & 1u) != 0u;
        if (rackAudible && mixer_->trackOutput(rack, t) != 0u)
        {
            std::memcpy(&ctx.b->rackTrack[ri][ti], &scratch.trackBuf, sizeof(StereoBlock));
            ctx.b->rackStripOut[ri] = static_cast<std::uint16_t>(ctx.b->rackStripOut[ri] | (1u << t));
        }
        summary.renderedTracks = static_cast<std::uint16_t>(summary.renderedTracks | (1u << t));

        if (tr.send)
        {
            sanitizeStereoBlockIfNeeded(scratch.sendBuf);
            if (! summary.sendUsed)
            {
                std::memcpy(&rackSendAccum, &scratch.sendBuf, sizeof(StereoBlock));
                summary.sendUsed = true;
            }
            else
            {
                dsp::add(rackSendAccum.l, scratch.sendBuf.l, kBlockFrames);
                dsp::add(rackSendAccum.r, scratch.sendBuf.r, kBlockFrames);
            }
        }
        if (tr.sendB)
        {
            sanitizeStereoBlockIfNeeded(trackSendBBuf);
            if (! summary.sendBUsed)
            {
                std::memcpy(&rackSendBAccum, &trackSendBBuf, sizeof(StereoBlock));
                summary.sendBUsed = true;
            }
            else
            {
                dsp::add(rackSendBAccum.l, trackSendBBuf.l, kBlockFrames);
                dsp::add(rackSendBAccum.r, trackSendBBuf.r, kBlockFrames);
            }
        }

        mixer_->setTrackPeak(rack, t, std::max(tr.meter.peakL, tr.meter.peakR));
        if (isFocused)
        {
            std::memcpy(&ctx.b->track[ti], &scratch.trackBuf, sizeof(StereoBlock));
            focusedMeters[ti] = tr.meter;
            if (rackAudible)
                summary.focusedStripOut = static_cast<std::uint16_t>(summary.focusedStripOut | (1u << t));
        }
    };

    if (sidechain_ != nullptr && sidechain_->trackWaveCount(rack) > 1)
    {
        for (int w = 0; w < sidechain_->trackWaveCount(rack); ++w)
        {
            for (std::uint32_t wm = sidechain_->trackWave(rack, w); wm != 0u; wm &= wm - 1u)
                processOneTrack(__builtin_ctz(wm));
        }
    }
    else
    {
        for (int t = 0; t < kTracks; ++t)
            processOneTrack(t);
    }

    if (mixer_ != nullptr)
        mixer_->recordRackTrackSummary(rack, summary, summary.sendUsed ? &rackSendAccum : nullptr,
                                       summary.sendBUsed ? &rackSendBAccum : nullptr,
                                       isFocused ? &focusedMeters : nullptr);
}

void TrackSlots::multiRackJob(void* rawCtx, std::uint32_t mask) noexcept
{
    auto* ctx = static_cast<MultiRackCtx*>(rawCtx);
    for (std::uint32_t m = mask; m != 0; m &= m - 1)
        ctx->self->renderRackAllTracks(__builtin_ctz(m), *ctx);
}

void TrackSlots::processMultiRack(std::uint16_t workRacksMask, BlockBuffers& b,
                                  const std::array<std::uint16_t, kScenes>& awakeMasks,
                                  const std::array<std::uint16_t, kScenes>& keepAliveMasks,
                                  const std::array<std::uint16_t, kScenes>& ghostMasks,
                                  std::uint32_t rackHelperMask) noexcept
{
    MultiRackCtx ctx{this, &b, &awakeMasks, &keepAliveMasks, &ghostMasks};
    const std::uint32_t work = static_cast<std::uint32_t>(workRacksMask);
    const bool hasWorker = forkJoin_ != nullptr && forkJoin_->hasWorker();
    const std::uint32_t helper = hasWorker ? (rackHelperMask & work) : 0u;
    const std::uint32_t core = work & ~helper;
    const bool willFork = hasWorker && helper != 0u && core != 0u;
    const bool managedParallel = fx_ != nullptr && willFork && ! fx_->parallelProcessing();
    if (managedParallel)
        fx_->setParallelProcessing(true);
    if (willFork)
        forkJoin_->run(&TrackSlots::multiRackJob, &ctx, core, helper);
    else
    {
        if (forkJoin_ != nullptr)
            forkJoin_->recordSkippedWorker();
        multiRackJob(&ctx, work);
    }
    if (sources_ != nullptr)
        sources_->reconcileFadeMasks();
    if (managedParallel)
    {
        fx_->commitParallelSlotUpdates();
        fx_->setParallelProcessing(false);
    }
    if (mixer_ != nullptr)
        mixer_->endTracksMultiRack(b, workRacksMask);
}

void TrackSlots::renderSplitTrack(int rack, int track, SplitTrackCell& cell, float* gains, float* muteGain,
                                  const MultiRackCtx& ctx) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    const std::uint16_t awakeMask = (*ctx.awakeMasks)[ri];
    const std::uint16_t keepAlive = (*ctx.keepAliveMasks)[ri];
    const std::uint16_t ghostMask = (*ctx.ghostMasks)[ri];
    const std::uint16_t poolTracks = voicePool_ != nullptr ? voicePool_->activeTracksMask(rack) : 0u;

    const bool awake = ((awakeMask >> track) & 1u) != 0u;
    const bool keep = ((keepAlive >> track) & 1u) != 0u;
    const bool ghost = ((ghostMask >> track) & 1u) != 0u;

    cell.tr = {};
    cell.on = false;

    const bool trySources = sources_ != nullptr && (voicePool_ == nullptr || sources_->hasNonPoolSource(rack, track));
    bool on = awake && trySources &&
              sources_->render(rack, track, ctx.b->inputs.data(), static_cast<int>(ctx.b->inputs.size()),
                               cell.trackBuf.l, cell.trackBuf.r);
    if (awake && voicePool_ != nullptr && ((poolTracks >> track) & 1u) != 0u)
    {
        if (! on)
        {
            if (voicePool_->renderTrack(rack, track, cell.trackBuf.l, cell.trackBuf.r))
                on = true;
        }
        else
        {
            alignas(16) float poolL[kBlockFrames]{};
            alignas(16) float poolR[kBlockFrames]{};
            if (voicePool_->renderTrack(rack, track, poolL, poolR))
            {
                dsp::add(cell.trackBuf.l, poolL, kBlockFrames);
                dsp::add(cell.trackBuf.r, poolR, kBlockFrames);
            }
        }
    }
    if (! on && awake && ((fx_ != nullptr && ! fx_->insertIdle(rack, track)) || keep))
    {
        cell.trackBuf.clear();
        on = true;
    }
    cell.on = on;
    if (mixer_ != nullptr)
        mixer_->stripTrackCell(rack, track, cell.trackBuf, cell.sendBuf, &cell.sendBBuf, gains, muteGain, fx_, afs_,
                               nullptr, on, ghost, cell.tr);
}

void TrackSlots::flatMultiRackJob(void* rawCtx, std::uint32_t workerMask) noexcept
{
    auto* ctx = static_cast<FlatMultiRackCtx*>(rawCtx);
    if ((workerMask & 1u) != 0u)
    {
        for (std::uint32_t rm = ctx->coreWholeRacks; rm != 0u; rm &= rm - 1u)
            ctx->self->renderRackAllTracks(std::countr_zero(rm), ctx->baseCtx);
        if (ctx->coreSplitCount != 0u)
        {
            alignas(16) float gains[kBlockFrames * kernels::kLanes]{};
            alignas(16) float muteGain[kBlockFrames]{};
            for (std::uint16_t i = 0; i < ctx->coreSplitCount; ++i)
            {
                const auto& item = ctx->coreSplitTracks[i];
                ctx->self->renderSplitTrack(item.rack, item.track, ctx->self->splitScratch_->cells[item.slot], gains,
                                            muteGain, ctx->baseCtx);
            }
        }
    }
    if ((workerMask & 2u) != 0u)
    {
        for (std::uint32_t rm = ctx->helperWholeRacks; rm != 0u; rm &= rm - 1u)
            ctx->self->renderRackAllTracks(std::countr_zero(rm), ctx->baseCtx);
        if (ctx->helperSplitCount != 0u)
        {
            alignas(16) float gains[kBlockFrames * kernels::kLanes]{};
            alignas(16) float muteGain[kBlockFrames]{};
            for (std::uint16_t i = 0; i < ctx->helperSplitCount; ++i)
            {
                const auto& item = ctx->helperSplitTracks[i];
                ctx->self->renderSplitTrack(item.rack, item.track, ctx->self->splitScratch_->cells[item.slot], gains,
                                            muteGain, ctx->baseCtx);
            }
        }
    }
}

void TrackSlots::processMultiRack(std::uint16_t workRacksMask, BlockBuffers& b,
                                  const std::array<std::uint16_t, kScenes>& awakeMasks,
                                  const std::array<std::uint16_t, kScenes>& keepAliveMasks,
                                  const std::array<std::uint16_t, kScenes>& ghostMasks,
                                  const std::array<std::array<std::uint16_t, kTracks>, kScenes>& trackCosts) noexcept
{
    MultiRackCtx baseCtx{this, &b, &awakeMasks, &keepAliveMasks, &ghostMasks};
    if (forkJoin_ == nullptr || ! forkJoin_->hasWorker() || splitScratch_ == nullptr)
    {
        if (forkJoin_ != nullptr)
            forkJoin_->recordSkippedWorker();
        multiRackJob(&baseCtx, static_cast<std::uint32_t>(workRacksMask));
        if (sources_ != nullptr)
            sources_->reconcileFadeMasks();
        if (mixer_ != nullptr)
            mixer_->endTracksMultiRack(b, workRacksMask);
        return;
    }

    const FlatTrackPartition part = computeFlatTrackPartition(workRacksMask, trackCosts);
    if (part.helperCount == 0u)
    {
        forkJoin_->recordSkippedWorker();
        multiRackJob(&baseCtx, static_cast<std::uint32_t>(workRacksMask));
        if (sources_ != nullptr)
            sources_->reconcileFadeMasks();
        if (mixer_ != nullptr)
            mixer_->endTracksMultiRack(b, workRacksMask);
        return;
    }

    std::array<std::uint16_t, kScenes> helperTrackMasks{};
    std::array<std::uint32_t, kScenes> rackCoreLoad{};
    std::array<std::uint32_t, kScenes> rackHelperLoad{};
    for (std::uint16_t i = 0; i < part.coreCount; ++i)
    {
        const auto& it = part.coreItems[i];
        rackCoreLoad[it.rack] += it.cost;
    }
    for (std::uint16_t i = 0; i < part.helperCount; ++i)
    {
        const auto& it = part.helperItems[i];
        helperTrackMasks[it.rack] = static_cast<std::uint16_t>(helperTrackMasks[it.rack] | (1u << it.track));
        rackHelperLoad[it.rack] += it.cost;
    }

    std::uint16_t splitRacks = part.splitRacksMask;
    std::uint16_t helperWhole = static_cast<std::uint16_t>(part.helperRacksMask & ~splitRacks);
    std::uint16_t coreWhole = static_cast<std::uint16_t>(workRacksMask & ~splitRacks & ~helperWhole);

    // Ensure total tracks across split racks fit within pre-allocated kMaxSplitTracks (64) without RT allocation.
    std::array<std::uint16_t, kScenes> splitNeedMasks{};
    std::size_t totalSplitNeeded = 0;
    for (std::uint32_t rm = splitRacks; rm != 0u; rm &= rm - 1u)
    {
        const int r = std::countr_zero(rm);
        const auto ri = static_cast<std::size_t>(r);
        std::uint16_t needMask = awakeMasks[ri];
        for (int t = 0; t < kTracks; ++t)
        {
            if (((needMask >> t) & 1u) != 0u)
                continue;
            const bool rampBusy = mixer_ != nullptr && mixer_->trackRampsBusy(r, t);
            const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedTrackTap(r, t);
            if (rampBusy || scSub)
                needMask = static_cast<std::uint16_t>(needMask | (1u << t));
        }
        splitNeedMasks[ri] = needMask;
        totalSplitNeeded += static_cast<std::size_t>(std::popcount(needMask));
    }
    while (totalSplitNeeded > kMaxSplitTracks && splitRacks != 0u)
    {
        // Un-split the lowest-cost split rack and assign it whole to whichever core has more of its load.
        int bestRack = -1;
        std::uint32_t bestLoad = ~std::uint32_t{0};
        for (std::uint32_t rm = splitRacks; rm != 0u; rm &= rm - 1u)
        {
            const int r = std::countr_zero(rm);
            const auto ri = static_cast<std::size_t>(r);
            const std::uint32_t total = rackCoreLoad[ri] + rackHelperLoad[ri];
            if (total < bestLoad)
            {
                bestLoad = total;
                bestRack = r;
            }
        }
        if (bestRack < 0)
            break;
        const auto bri = static_cast<std::size_t>(bestRack);
        const auto bit = static_cast<std::uint16_t>(1u << bestRack);
        splitRacks = static_cast<std::uint16_t>(splitRacks & ~bit);
        totalSplitNeeded -= static_cast<std::size_t>(std::popcount(splitNeedMasks[bri]));
        if (rackHelperLoad[bri] > rackCoreLoad[bri])
            helperWhole = static_cast<std::uint16_t>(helperWhole | bit);
        else
            coreWhole = static_cast<std::uint16_t>(coreWhole | bit);
    }

    FlatMultiRackCtx fctx{};
    fctx.self = this;
    fctx.baseCtx = baseCtx;
    fctx.coreWholeRacks = coreWhole;
    fctx.helperWholeRacks = helperWhole;

    std::array<std::array<std::int8_t, kTracks>, kScenes> slotMap{};
    std::uint8_t nextSlot = 0;
    for (std::uint32_t rm = splitRacks; rm != 0u; rm &= rm - 1u)
    {
        const int r = std::countr_zero(rm);
        const auto ri = static_cast<std::size_t>(r);
        slotMap[ri].fill(-1);
        for (std::uint32_t tm = splitNeedMasks[ri]; tm != 0u; tm &= tm - 1u)
        {
            const int t = std::countr_zero(tm);
            const std::uint8_t slot = nextSlot++;
            slotMap[ri][static_cast<std::size_t>(t)] = static_cast<std::int8_t>(slot);
            const AssignedSplitTrack assigned{static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(t), slot};
            if (((helperTrackMasks[ri] >> t) & 1u) != 0u)
                fctx.helperSplitTracks[fctx.helperSplitCount++] = assigned;
            else
                fctx.coreSplitTracks[fctx.coreSplitCount++] = assigned;
        }
    }

    const bool hasCoreWork = fctx.coreWholeRacks != 0u || fctx.coreSplitCount != 0u;
    const bool hasHelperWork = fctx.helperWholeRacks != 0u || fctx.helperSplitCount != 0u;
    const bool managedParallel = fx_ != nullptr && ! fx_->parallelProcessing() && hasCoreWork && hasHelperWork;
    if (managedParallel)
        fx_->setParallelProcessing(true);

    if (hasCoreWork && hasHelperWork)
        forkJoin_->run(&TrackSlots::flatMultiRackJob, &fctx, 1u, 2u);
    else
    {
        forkJoin_->recordSkippedWorker();
        flatMultiRackJob(&fctx, 3u);
    }
    if (sources_ != nullptr)
        sources_->reconcileFadeMasks();

    if (managedParallel)
    {
        fx_->commitParallelSlotUpdates();
        fx_->setParallelProcessing(false);
    }

    // Deterministic post-join reduction for split racks in strict ascending (rack, track) order for bit-exact parity.
    for (std::uint32_t rm = splitRacks; rm != 0u; rm &= rm - 1u)
    {
        const int r = std::countr_zero(rm);
        const auto ri = static_cast<std::size_t>(r);
        const bool isFocused = r == focusedRack_;
        StereoBlock rackSendAccum{};
        StereoBlock rackSendBAccum{};
        std::array<kernels::StereoMeter, kTracks> focusedMeters{};
        Mixer::RackTrackSummary summary{};

        for (int t = 0; t < kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            const int slot = slotMap[ri][ti];
            if (slot < 0)
            {
                if (mixer_ != nullptr)
                    mixer_->setTrackPeak(r, t, 0.0f);
                continue;
            }
            auto& cell = splitScratch_->cells[static_cast<std::size_t>(slot)];
            if (isFocused && cell.on)
                summary.focusedActiveTracks |= (1u << t);
            if (mixer_ == nullptr)
                continue;
            const auto& tr = cell.tr;
            if (tr.rampsIdle)
                summary.rampsIdleMask = static_cast<std::uint16_t>(summary.rampsIdleMask | (1u << t));
            if (tr.sendBRampIdle)
                summary.sendBRampsIdleMask = static_cast<std::uint16_t>(summary.sendBRampsIdleMask | (1u << t));
            if (! tr.muteSettled)
                summary.settledMuteMask = static_cast<std::uint16_t>(summary.settledMuteMask & ~(1u << t));
            if (! tr.out)
            {
                mixer_->setTrackPeak(r, t, 0.0f);
                continue;
            }

            const bool needSanitize = ! std::isfinite(tr.meter.sumL + tr.meter.sumR) ||
                                      (tr.meter.peakL > 0.0f && tr.meter.peakL < base::kDenormalThreshold) ||
                                      (tr.meter.peakR > 0.0f && tr.meter.peakR < base::kDenormalThreshold);
            if (needSanitize)
            {
                for (int i = 0; i < kBlockFrames; ++i)
                {
                    const float l = cell.trackBuf.l[i];
                    const float rSample = cell.trackBuf.r[i];
                    const float al = l < 0.0f ? -l : l;
                    const float ar = rSample < 0.0f ? -rSample : rSample;
                    cell.trackBuf.l[i] = (std::isfinite(l) && al >= base::kDenormalThreshold) ? l : 0.0f;
                    cell.trackBuf.r[i] = (std::isfinite(rSample) && ar >= base::kDenormalThreshold) ? rSample : 0.0f;
                }
            }

            // BOMB #2 exclusivity: direct-out tracks bypass parent rackBus.
            if (! mixer_->isTrackDirectOut(r, t))
            {
                if (! summary.rackHasOut)
                {
                    std::memcpy(&b.rackBus[ri], &cell.trackBuf, sizeof(StereoBlock));
                    summary.rackHasOut = true;
                }
                else
                {
                    dsp::add(b.rackBus[ri].l, cell.trackBuf.l, kBlockFrames);
                    dsp::add(b.rackBus[ri].r, cell.trackBuf.r, kBlockFrames);
                }
            }
            // BOMB #1 + #2: populate all-16-rack direct-out storage for every audible rack independent of isFocused.
            const bool rackAudible = ((mixer_->audibleRackMask() >> r) & 1u) != 0u;
            if (rackAudible && mixer_->trackOutput(r, t) != 0u)
            {
                std::memcpy(&b.rackTrack[ri][ti], &cell.trackBuf, sizeof(StereoBlock));
                b.rackStripOut[ri] = static_cast<std::uint16_t>(b.rackStripOut[ri] | (1u << t));
            }
            summary.renderedTracks = static_cast<std::uint16_t>(summary.renderedTracks | (1u << t));

            if (tr.send)
            {
                sanitizeStereoBlockIfNeeded(cell.sendBuf);
                if (! summary.sendUsed)
                {
                    std::memcpy(&rackSendAccum, &cell.sendBuf, sizeof(StereoBlock));
                    summary.sendUsed = true;
                }
                else
                {
                    dsp::add(rackSendAccum.l, cell.sendBuf.l, kBlockFrames);
                    dsp::add(rackSendAccum.r, cell.sendBuf.r, kBlockFrames);
                }
            }
            if (tr.sendB)
            {
                sanitizeStereoBlockIfNeeded(cell.sendBBuf);
                if (! summary.sendBUsed)
                {
                    std::memcpy(&rackSendBAccum, &cell.sendBBuf, sizeof(StereoBlock));
                    summary.sendBUsed = true;
                }
                else
                {
                    dsp::add(rackSendBAccum.l, cell.sendBBuf.l, kBlockFrames);
                    dsp::add(rackSendBAccum.r, cell.sendBBuf.r, kBlockFrames);
                }
            }

            mixer_->setTrackPeak(r, t, std::max(tr.meter.peakL, tr.meter.peakR));
            if (isFocused)
            {
                std::memcpy(&b.track[ti], &cell.trackBuf, sizeof(StereoBlock));
                focusedMeters[ti] = tr.meter;
                if (rackAudible)
                    summary.focusedStripOut = static_cast<std::uint16_t>(summary.focusedStripOut | (1u << t));
            }
        }

        if (mixer_ != nullptr)
            mixer_->recordRackTrackSummary(r, summary, summary.sendUsed ? &rackSendAccum : nullptr,
                                           summary.sendBUsed ? &rackSendBAccum : nullptr,
                                           isFocused ? &focusedMeters : nullptr);
    }

    if (mixer_ != nullptr)
        mixer_->endTracksMultiRack(b, workRacksMask);
}
} // namespace engine::mix
