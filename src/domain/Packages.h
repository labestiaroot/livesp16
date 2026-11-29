// SAVE AS PACKAGE (manual A p.74, PRJ-007) and EXPORT / IMPORT SCENE (the PROJECT menu): the open project as a stock .tpkg (services/interop/sp16/StockPackage.h)
// that the unit's stock firmware opens: its tree through the stock exporter (a fresh tree in the 1.6x schema: what the
// stock format cannot hold is in the report), every sample it uses with its .dat sidecar when one lies next to it.
// Samples whose file cannot be found are left out (their tracks have none in the package; counted). The file is
// written next to the projects (<folder>/<name>.tpkg) through a staging file, so a failed save never leaves half a
// package. Blocking file I/O: message thread on request or a worker.
#pragma once

#include "base/Result.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string_view>

namespace domain::packages
{
struct Saved
{
    std::filesystem::path file;
    int samples = 0; // packed
    int missing = 0; // used but not found: left out
    int lost = 0;    // values the stock format cannot hold (the exporter's report)
};

using SampleFile = std::function<std::optional<std::filesystem::path>(const model::SampleRef&)>;

base::Result<Saved> savePackage(const model::Project& project, std::string_view name,
                                const std::filesystem::path& folder, const SampleFile& fileOf);

// EXPORT SCENE: scene `scene` alone as a stock .scn (<folder>/<name>.scn; the unit's folder is Scenes/), its samples
// embedded and listed in uid.spid.
base::Result<Saved> exportScene(const model::Project& project, int scene, std::string_view name,
                                const std::filesystem::path& folder, const SampleFile& fileOf);

// IMPORT SCENE: scene 0 of `imported` (services::interop::sp16::importScenePackageFile) replaces scene `scene`; the
// pool entries its tracks use and the project lacks are added. One undo step. False: nothing to change.
bool importScene(edit::CommandBus& bus, int scene, const model::Project& imported);
} // namespace domain::packages
