#include "plugin/adapters/PluginInstrument.h"

#include "engine/bridge/EngineBridge.h"

#include <clap/ext/params.h>

#include <algorithm>
#include <cmath>

namespace plugin::adapters
{
PluginInstrument::PluginInstrument(std::unique_ptr<clap::Instance> instance) noexcept : instance_(std::move(instance))
{
}

void PluginInstrument::release() const noexcept
{
    if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1)
        delete this; // rt-ok: the last reference is dropped on the message thread (bridge collect, host)
}

void PluginInstrument::releaseFn(const void* p) noexcept
{
    if (p != nullptr)
        static_cast<const PluginInstrument*>(static_cast<const engine::sources::InstrumentSource*>(p))->release();
}

bool PluginInstrument::installInto(engine::bridge::EngineBridge& bridge, int scene, int track)
{
    retain();
    if (bridge.installRaw(engine::bridge::InstallKind::Instrument, scene, track,
                          static_cast<const engine::sources::InstrumentSource*>(this), &releaseFn))
        return true;
    // installRaw freed the message's object (our new reference) when the queue was full.
    return false;
}

void PluginInstrument::push(const engine::notes::NoteEvent& e) noexcept
{
    if (! bypass_.load(std::memory_order_acquire))
        instance_->pushNote(e);
}

void PluginInstrument::pushStripMod(const engine::mod::StripPlugMod& ev) noexcept
{
    stripMods_.push(ev);
}

void PluginInstrument::drainStripMods() noexcept
{
    engine::mod::StripPlugMod ev {};
    while (stripMods_.pop(ev))
        applyStripMod(ev);
}

void PluginInstrument::applyStripMod(const engine::mod::StripPlugMod& ev) noexcept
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

void PluginInstrument::releaseActiveStripMods() noexcept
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

bool PluginInstrument::render(const engine::BlockContext& ctx, float* l, float* r) noexcept
{
    drainStripMods();
    const int frames = std::clamp(ctx.frames, 0, engine::kBlockFrames);
    if (! bypass_.load(std::memory_order_acquire))
    {
        choked_ = false;
        // sp16plugins 4.5: the first STOP releases every note (a wildcard NOTE_OFF: tails ring), the second chokes
        // them; after the block's own notes at frame 0 (the sequencer's offs), before any struck later in it.
        if (pendingAllOff_.exchange(false, std::memory_order_acq_rel))
            allNotesOff(0);
        if (ctx.stoppedThisBlock)
            allNotesOff(0);
        if (ctx.hardStopThisBlock)
        {
            engine::notes::NoteEvent choke;
            choke.kind = engine::notes::NoteKind::Choke;
            instance_->pushNote(choke);
        }
        const bool wrote = instance_->process(ctx, nullptr, nullptr, l, r);
        if (wrote && bypassGain_ < 1.0f && frames > 0 && l != nullptr && r != nullptr)
        {
            const float from = bypassGain_;
            const float n = static_cast<float>(frames);
            for (int i = 0; i < frames; ++i)
            {
                const float g = from + (1.0f - from) * static_cast<float>(i + 1) / n;
                l[i] *= g;
                r[i] *= g;
            }
        }
        bypassGain_ = 1.0f;
        if (detaching_.load(std::memory_order_acquire) && ! instance_->processingNow())
            detaching_.store(false, std::memory_order_release);
        return wrote;
    }
    pendingAllOff_.store(false, std::memory_order_release);
    if (! choked_)
    {
        // Smooth transition into bypass: send AllOff (allowing natural release) and ramp audio 1->0 over 1 block.
        engine::notes::NoteEvent off;
        off.kind = engine::notes::NoteKind::AllOff;
        off.frame = static_cast<std::uint8_t>(std::clamp(frames - 1, 0, engine::kBlockFrames - 1));
        instance_->pushNote(off);
        choked_ = true;
    }
    if (bypassGain_ > 0.0f && frames > 0 && l != nullptr && r != nullptr)
    {
        const bool wrote = instance_->process(ctx, nullptr, nullptr, l, r);
        if (wrote)
        {
            const float from = bypassGain_;
            const float n = static_cast<float>(frames);
            for (int i = 0; i < frames; ++i)
            {
                const float g = from * (1.0f - static_cast<float>(i + 1) / n);
                l[i] *= g;
                r[i] *= g;
            }
        }
        bypassGain_ = 0.0f;
        if (detaching_.load(std::memory_order_acquire) && ! instance_->processingNow())
            detaching_.store(false, std::memory_order_release);
        return wrote;
    }
    bypassGain_ = 0.0f;
    instance_->process(ctx, nullptr, nullptr, unheardL_.data(), unheardR_.data()); // its edits, flushes: not heard
    if (detaching_.load(std::memory_order_acquire) && ! instance_->processingNow())
        detaching_.store(false, std::memory_order_release);
    return false;
}

void PluginInstrument::drop(const engine::BlockContext& ctx) noexcept
{
    if (! instance_->processingNow())
        return;                // asleep or never started: the host detaches it at once
    releaseActiveStripMods();
    if (! instance_->detach()) // Running -> DetachRequested
        instance_->process(ctx, nullptr, nullptr, unheardL_.data(), unheardR_.data()); // the block that lets go
}

void PluginInstrument::allNotesOff(int frame) noexcept
{
    if (bypass_.load(std::memory_order_acquire))
        return; // choked as BYPASS began
    engine::notes::NoteEvent e;
    e.kind = engine::notes::NoteKind::AllOff;
    e.frame = static_cast<std::uint8_t>(frame < 0 ? 0 : frame);
    instance_->pushNote(e);
}
} // namespace plugin::adapters
