// A stock project as a native bundle (plan §11.1 / §11.4). Importing a .prj writes the bundle with, beside the
// chunks:
//
//   source/original.prj        the file's bytes as read (the exporter writes over it; a later importer reads it)
//   source/import-report.json  the MigrationReport
//   source/import-state        "sha256:<hex>" of the project as imported (its canonical CBOR)
//
// ProjectOrigin gets the file's name, its content id and the importer's version. When a later build has a newer
// importer and the project is still as imported (its state matches), opening it imports source/original.prj again
// with that importer and saves the result: fixes to the importer reach unedited projects without a migration (v1's
// repair migrations V3/V4). An edited project is never re-imported. Worker threads only.
#pragma once

#include "model/Project.h"
#include "services/interop/sp16/MigrationReport.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/store/Bundle.h"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace services::interop::sp16
{
inline constexpr std::string_view kOriginalPrjFile = "source/original.prj";
inline constexpr std::string_view kImportReportFile = "source/import-report.json";
inline constexpr std::string_view kImportStateFile = "source/import-state";
inline constexpr std::size_t kMaxPrjBytes = 64u << 20; // real projects are a few MB

struct PrjBundleOptions
{
    StockDiskOptions disk;  // diskRoot empty: the .prj's disk (inferDiskRoot); for a re-import, only the pool's files
    std::string appVersion = "2";
};

struct PrjBundleImport
{
    std::unique_ptr<model::Project> project;
    MigrationReport report;
};

// Reads `prj`, imports it (samples through the stock disk) and writes `bundle` (created or replaced).
Result<PrjBundleImport> importPrjFile(const fs::path& prj, const fs::path& bundle, const PrjBundleOptions& options = {});
// The same for a project's bytes already in memory (a package's tree): `file` is the name its origin records;
// options.disk.diskRoot must name the disk its samples are on.
Result<PrjBundleImport> importPrjBytes(std::span<const std::byte> bytes, const std::string& file, const fs::path& bundle,
                                       const PrjBundleOptions& options);

// "sha256:<hex>" of the project's canonical CBOR: equal states, equal projects.
std::string projectState(const model::Project& project);

enum class Refresh : std::uint8_t
{
    NotImported, // made in freesp16
    Current,     // imported by this importer (or a newer one)
    ReadOnly,    // opened read-only: not touched
    Edited,      // changed since the import: kept as it is
    NoOriginal,  // source/original.prj or source/import-state is missing or unreadable: kept as it is
    Reimported,  // imported again and saved; `report` is the new import's
};

struct Refreshed
{
    Refresh what = Refresh::NotImported;
    MigrationReport report;
};

// After store::openBundle: re-import an unedited project imported by an older importer (`opened.project` is
// replaced and the bundle saved). Samples keep the pool entries the first import found ("sp16:<url>" ids); the stock
// disk is searched only for the others. A failed re-import or save leaves the project and the bundle as they were.
Result<Refreshed> refreshImport(store::OpenedProject& opened, const fs::path& bundle,
                                const PrjBundleOptions& options = {});
} // namespace services::interop::sp16
