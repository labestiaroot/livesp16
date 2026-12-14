// The source of a track whose audio comes from outside the engine (plan §5.2, §10.2): a PLUGIN track's instrument.
// The engine knows only this interface; plugin/adapters implements it over a CLAP instance (no SDK type crosses it).
//
// Lifetime: the object is handed to the engine with EngineBridge::install(InstallKind::Instrument, scene, track, …)
// and given back to the bridge's retire queue when it is replaced (the destroy function runs on the message thread).
// The engine keeps one per (scene, track); the current scene's are the track sources. At a scene switch the outgoing
// scene's instrument gets an all-notes-off and keeps rendering until it is silent (voices fade instead of choking),
// unless the incoming scene uses the same object.
//
// Every call below is on the audio thread (the fork-join helper for tracks of partition B): noexcept, no allocation,
// no lock, no system call.
#pragma once

#include "engine/BlockContext.h"
#include "engine/mod/StripPluginMod.h"
#include "engine/notes/NoteEvent.h"

namespace engine::sources
{
class InstrumentSource : public notes::NoteSink
{
public:
    // One block (ctx.frames frames) into l/r (overwritten). The notes pushed since the last render are this block's,
    // in frame order. false = silent block (l/r untouched).
    virtual bool render(const BlockContext& ctx, float* l, float* r) noexcept = 0;
    // Still producing sound (held notes or a tail): the engine keeps rendering a fading instrument while true.
    virtual bool sounding() const noexcept = 0;
    // The engine renders this instrument no more although it may still sound (a fade-out pushed out by newer ones):
    // it lets go now, as in a last block (ctx: this block's context), ending what it holds. Default: nothing to end.
    virtual void drop(const BlockContext& ctx) noexcept { (void)ctx; }
    // Touch-strip USER1/USER2 modulation event for a CLAP instrument parameter (audio thread, RT-safe).
    virtual void pushStripMod(const mod::StripPlugMod&) noexcept {}
};
} // namespace engine::sources
