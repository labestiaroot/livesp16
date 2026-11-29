// The volumes the platform reports, as BROWSE's sample locations (v1 services/library InternalDisk,
// ProcMountsProvider and samplerFolders; here in the composition root, since mount points never reach services/). As
// the stock firmware shows them:
//   - the unit's internal disk (hal::Volume id "internal") is "$Ext:INTERNAL", rooted at its stock folder's Samples/
//     (else the stock folder, else the disk), named "Samples";
//   - a removable volume is "$Ext:<label>", rooted at its PIONEER DJ SAMPLER/Samples/ (firmware 1.6 and later), else
//     its TORAIZ/Samples/ (before 1.6), else the whole volume. It is named "Samples" ("Samples (<label>)" when two or
//     more volumes have such a folder), or the label when it has none.
// Every one is read-only (the app writes only to $Lib). The data volume, and a location whose root holds the data
// directory, are left out: those files are $Lib already. Stats a few folders; message thread.
#pragma once

#include "hal/System.h"
#include "services/library/SampleLibrary.h"

#include <filesystem>
#include <span>
#include <vector>

namespace app
{
inline constexpr const char* kStockFolder = "PIONEER DJ SAMPLER";
inline constexpr const char* kStockFolderOld = "TORAIZ";
inline constexpr const char* kInternalAlias = "$Ext:INTERNAL";

std::vector<services::library::Location> sampleLocations(std::span<const hal::Volume> volumes,
                                                         const std::filesystem::path& dataDir);
} // namespace app
