#include "plugin/adapters/PluginInstrument.h"

#include "engine/bridge/EngineBridge.h"

#include <algorithm>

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

bool PluginInstrument::render(const engine::BlockContext& ctx, float* l, float* r) noexcept
{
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
        if (detaching_.load(std::memory_order_acquire) && ! instance_->processingNow())
            detaching_.store(false, std::memory_order_release);
        return wrote;
    }
    pendingAllOff_.store(false, std::memory_order_release);
    if (! choked_)
    {
        engine::notes::NoteEvent choke; // every note, after this block's own (a note struck in it included)
        choke.kind = engine::notes::NoteKind::Choke;
        choke.frame = static_cast<std::uint8_t>(std::clamp(ctx.frames - 1, 0, engine::kBlockFrames - 1));
        instance_->pushNote(choke);
        choked_ = true;
    }
    instance_->process(ctx, nullptr, nullptr, unheardL_.data(), unheardR_.data()); // its edits, flushes: not heard
    if (detaching_.load(std::memory_order_acquire) && ! instance_->processingNow())
        detaching_.store(false, std::memory_order_release);
    return false;
}

void PluginInstrument::drop(const engine::BlockContext& ctx) noexcept
{
    if (! instance_->processingNow())
        return;                // asleep or never started: the host detaches it at once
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
