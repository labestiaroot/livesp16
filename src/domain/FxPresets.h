// The built-in effects' presets (the preset system's effect side; the plug-ins' side is app/PluginPresets). A preset
// belongs to a family, the effect it is for (its fx::EffectParamSet id; the insert and the bus DELAY share "delay"),
// and is applied to a slot that holds that effect:
//
//   payload   a slot's settings as text: "fx-v1;effect=<family>;<option>=<value>;…;<knob key>=<step>;…" with every
//             option and knob of the slot kind's knob set, knobs as steps of their grid (the SYNC grid while SYNC is
//             on), so a preset means the same values on an insert and on a bus slot whose grids differ (a step
//             beyond the slot's grid is clamped to it). The payload is what a user preset file keeps (presets::
//             PresetFiles under <data>/Presets/FX/<family>/, id member "effect") and the snapshot a slot's
//             PresetMark compares with to say it was modified.
//   factory   each effect's bundled presets (a few per effect, made here): a payload of the keys they set, applied
//             over the slot kind's defaults; on a SEND slot they leave MIX at its default (send effects run fully
//             wet, FX-092). INIT is the defaults.
//   load      a payload (factory, user or INIT) applied to the slot as one undo step "LOAD PRESET", the slot's preset
//             named with the origin and the snapshot of what it holds after; an insert DUCKER keeps its SOURCE (the
//             track it listens to belongs to the slot, not to the sound).
//   mark      names the slot's current settings as preset `name` (after SAVE PRESET): one undo step "SAVE PRESET".
//
// Scenes and tracks 0-based, slots in FxSlot order (FX1, FX2, SEND, MASTER). Message thread.
#pragma once

#include "model/Track.h"

#include "base/Result.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace edit
{
class CommandBus;
}

namespace domain
{
struct FxFactoryPreset
{
    std::string_view name;
    std::string_view payload; // the keys it sets, without the "fx-v1;effect=…" head (fxPresetPayload's form)
};

inline constexpr std::string_view kFxPresetsFolder = "FX";      // <data>/Presets/FX
inline constexpr std::string_view kFxPresetIdMember = "effect"; // the preset file's id member

// The family of an effect type ("" for OFF and PLUGIN: no built-in presets).
std::string_view fxPresetFamily(model::EffectType) noexcept;
// The family's presets, in their order (empty for an unknown family).
std::span<const FxFactoryPreset> fxFactoryPresets(std::string_view family) noexcept;

// The slot's settings as a payload ("" when it holds no built-in effect).
std::string fxPresetPayload(const model::EffectSlot&, int slot);
// The slot's settings with `payload` applied over the slot kind's defaults of its type (a factory payload's head may be
// left out); refused when the payload is for another family or cannot be read. `factory`: MIX stays at its default
// on a SEND slot.
base::Result<model::EffectSlot> withFxPreset(const model::EffectSlot&, std::string_view payload, int slot, int track,
                                             bool factory);
// The slot names a preset and its settings differ from what that preset gave it.
bool fxPresetModified(const model::EffectSlot&, int slot);
// The slot holds its kind's defaults of its effect (what INIT gives; a slot that names no preset is shown as INIT,
// modified once it leaves them).
bool fxAtDefaults(const model::EffectSlot&, int slot, int track);

// LOAD PRESET: `payload` into the slot, which then names (`name`, `origin`); one undo step. False when refused or
// nothing changed; `why` says why when refused.
bool loadFxPreset(edit::CommandBus&, int slot, int scene, int track, std::string_view payload, const std::string& name,
                  model::PresetOrigin origin, std::string* why = nullptr);
// The slot's defaults as INIT.
bool initFxPreset(edit::CommandBus&, int slot, int scene, int track);
// The slot's current settings are preset (`name`, `origin`) now (after a save or a rename). False when unchanged.
bool markFxPreset(edit::CommandBus&, int slot, int scene, int track, const std::string& name,
                  model::PresetOrigin origin);
} // namespace domain
