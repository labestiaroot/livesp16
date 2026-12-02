// What SELECT PLUGIN lists (freesp16 PR #16's plugin.select popup; plan §10.2): the usable CLAP instruments the scan
// found, and what the selected track holds in the current scene. The scanner lives below the GUI (app/PluginHost), so
// the app keeps this view ("plugin.select") current; asking for it starts the first scan. Null: no plug-in host
// (plugins=0, tests).
//
// A choice is the command "plugin.select": a = scene (0-based), b = track (0-based), c = the index into `plugins`
// (−1 = NONE). One undo step.
#pragma once

#include <span>
#include <string_view>

namespace gui::popups
{
struct PluginChoice
{
    std::string_view id, name, vendor;
};

struct PluginSelectView
{
    std::span<const PluginChoice> plugins; // usable instruments, A→Z by name
    int current = -1;                      // the selected track's plug-in in `plugins`; −1 = none (or not installed)
    std::string_view currentName;          // the selected track's plug-in name ("" = none), also when not installed
    bool scanning = false;                 // the scan is still running: the list may grow
    std::string_view folder;               // where to put .clap files ("<shared>/Plugins")
};
} // namespace gui::popups
