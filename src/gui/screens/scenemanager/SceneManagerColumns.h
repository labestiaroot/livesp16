// The SCENE MANAGER's knob columns that have no v2 catalogue row (v1 scene.name and the sceneManager.* UI state of
// scene-manager.md "SEQ." / "TRACK", not saved): the screen declares them here; the app's ParamSource serves them at
// scope 0 (UI state) and ParamSource::spec of one of them should return sceneManagerColumn(key).
//   scene.name                   the focused scene's name (the column shows it; turning opens the name dialog)
//   sceneManager.seq.scene       SCENE No. 1–16        sceneManager.seq.pattern  PATTERN No. 1–16
//   sceneManager.seq.trackMode   TRACK CURRENT / ALL   sceneManager.seq.track    TRACK No. 1–16
//   sceneManager.seq.barLength   1–4 Bars              sceneManager.track.mode   TRACK CURRENT / ALL
#pragma once

#include "gui/core/ColumnSpec.h"

#include <string_view>

namespace gui::screens
{
const ColumnSpec* sceneManagerColumn(std::string_view key) noexcept;
} // namespace gui::screens
