#include "plugin/adapters/PluginEffect.h"

#include <algorithm>
#include <cstring>

namespace plugin::adapters
{
namespace
{
constexpr std::uint32_t kRing = PluginEffect::kMaxLatency + engine::kBlockFrames;
}

PluginEffect::PluginEffect(std::unique_ptr<clap::Instance> instance) : instance_(std::move(instance))
{
    for (auto* d : {&wet_, &dry_})
    {
        d->l.assign(kRing, 0.0f); // rt-ok: message-thread construction
        d->r.assign(kRing, 0.0f); // rt-ok: message-thread construction
    }
    scratch_.assign(std::size_t {4} * engine::kBlockFrames, 0.0f); // rt-ok: message-thread construction
    apply();
}

void PluginEffect::release() const noexcept
{
    if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1)
        delete this; // rt-ok: the last reference is dropped on the message thread
}

void PluginEffect::setTarget(std::uint32_t frames) noexcept
{
    target_.store(std::min(frames, kMaxLatency), std::memory_order_release);
    apply();
}

void PluginEffect::refresh() noexcept { apply(); }

void PluginEffect::apply() noexcept
{
    const std::uint32_t own = std::min(instance_->latency(), kMaxLatency);
    const std::uint32_t total = std::max(own, target_.load(std::memory_order_acquire));
    wetDelay_.store(total - own, std::memory_order_release);
    total_.store(total, std::memory_order_release);
}

void PluginEffect::Delay::push(const float* inL, const float* inR, std::uint32_t frames, std::uint32_t delay,
                               float* outL, float* outR) noexcept
{
    for (std::uint32_t i = 0; i < frames; ++i)
    {
        l[pos] = inL[i];
        r[pos] = inR[i];
        const std::uint32_t at = (pos + kRing - delay) % kRing;
        outL[i] = l[at];
        outR[i] = r[at];
        pos = (pos + 1) % kRing;
    }
}

void PluginEffect::process(const engine::BlockContext& ctx, float* l, float* r) noexcept
{
    const auto frames = static_cast<std::uint32_t>(std::min(ctx.frames, engine::kBlockFrames));
    float* inL = scratch_.data();
    float* inR = inL + engine::kBlockFrames;
    float* outL = inR + engine::kBlockFrames;
    float* outR = outL + engine::kBlockFrames;
    std::memcpy(inL, l, frames * sizeof(float));
    std::memcpy(inR, r, frames * sizeof(float));

    // A block the plug-in did not run (asleep on silence, detached for a restart) is a bypassed one: silence into
    // the wet line, the dry path faded in.
    const bool ran = instance_->process(ctx, inL, inR, outL, outR);
    if (! ran)
    {
        std::memset(outL, 0, frames * sizeof(float));
        std::memset(outR, 0, frames * sizeof(float));
    }
    const std::uint32_t total = total_.load(std::memory_order_acquire);
    wet_.push(outL, outR, frames, wetDelay_.load(std::memory_order_acquire), outL, outR);
    dry_.push(inL, inR, frames, total, inL, inR);

    const float to = ran && ! bypass_.load(std::memory_order_acquire) ? 1.0f : 0.0f;
    const float from = wetGain_;
    const float n = static_cast<float>(frames);
    for (std::uint32_t i = 0; i < frames; ++i)
    {
        const float g = from == to ? to : from + (to - from) * static_cast<float>(i + 1) / n;
        l[i] = g * outL[i] + (1.0f - g) * inL[i];
        r[i] = g * outR[i] + (1.0f - g) * inR[i];
    }
    wetGain_ = to;
}
} // namespace plugin::adapters
