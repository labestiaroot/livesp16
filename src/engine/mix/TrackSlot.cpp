#include "engine/mix/TrackSlot.h"

#include "dsp/BlockOps.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/GlobalVoicePool.h"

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
    std::uint32_t active = 0;
    for (int t = 0; t < kTracks; ++t)
        active |= active_[static_cast<std::size_t>(t)] ? 1u << t : 0u;
    b.activeTracks = active;
    if (mixer_ != nullptr)
        mixer_->endTracks(b);
}
} // namespace engine::mix
