// What a project stores for a PLUGIN slot (plan §10.2 "Persistence"): the plug-in id, where its binary was (a hint:
// the scanner finds it by id when it moved), a preset reference, bypass, and the state file — the content id of a
// blob in the bundle's StateStore (empty = the plug-in's defaults). The model / codec side maps these fields; this
// module only resolves and fills them.
#pragma once

#include "base/Result.h"

#include <string>

namespace plugin::scan
{
class Scanner;
}

namespace plugin::host
{
struct PluginRef
{
    std::string pluginId;
    std::string pathHint;
    std::string presetRef;
    std::string stateFile; // "sha256:<hex>" (clap::StateStore), empty = defaults
    bool bypass = false;
};

// The binary to load for `ref`: the hinted one when the scanner lists the plug-in there, else any binary that
// has it. Fails with the reason the picker shows (not installed, or the hinted binary's blocklist reason).
base::Result<std::string> resolveBinary(const PluginRef& ref, const scan::Scanner& scanner);
} // namespace plugin::host
