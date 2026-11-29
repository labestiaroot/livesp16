// The RENDER preferences the RENDER AUDIO screen shows and edits (v1 core/params/catalogue/render.cpp; REN-001…011):
// the v2 parameter catalogue has no render.* rows yet, so the GUI declares the columns it shows here (labels, ranges,
// v1's formats and defaults). The app's ParamSource serves these keys (session preferences, scope 0); ParamSource::spec
// of one of them should return renderColumn(key).
//   render.repeats   1–64 (the screen walks 1×, 2×, 4×, 8×), default 1
//   render.bitDepth  16 / 24 / 32F, default 24
//   render.normalize OFF / ON, default OFF
//   render.remainder CUT / WRAP / LEAVE, default CUT
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/ScreenHost.h"

#include <string_view>

namespace gui::screens
{
const ColumnSpec* renderColumn(std::string_view key) noexcept;
float renderDefault(std::string_view key) noexcept;
// A render.* value; the default when the host does not serve the key.
inline float renderValue(ScreenHost* host, std::string_view key) noexcept
{
    if (host != nullptr && host->values().spec(key) != nullptr)
        return host->values().get(key, 0);
    return renderDefault(key);
}
} // namespace gui::screens
