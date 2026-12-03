#include "engine/mix/TrackSlot.h"

#include "engine/fx/FxSlotBank.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/sources/SourceBank.h"

namespace engine::mix
{
void TrackSlots::renderTrack(int track) noexcept
{
    const auto t = static_cast<std::size_t>(track & (kTracks - 1));
    auto& blk = b_->track[t];
    bool on = sources_ != nullptr &&
              sources_->render(static_cast<int>(t), b_->inputs.data(), static_cast<int>(b_->inputs.size()), blk.l, blk.r);
    if (! on && ((fx_ != nullptr && ! fx_->insertIdle(static_cast<int>(t))) || ((keepAlive_ >> t) & 1u) != 0))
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
    const std::uint32_t helper = forkJoin_ != nullptr ? helper_ : 0u;
    if (forkJoin_ != nullptr && helper != 0u)
        forkJoin_->run(&TrackSlots::job, this, kAllTracks & ~helper, helper);
    else
        job(this, kAllTracks);
    std::uint32_t active = 0;
    for (int t = 0; t < kTracks; ++t)
        active |= active_[static_cast<std::size_t>(t)] ? 1u << t : 0u;
    b.activeTracks = active;
    if (mixer_ != nullptr)
        mixer_->endTracks(b);
}
} // namespace engine::mix
