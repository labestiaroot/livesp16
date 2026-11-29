// ARRANGER knobs 1–4 (ARR-011, UI-301): the focused row's SCENE, PATTERN, REPEAT and BPM. The v2 catalogue has no
// arrangement.row.* rows (they are focus-bound UI values, never saved): the screen declares their columns here and
// draws / applies them itself (StripOwner); the app's ParamSource serves the keys with these specs.
#pragma once

#include "gui/core/ColumnSpec.h"

#include <string_view>

namespace gui::screens
{
const ColumnSpec* arrangerColumn(std::string_view key) noexcept;
float arrangerDefault(std::string_view key) noexcept;
} // namespace gui::screens
