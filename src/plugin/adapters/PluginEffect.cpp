#include "plugin/adapters/PluginEffect.h"

#include "engine/bridge/EngineBridge.h"

#include <algorithm>
#include <cmath>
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

void PluginEffect::releaseFn(const void* p) noexcept
{
    if (p != nullptr)
        static_cast<const PluginEffect*>(static_cast<const engine::fxbank::FxPlugin*>(p))->release();
}

bool PluginEffect::installInto(engine::bridge::EngineBridge& bridge, int scene, int slot)
{
    retain();
    // installRaw frees the message's object (our new reference) when the queue is full.
    return bridge.installRaw(engine::bridge::InstallKind::FxPlugin, scene, slot,
                             static_cast<const engine::fxbank::FxPlugin*>(this), &releaseFn);
}

void PluginEffect::setMix(float wet01) noexcept
{
    mix_.store(wet01 >= 0.0f ? std::min(wet01, 1.0f) : 0.0f, std::memory_order_release); // NaN → 0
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

void PluginEffect::Delay::clear(std::uint32_t delay) noexcept
{
    for (std::uint32_t k = 1; k <= delay; ++k) // what the next `delay` frames read
    {
        const std::uint32_t at = (pos + kRing - k) % kRing;
        l[at] = 0.0f;
        r[at] = 0.0f;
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
    const std::uint32_t wetDelay = wetDelay_.load(std::memory_order_acquire);
    if (resume_) // dropped since it last ran: what the lines hold is audio from before
    {
        wet_.clear(wetDelay);
        dry_.clear(total);
        resume_ = false;
    }
    wet_.push(outL, outR, frames, wetDelay, outL, outR);
    dry_.push(inL, inR, frames, total, inL, inR);

    const float to = ran && ! bypass_.load(std::memory_order_acquire) ? mix_.load(std::memory_order_acquire) : 0.0f;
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
engine::BlockContext PluginEffect::blockOf(const ::fx::ProcessContext& ctx) noexcept
{
    engine::BlockContext b;
    b.sampleRate = ctx.sampleRate;
    b.frames = engine::kBlockFrames;
    b.bpm = ctx.bpm;
    b.playing = ctx.transportRunning;
    b.ppqStart = ctx.ppqStart;
    b.ppqEnd = ctx.transportRunning && ctx.sampleRate > 0.0
                   ? ctx.ppqStart + ctx.bpm / 60.0 * engine::kBlockFrames / ctx.sampleRate
                   : ctx.ppqStart;
    return b;
}

void PluginEffect::process(const ::fx::ProcessContext& ctx, float* l, float* r) noexcept
{
    process(blockOf(ctx), l, r);
}

void PluginEffect::drop(const ::fx::ProcessContext&) noexcept
{
    // reset and stop_processing now, on this thread (no notes to end: an effect), so its own buffers start empty. A
    // slot that runs it again wakes it, from the dry path back into the wet one, both delay lines emptied first:
    // nothing from before plays. The host detaches an instance that was stopped at once.
    instance_->resetNow();
    instance_->stopNow();
    wetGain_ = 0.0f;
    resume_ = true;
}
} // namespace plugin::adapters
