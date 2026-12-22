// The model's effects → the FX slot bank (message thread): EffectType ↔ effect id, and a model slot or a whole scene
// as the bank's plain data. Replaces v1's ParamSpec route table (core/params/catalogue/fx.cpp effectIdOf / the
// ModelFxSlots posts): the model's knob values are already indexed by the internal index k (FX-060), the options by
// their knob-set key (type1, type2, sync, lookAhead), placed at their position in the effect's descriptor.
#pragma once

#include "engine/fx/FxSlotState.h"
#include "fx/EffectDescriptor.h"
#include "model/Enums.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace model
{
struct EffectSlot;
struct Project;
} // namespace model

namespace engine::fxbank
{
class FxSlotBank;

// "" for Off (and for a type the registry does not know).
std::string_view effectIdOf(model::EffectType) noexcept;
model::EffectType effectTypeOf(std::string_view effectId) noexcept; // Off when the model has no type for it

// The descriptor's option position of "fx.<effect>.<key>" (what EffectBase::setOption's `which` is), −1 if none.
int optionIndexOf(const ::fx::EffectDescriptor&, std::string_view effect, std::string_view key) noexcept;

// One model slot as bank settings; `types` = the slot kind's engine list (FxSlotBank::types). A type the list does not
// hold (an effect behind a feature flag, or not allowed in this slot kind) is Off. PLUGIN (fx/effects/Plugin.h): the
// slot's BYPASS goes to the hosted effect (option kBypass, the processor's bypass off), option kSend marks the Send.
FxSlotSettings settingsOf(const model::EffectSlot&, ::fx::SlotKind,
                          std::span<const ::fx::EffectDescriptor* const> types) noexcept;

// Every slot of one scene (Off ones included), its FX mode and the project's quirk profile: what applyScene installs.
FxSlotState sceneState(const model::Project&, int scene, const FxSlotBank&, std::uint32_t quirkMask) noexcept;

// Multi-rack sparse 128-chain projection helpers (ADR-TWL-05, M-MR-05):
bool trackHasActiveEffects(const model::Track&) noexcept;
// Computes deterministic fxMap_[16][16] (0..127, -1 = unassigned). Returns false if >kMaxTrackChains tracks have active
// chains.
bool buildSparseFxMap(const model::Project&, std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>& outMap,
                      std::array<std::uint64_t, kTrackChainMaskWords>& outMask) noexcept;
} // namespace engine::fxbank
