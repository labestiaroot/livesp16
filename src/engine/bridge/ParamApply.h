// A catalogue parameter onto the engine (plan §4.4): one switch on the ParamId — the stage, the field and the scope
// rules are resolved at compile time (v1 scanned 11 onParam handlers per change). Audio thread (the bridge's drain);
// tests call it directly.
//
// Scene / track parameters patch the mirror of their scene (Engine::installScene's tables) and the stage when that
// scene is current; project parameters go to their stage. False = the parameter has no engine effect (UI-only, such
// as colours) or lands elsewhere (the MIDI track's CC / program values go to midi_rt, P8), or the scope does not fit.
#pragma once

#include "base/Types.h"
#include "params/Params.h"

namespace engine
{
class Engine;
}

namespace engine::bridge
{
struct LfoDestMsg;

bool applyParam(Engine& engine, params::ParamId id, base::Scope scope, float value) noexcept;
// The LFO destination of a track (a ParamId as int, −1 = none).
bool applyLfoDestination(Engine& engine, base::Scope scope, int dest) noexcept;
// Multi-target LFO slot update (or legacy single-target when kLfoDestExplicitSlot is clear).
bool applyLfoTarget(Engine& engine, const LfoDestMsg& msg) noexcept;
} // namespace engine::bridge
