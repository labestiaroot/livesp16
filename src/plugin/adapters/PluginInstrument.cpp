#include "plugin/adapters/PluginInstrument.h"

#include "engine/bridge/EngineBridge.h"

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

void PluginInstrument::allNotesOff(int frame) noexcept
{
    engine::notes::NoteEvent e;
    e.kind = engine::notes::NoteKind::AllOff;
    e.frame = static_cast<std::uint8_t>(frame < 0 ? 0 : frame);
    instance_->pushNote(e);
}
} // namespace plugin::adapters
