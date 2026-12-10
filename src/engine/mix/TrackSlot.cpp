#include "engine/mix/TrackSlot.h"

#include "dsp/BlockOps.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/GlobalVoicePool.h"

#include <cmath>
#include <cstring>

namespace engine::mix
{
void TrackSlots::renderTrack(int track) noexcept
{
    const auto t = static_cast<std::size_t>(track & (kTracks - 1));
    auto& blk = b_->track[t];
    const bool awake = ((awakeMask_ >> t) & 1u) != 0;
    const bool trySources =
        sources_ != nullptr && (voicePool_ == nullptr || sources_->hasNonPoolSource(scene_, static_cast<int>(t)));
    bool on = awake && trySources &&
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
            alignas(16) float poolL[kBlockFrames] {};
            alignas(16) float poolR[kBlockFrames] {};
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
    const bool managedParallel =
        fx_ != nullptr && forkJoin_ != nullptr && forkJoin_->hasWorker() && ! fx_->parallelProcessing();
    if (managedParallel)
        fx_->setParallelProcessing(true);
    if (sidechain_ != nullptr && sidechain_->trackWaveCount() > 1)
    {
        for (int w = 0; w < sidechain_->trackWaveCount(); ++w)
        {
            const std::uint32_t wave = sidechain_->trackWave(w);
            if (wave == 0u)
                continue;
            const std::uint32_t hMask = forkJoin_ != nullptr ? (helper_ & wave) : 0u;
            const std::uint32_t aMask = wave & ~hMask;
            if (forkJoin_ != nullptr && hMask != 0u && aMask != 0u)
                forkJoin_->run(&TrackSlots::job, this, aMask, hMask);
            else
            {
                if (forkJoin_ != nullptr)
                    forkJoin_->recordSkippedWorker();
                job(this, wave);
            }
        }
    }
    else
    {
        const std::uint32_t helper = forkJoin_ != nullptr ? helper_ : 0u;
        if (forkJoin_ != nullptr && helper != 0u)
            forkJoin_->run(&TrackSlots::job, this, kAllTracks & ~helper, helper);
        else
        {
            if (forkJoin_ != nullptr)
                forkJoin_->recordSkippedWorker();
            job(this, kAllTracks);
        }
    }
    if (managedParallel)
    {
        fx_->commitParallelSlotUpdates();
        fx_->setParallelProcessing(false);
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
            alignas(16) float poolL[kBlockFrames] {};
            alignas(16) float poolR[kBlockFrames] {};
            if (voicePool_->renderTrack(scene_, t, poolL, poolR))
            {
                dsp::add(blk.l, poolL, kBlockFrames);
                dsp::add(blk.r, poolR, kBlockFrames);
            }
        }
    }
    if (! on && awake &&
        ((fx_ != nullptr && ! fx_->insertIdle(scene_, t)) || ((keepAlive_ >> t) & 1u) != 0))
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

    const bool managedParallel =
        fx_ != nullptr && forkJoin_ != nullptr && forkJoin_->hasWorker() && ! fx_->parallelProcessing();
    if (managedParallel)
        fx_->setParallelProcessing(true);
    if (sidechain_ != nullptr && sidechain_->trackWaveCount() > 1 && scene_ == focusedRack_)
    {
        for (int w = 0; w < sidechain_->trackWaveCount(); ++w)
        {
            const std::uint32_t wave = sidechain_->trackWave(w);
            if (wave == 0u)
                continue;
            const std::uint32_t hMask = forkJoin_ != nullptr ? (helper_ & wave) : 0u;
            const std::uint32_t aMask = wave & ~hMask;
            if (forkJoin_ != nullptr && hMask != 0u && aMask != 0u)
                forkJoin_->run(&TrackSlots::singleRackJob, this, aMask, hMask);
            else
            {
                if (forkJoin_ != nullptr)
                    forkJoin_->recordSkippedWorker();
                singleRackJob(this, wave);
            }
        }
    }
    else
    {
        const std::uint32_t helper = forkJoin_ != nullptr ? helper_ : 0u;
        if (forkJoin_ != nullptr && helper != 0u)
            forkJoin_->run(&TrackSlots::singleRackJob, this, kAllTracks & ~helper, helper);
        else
        {
            if (forkJoin_ != nullptr)
                forkJoin_->recordSkippedWorker();
            singleRackJob(this, kAllTracks);
        }
    }
    if (managedParallel)
    {
        fx_->commitParallelSlotUpdates();
        fx_->setParallelProcessing(false);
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

    StageAScratch scratch {};
    alignas(16) float gains[kBlockFrames * kernels::kLanes] {};
    alignas(16) float muteGain[kBlockFrames] {};
    StereoBlock trackSendBBuf {};
    StereoBlock rackSendAccum {};
    StereoBlock rackSendBAccum {};
    std::array<kernels::StereoMeter, kTracks> focusedMeters {};
    Mixer::RackTrackSummary summary {};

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

        const bool trySources =
            sources_ != nullptr && (voicePool_ == nullptr || sources_->hasNonPoolSource(rack, t));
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
                alignas(16) float poolL[kBlockFrames] {};
                alignas(16) float poolR[kBlockFrames] {};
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

        Mixer::TrackResult tr {};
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
        summary.renderedTracks = static_cast<std::uint16_t>(summary.renderedTracks | (1u << t));

        if (tr.send)
        {
            if (needSanitize)
            {
                for (int i = 0; i < kBlockFrames; ++i)
                {
                    const float l = scratch.sendBuf.l[i];
                    const float r = scratch.sendBuf.r[i];
                    const float al = l < 0.0f ? -l : l;
                    const float ar = r < 0.0f ? -r : r;
                    scratch.sendBuf.l[i] = (std::isfinite(l) && al >= base::kDenormalThreshold) ? l : 0.0f;
                    scratch.sendBuf.r[i] = (std::isfinite(r) && ar >= base::kDenormalThreshold) ? r : 0.0f;
                }
            }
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
            if (needSanitize)
            {
                for (int i = 0; i < kBlockFrames; ++i)
                {
                    const float l = trackSendBBuf.l[i];
                    const float r = trackSendBBuf.r[i];
                    const float al = l < 0.0f ? -l : l;
                    const float ar = r < 0.0f ? -r : r;
                    trackSendBBuf.l[i] = (std::isfinite(l) && al >= base::kDenormalThreshold) ? l : 0.0f;
                    trackSendBBuf.r[i] = (std::isfinite(r) && ar >= base::kDenormalThreshold) ? r : 0.0f;
                }
            }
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
            summary.focusedStripOut = static_cast<std::uint16_t>(summary.focusedStripOut | (1u << t));
        }
    };

    if (isFocused && sidechain_ != nullptr && sidechain_->trackWaveCount() > 1)
    {
        for (int w = 0; w < sidechain_->trackWaveCount(); ++w)
        {
            for (std::uint32_t wm = sidechain_->trackWave(w); wm != 0u; wm &= wm - 1u)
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
    MultiRackCtx ctx {this, &b, &awakeMasks, &keepAliveMasks, &ghostMasks};
    const std::uint32_t work = static_cast<std::uint32_t>(workRacksMask);
    const std::uint32_t helper = forkJoin_ != nullptr ? (rackHelperMask & work) : 0u;
    const std::uint32_t core = work & ~helper;
    const bool managedParallel =
        fx_ != nullptr && forkJoin_ != nullptr && forkJoin_->hasWorker() && ! fx_->parallelProcessing();
    if (managedParallel)
        fx_->setParallelProcessing(true);
    if (forkJoin_ != nullptr && helper != 0u && core != 0u)
        forkJoin_->run(&TrackSlots::multiRackJob, &ctx, core, helper);
    else
    {
        if (forkJoin_ != nullptr)
            forkJoin_->recordSkippedWorker();
        multiRackJob(&ctx, work);
    }
    if (managedParallel)
    {
        fx_->commitParallelSlotUpdates();
        fx_->setParallelProcessing(false);
    }
    if (mixer_ != nullptr)
        mixer_->endTracksMultiRack(b, workRacksMask);
}
} // namespace engine::mix
