#include "plugin/adapters/PluginEffect.h"

#include "base/Limits.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"

#include <clap/ext/params.h>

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
    if (slot < 0 || slot >= engine::fxbank::kFxSlots || scene < 0 || scene >= base::kScenes)
        return false;
    // SSOT-04: resolve the rack-isolated StripPlugModBus slot deterministically on the message thread (zero race
    // against audio-thread sparse chain allocation). Rack/Send/Master slots (48..102) keep their canonical index;
    // Track inserts (0..47) map to dedicated per-(scene, track, unit) slots so cross-rack plugins never collide.
    const int busSlot = engine::mod::busFxSlotFor(scene, slot);
    const bool validBus = busSlot >= 0 && busSlot < engine::mod::kBusFxSlots;
    const int existingSlot = busSlot_.load(std::memory_order_acquire);
    const bool first = existingSlot < 0;
    engine::mod::StripPlugModBus* bus = nullptr;
    if (validBus && first)
        bus = engine::mod::StripPlugModRegistry::findBus(&bridge);
    retain();
    // installRaw frees the message's object (our new reference) when the queue is full.
    if (! bridge.installRaw(engine::bridge::InstallKind::FxPlugin, scene, slot,
                            static_cast<const engine::fxbank::FxPlugin*>(this), &releaseFn))
        return false; // SSOT-04: no scene bit stays behind a push that did not happen
    // Published (release) BEFORE the scene bit is OR-ed in: drainStripMods() loads the mask acquire, so a
    // set bit guarantees the bus and slot it pops with are visible — a premature OR would leave a stale bit
    // the audio thread could pop events through for a slot that never took the install.
    if (validBus)
    {
        if (first && bus != nullptr)
        {
            bus_.store(bus, std::memory_order_release);
            busSlot_.store(busSlot, std::memory_order_release);
            busSceneMask_.fetch_or(static_cast<std::uint16_t>(1u << scene), std::memory_order_release);
        }
        else if (! first && existingSlot == busSlot)
        {
            busSceneMask_.fetch_or(static_cast<std::uint16_t>(1u << scene), std::memory_order_release);
        }
    }
    return true;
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

void PluginEffect::drainStripMods() noexcept
{
    // SSOT-04: the mask first (acquire) — its release store is ordered after the bus/slot publication, so a set
    // bit guarantees the bus and slot loaded below are the ones that push populated.
    const std::uint16_t mask = busSceneMask_.load(std::memory_order_acquire);
    if (mask == 0)
        return;
    auto* const bus = bus_.load(std::memory_order_acquire);
    const int slot = busSlot_.load(std::memory_order_acquire);
    if (bus == nullptr || slot < 0 || slot >= engine::mod::kBusFxSlots)
        return;
    constexpr int kSharedFxSlotBase =
        engine::mod::kBusTrackInsertSlots + base::kRackBuses * base::kRackChainMax;
    const bool sharedSlot = slot >= kSharedFxSlotBase && slot < base::kTotalFxChainSlots;
    const std::uint16_t targetMask = bus->targetSceneMaskFx(slot);
    if (! sharedSlot && (targetMask & mask) == 0u)
        return;
    if (! bus->hasFx(slot))
    {
        if (sharedSlot && targetMask != 0u)
            bus->clearTargetSceneMaskFx(slot, targetMask);
        return;
    }
    engine::mod::StripPlugMod ev {};
    while (bus->popFx(slot, ev))
    {
        if (ev.scene < base::kScenes && ((mask >> ev.scene) & 1u) != 0)
            applyStripMod(ev);
    }
    if (! bus->hasFx(slot))
        bus->clearTargetSceneMaskFx(slot, sharedSlot ? targetMask : mask);
}

void PluginEffect::applyStripMod(const engine::mod::StripPlugMod& ev) noexcept
{
    clap::Instance::RtParamView p {}; // SSOT-03: the audio-side snapshot, never the main thread's param/value cache
    if (! instance_->rtParam(ev.clapId, p) || p.readOnly())
        return;
    if (! std::isfinite(p.minValue) || ! std::isfinite(p.maxValue) || p.maxValue < p.minValue)
        return;
    const bool modulatable = (p.flags & CLAP_PARAM_IS_MODULATABLE) != 0;
    StripModEntry* entry = nullptr;
    for (auto& e : stripModState_)
    {
        if (e.active && e.id == ev.clapId)
        {
            entry = &e;
            break;
        }
    }
    if ((ev.flags & engine::mod::kStripModRelease) != 0)
    {
        if (modulatable)
        {
            instance_->modulate(ev.clapId, 0.0, 0);
            if (entry != nullptr)
                entry->active = false;
        }
        else if (entry != nullptr)
        {
            instance_->automate(ev.clapId, entry->baseVal, 0);
            entry->active = false;
        }
        return;
    }
    if ((ev.flags & engine::mod::kStripModActive) == 0)
        return;
    if (entry == nullptr)
    {
        for (auto& e : stripModState_)
        {
            if (! e.active)
            {
                entry = &e;
                break;
            }
        }
        if (entry == nullptr)
            return;
        double baseVal = p.value; // the snapshot's mirror of the value cache (SSOT-03)
        if (! std::isfinite(baseVal))
            baseVal = std::isfinite(p.defaultValue) ? p.defaultValue : p.minValue;
        baseVal = std::clamp(baseVal, p.minValue, p.maxValue);
        if (p.stepped())
            baseVal = std::round(baseVal);
        entry->id = ev.clapId;
        entry->baseVal = baseVal;
        entry->active = true;
    }
    const double v01 = std::isfinite(ev.value01) ? std::clamp(static_cast<double>(ev.value01), 0.0, 1.0) : 0.0;
    double targetVal = p.minValue + (p.maxValue - p.minValue) * v01;
    if (p.stepped() || (ev.flags & engine::mod::kStripModStepped) != 0)
        targetVal = std::round(targetVal);
    targetVal = std::clamp(targetVal, p.minValue, p.maxValue);
    if (modulatable)
        instance_->modulate(ev.clapId, targetVal - entry->baseVal, 0);
    else
        instance_->automate(ev.clapId, targetVal, 0);
}

void PluginEffect::releaseActiveStripMods() noexcept
{
    for (auto& e : stripModState_)
    {
        if (! e.active)
            continue;
        clap::Instance::RtParamView p {}; // SSOT-03: the audio-side snapshot
        if (instance_->rtParam(e.id, p) && ! p.readOnly())
        {
            if ((p.flags & CLAP_PARAM_IS_MODULATABLE) != 0)
                instance_->modulate(e.id, 0.0, 0);
            else
                instance_->automate(e.id, e.baseVal, 0);
        }
        e.active = false;
    }
}

void PluginEffect::process(const engine::BlockContext& ctx, float* l, float* r) noexcept
{
    const auto frames = static_cast<std::uint32_t>(std::clamp(ctx.frames, 0, engine::kBlockFrames));
    if (frames == 0)
        return;
    float* inL = scratch_.data();
    float* inR = inL + engine::kBlockFrames;
    float* outL = inR + engine::kBlockFrames;
    float* outR = outL + engine::kBlockFrames;
    std::memcpy(inL, l, frames * sizeof(float));
    std::memcpy(inR, r, frames * sizeof(float));

    drainStripMods();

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
bool PluginEffect::pendingWake() const noexcept
{
    // SSOT-07: the wake signals an asleep CLAP slot must not starve on — host edits queued to the audio thread,
    // CLAP request_process / a preset wake, and strip-mod events waiting in this slot's bus queue.
    if (instance_->wakePending())
        return true;
    const std::uint16_t mask = busSceneMask_.load(std::memory_order_acquire);
    if (mask == 0)
        return false;
    auto* const bus = bus_.load(std::memory_order_acquire);
    const int slot = busSlot_.load(std::memory_order_acquire);
    return bus != nullptr && slot >= 0 && slot < engine::mod::kBusFxSlots && bus->hasFx(slot);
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
    releaseActiveStripMods();
    instance_->resetNow();
    instance_->stopNow();
    wetGain_ = 0.0f;
    resume_ = true;
}
} // namespace plugin::adapters
