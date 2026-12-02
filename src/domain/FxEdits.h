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
//   PLUGIN slots (plan §10.2; v1 PluginScreen's SELECT EFFECT PLUGIN): selectFxPlugin makes the slot PLUGIN hosting a
//                  plug-in (EffectSlot::plugin) from its defaults, or from its last state when it is the one the slot
//                  kept from an earlier PLUGIN (FX-007's rule); NONE = Off, as v1. Every other edit of the slot leaves
//                  its plug-in reference as it is when undone (the state the host recorded since stays). The host's
//                  autosave records the plug-in's state with recordFxPluginState (no undo step: the document is only
//                  marked modified, as domain/PluginState does for PLUGIN tracks); setFxPluginState is the same as an
//                  edit of the user's (a preset or a state loaded into the plug-in: the state and the bundled preset it
//                  came from, EffectSlot::plugin.preset, as one undo step; undo brings the old ones back — the host
//                  mounts the plug-in again from them).
//
// Scenes and tracks 0-based. Message thread only.
#pragma once

#include "model/Enums.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace edit
{
class CommandBus;
}

namespace model
{
struct EffectSlot;
struct PresetMark;
struct Project;
} // namespace model

namespace domain
{
// The fx::kSlot* bit of a slot (FxSlot order).
std::uint8_t fxSlotBit(int slot) noexcept;
const model::EffectSlot& fxSlotOf(const model::Project&, int slot, int scene, int track) noexcept;
// The slot kind may hold this type (Off always).
bool fxTypeAllowed(int slot, model::EffectType) noexcept;

// The slot kind's defaults of `type` (FX-092) into the slot's knobs and options (its type, plug-in and memory stay).
void applyFxDefaults(model::EffectSlot&, model::EffectType, int slot);
// `next` in place of the slot as one undo step labelled `label` (a literal); false when unchanged. The slot's plug-in
// reference is kept as it is (SetEffectSlot's rule for edits that are not about it).
bool commitFxSlot(edit::CommandBus&, int slot, int scene, int track, model::EffectSlot next, std::string_view label);

// The pure rewrite selectFxType applies.
model::EffectSlot withFxType(const model::EffectSlot&, model::EffectType, int slot, int track);

bool selectFxType(edit::CommandBus&, int slot, int scene, int track, model::EffectType);
bool setFxBypass(edit::CommandBus&, int slot, int scene, int track, bool on);
bool setFxKnob(edit::CommandBus&, int slot, int scene, int track, int k, double value01);
// The option's model value (0 for an option the model does not keep).
int fxOptionValue(const model::EffectSlot&, std::string_view key) noexcept;
bool setFxOption(edit::CommandBus&, int slot, int scene, int track, std::string_view key, int value);

// SELECT EFFECT PLUGIN: `id` "" = NONE (the slot goes Off). False when unchanged (the slot already hosts `id`).
bool selectFxPlugin(edit::CommandBus&, int slot, int scene, int track, const std::string& id, const std::string& name,
                    const std::string& path);
// False when the slot keeps no plug-in, or already holds `stateId` (a slot that holds another type now keeps it too).
bool recordFxPluginState(edit::CommandBus&, int slot, int scene, int track, const std::string& stateId);
// `presetRef`: the bundled preset the state came from ("" = none: a user preset, INIT, a state). False when the slot
// is not PLUGIN with a plug-in, or names both already. `label`: a literal (the undo step keeps it).
bool setFxPluginState(edit::CommandBus&, int slot, int scene, int track, const std::string& stateId,
                      const std::string& presetRef = {}, std::string_view label = "PLUG-IN STATE",
                      const model::PresetMark* mark = nullptr);
// The preset the slot's plug-in names now (PluginFx::mark), one undo step; false when unchanged or not PLUGIN.
bool setFxPluginMark(edit::CommandBus&, int slot, int scene, int track, const model::PresetMark& mark,
                     std::string_view label = "SAVE PRESET");
// The engine's FX slot index (engine::fxbank: FX1 of track t = 2t, FX2 = 2t + 1, SEND 32, MASTER 33) ↔ FxSlot order
// and track.
int fxEngineSlot(int slot, int track) noexcept;
void fxSlotOfEngine(int engineSlot, int& slot, int& track) noexcept;
} // namespace domain
