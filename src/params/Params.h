// The parameter catalogue (plan §4.2): ParamId is generated from params/catalogue.def, one ParamSpec per row. Lookups
// by id are an array index; by key (what files store) a binary search; by lock slot and stock CC a table.
//
// Model access works in parameter units: set() clamps (integral types rounded) and applies modelScale; a scope that
// does not fit the parameter (a track parameter without a track) or a lock-only parameter reads nothing and writes
// nothing. Message thread only: the engine never sees the model (it reads SceneImages).
#pragma once

#include "base/Types.h"
#include "params/ParamSpec.h"

#include <optional>
#include <span>
#include <string_view>

namespace params
{
enum class ParamId : std::uint16_t
{
#define APP_PARAM(Name, ...) Name,
#include "params/catalogue.def"
#undef APP_PARAM
    Count_
};
inline constexpr int kParamCount = static_cast<int>(ParamId::Count_);

const ParamSpec& spec(ParamId id) noexcept;
std::span<const ParamSpec> catalogue() noexcept; // in ParamId order
const ParamSpec* find(std::string_view key) noexcept;
const ParamSpec* forLock(model::LockSlot slot) noexcept; // the parameter a step lock of this slot locks
const ParamSpec* forMidiCc(int cc) noexcept;             // the stock's fixed CC (null: none or out of range)

std::optional<double> get(const model::Project& project, ParamId id, base::Scope scope) noexcept;
// True when the model changed.
bool set(model::Project& project, ParamId id, base::Scope scope, double value) noexcept;

// The model's own value of the parameter (no clamping, no modelScale; an absent optional is 0): what an undo stores and
// restores, exactly (a value between the knob's steps, from an imported file, survives). The scope rules as above.
std::optional<double> getRaw(const model::Project& project, ParamId id, base::Scope scope) noexcept;
bool setRaw(model::Project& project, ParamId id, base::Scope scope, double modelValue) noexcept;

// The same for one track (a Track-scope parameter) or one scene (a Scene-scope parameter).
std::optional<double> get(const model::Track& track, ParamId id) noexcept;
bool set(model::Track& track, ParamId id, double value) noexcept;
std::optional<double> get(const model::Scene& scene, ParamId id) noexcept;
bool set(model::Scene& scene, ParamId id, double value) noexcept;
} // namespace params
