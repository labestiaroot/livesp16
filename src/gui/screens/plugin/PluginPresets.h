// PRESETS of a plug-in slot (freesp16 PR #16's PRESETS; v1 ui/screens/plugin/PluginScreen.cpp), now the generic
// preset system's (gui/core/Presets.h): the PRESETS browser (gui/widgets/PresetBrowser.h) over a PresetSource the app
// implements (app/PluginPresets: user presets in <shared>/Presets/Plugins, shared by every project, track and FX
// slot; the plug-in's bundled presets; INIT). The PLUGIN page's PRESET card in the context bar, its SHIFT + push menu
// and a PLUGIN track's TRACK MENU open the popup "plugin.presets", over the source the app hands out in the view
// "plugin.presets" (the selected track's instrument in the current scene; no view: no plug-in host). An FX slot's
// plug-in uses the same browser over its own source (gui::openPresetBrowser).
//
// A browser and the dialogs opened from it act on the plug-in it was opened for only: another plug-in in the slot by
// then (a track or scene changed behind the popup) is refused, "Plugin selection changed".
#pragma once

#include "gui/core/PopupSpec.h"
#include "gui/core/Presets.h"

namespace gui::screens
{
// The names the plug-in screens used before the preset system was generic.
using PluginPresetItem = PresetItem;
using PluginPresetSource = PresetSource;

// The view "plugin.presets" (the app's source for the selected track's instrument; it outlives the popups).
struct PluginPresetsView
{
    PresetSource* source = nullptr;
};

void registerPluginPresets(PopupRegistry&); // plugin.presets (the view "plugin.presets")
} // namespace gui::screens
