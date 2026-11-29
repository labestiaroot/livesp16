// Knob-strip columns of the parameter catalogue (plan §12.2): one ColumnSpec per params::ParamSpec, with the wording
// the screens show. The catalogue's own format() is the file / MIDI / trace text ("0 st", "+3"); the screens keep v1's
// display text (pixel identity with v1, UID-200): PAN "C" / "L12" / "R12", PITCH "0.0" / "+1.5" with no unit, plain
// integers for levels, enums by label, Bool OFF / ON, Continuous "%.1f". Per-key display formats live in Columns.cpp.
//
// Built once (static storage, message thread); lookups by key are a binary search over the catalogue's keys.
#pragma once

#include "gui/core/ColumnSpec.h"
#include "params/ParamSpec.h"

#include <span>
#include <string_view>

namespace gui::columns
{
// The column of a catalogue key; null when the key is not in the catalogue.
const ColumnSpec* find(std::string_view key) noexcept;
// The column of a parameter spec (its catalogue row's column, or one made for a spec outside the catalogue).
ColumnSpec of(const params::ParamSpec&) noexcept;
// All columns, in ParamId order.
std::span<const ColumnSpec> all() noexcept;
} // namespace gui::columns
