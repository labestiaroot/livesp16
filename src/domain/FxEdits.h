// Effect slot edits (effects/Commands.md, FX-006/007, FX-041…046, FX-060…093; v1 core/commands/fx SelectFxType,
// SetFxBypass, the knob / option ParamSpecs of fx::registerEffect). A slot is FxSlot order 0 FX1, 1 FX2 (inserts of
// a track), 2 SEND, 3 MASTER (the scene's); every edit is an edit::SetValue of the whole EffectSlot (exact undo; knob
// turns of one slot coalesce within the bus's window), reported as Structure::Effect (the engine rebuilds the scene's
// FX state).
//
//   selectFxType   the slot changes type: the old type's settings are remembered in the slot (FX-007) and the new
//                  one comes back with its last values (FX-006), else its defaults for the slot kind (FX-092); NONE
//                  zeroes the knobs (FX-091). A type the slot kind cannot hold is refused. A new insert Ducker's
//                  SOURCE is its own track (FX-1262).
//   setFxKnob      knob k (the internal index, FX-060) as a step fraction 0–1
//   setFxOption    an option of the effect's knob set by key (type1, type2, sync, lookAhead); SYNC converts the
//                  time / rate knobs between the free and the sync grid at the scene's tempo (FX-073)
//
// Scenes and tracks 0-based. Message thread only.
#pragma once

#include "model/Enums.h"

#include <cstdint>
#include <string_view>

namespace edit
{
class CommandBus;
}

namespace model
{
struct EffectSlot;
struct Project;
} // namespace model

namespace domain
{
// The fx::kSlot* bit of a slot (FxSlot order).
std::uint8_t fxSlotBit(int slot) noexcept;
const model::EffectSlot& fxSlotOf(const model::Project&, int slot, int scene, int track) noexcept;
// The slot kind may hold this type (Off always).
bool fxTypeAllowed(int slot, model::EffectType) noexcept;

// The pure rewrite selectFxType applies.
model::EffectSlot withFxType(const model::EffectSlot&, model::EffectType, int slot, int track);

bool selectFxType(edit::CommandBus&, int slot, int scene, int track, model::EffectType);
bool setFxBypass(edit::CommandBus&, int slot, int scene, int track, bool on);
bool setFxKnob(edit::CommandBus&, int slot, int scene, int track, int k, double value01);
// The option's model value (0 for an option the model does not keep).
int fxOptionValue(const model::EffectSlot&, std::string_view key) noexcept;
bool setFxOption(edit::CommandBus&, int slot, int scene, int track, std::string_view key, int value);
} // namespace domain
