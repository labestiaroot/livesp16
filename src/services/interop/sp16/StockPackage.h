// The stock packages (manual A p.74 SAVE AS PACKAGE, the PROJECT menu's EXPORT SCENE / IMPORT SCENE; research notes
// "packages", own words): both are the same zip (StockZip.h), written by one firmware routine.
//
//   <name>.prj        the ProjectData tree in its "vltrgzip" container, stored        (both)
//   uid.spid          the ScenePackId tree, stored                                    (.scn only)
//   <sample file>     every sample the project uses, once, under its bare file name, deflate level 1
//   <sample file>.dat its SampleAdjunctData sidecar when there is one, deflate level 5
//
// Inside the archived tree each sample URL points at the unit's temporary area ("$Int0/%Tmp/<file>"); a missing
// sample's URL is cleared; two samples with one file name become "stem (1).ext", "stem (2).ext". A .tpkg holds the
// whole project; a .scn a project tree with only the exported scene (as its first SceneData) and uid.spid: one child
// SourceId0…SourceId15 per track with the sample's size, its sidecar's size (0: none) and its original URL.
//
// Opening (both): the samples go to "Samples/[Imported]/<file stem>/" on the disk (the stock unit unpacks a .tpkg
// to its temporary area first and moves the samples there when the project is saved; v2 puts them there at once).
// A .scn folder that exists with another uid.spid gets " (n)" until one matches or is free (a matching one is reused:
// the same pack is not imported twice); a .tpkg folder the same way with its files. The archived URLs are rewritten to
// "$Int0/%Smp/[Imported]/<folder>/<file>" and the tree is imported like any stock project.
//
// Packages are read in memory (kMaxPackageBytes). Worker threads only (file access).
#pragma once

#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/StockZip.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace services::interop::sp16
{
inline constexpr std::string_view kPackageExtension = ".tpkg", kScenePackExtension = ".scn";
inline constexpr std::string_view kScenePackIdEntry = "uid.spid";
inline constexpr std::string_view kTempUrlPrefix = "$Int0/%Tmp/";
inline constexpr std::string_view kImportedFolder = "[Imported]";
inline constexpr std::size_t kMaxPackageBytes = 128u * 1024u * 1024u; // 128 MiB, read in memory (P0-04)
// Per-entry (64 MiB) and cumulative (128 MiB) inflated caps live in StockZip.h; readPackage enforces both.
inline constexpr int kSampleLevel = 1, kSidecarLevel = 5;               // the unit's deflate levels

struct StockPackage
{
    std::string projectEntry;     // "<name>.prj"
    Node project;                 // ProjectData
    std::optional<Node> scenePack; // ScenePackId (.scn)
    std::vector<ZipEntry> files;  // the samples and sidecars, in package order
};

Result<StockPackage> readPackage(std::span<const std::byte> bytes);
Result<std::vector<std::byte>> writePackage(const StockPackage& package);

// A sample to pack: its bytes and its sidecar's (nullopt: none).
struct PackSample
{
    std::vector<std::byte> data;
    std::optional<std::vector<std::byte>> sidecar;
};
// The sample file a URL of the tree names (nullopt: missing: the URL is cleared).
using PackLocate = std::function<std::optional<PackSample>(const std::string& url)>;

// SAVE AS PACKAGE / EXPORT SCENE from a stock tree: collects the samples, rewrites the URLs. `scene` ≥ 0: a .scn of
// that scene (its SceneData alone, uid.spid), else a .tpkg of the whole tree. `name`: the package's name (no
// extension). Missing samples are reported under "Package › <url>".
Result<StockPackage> packTree(const Node& project, std::string_view name, const PackLocate& locate, int scene = -1,
                              MigrationReport* report = nullptr);

// The folder a package's samples go to under `samplesRoot` ("…/Samples"): "[Imported]/<stem>", or "<stem> (n)" when
// that holds something else. Pure for the decision; reads the folders it compares.
std::filesystem::path importFolder(const StockPackage& package, const std::filesystem::path& samplesRoot,
                                   std::string_view stem);

// Writes the package's samples into `folder` (created) and returns the tree with its URLs pointing there
// ("$Int0/%Smp/[Imported]/<folder name>/<file>"; the disk's Samples folder is %Smp).
Result<Node> unpackSamples(const StockPackage& package, const std::filesystem::path& folder);

// Opening a .tpkg: unpacks it on the disk `diskRoot` (its Samples folder) and imports the project into `bundle`.
Result<PrjBundleImport> openPackageFile(const std::filesystem::path& tpkg, const std::filesystem::path& diskRoot,
                                        const std::filesystem::path& bundle, const PrjBundleOptions& options = {});

// IMPORT SCENE: unpacks a .scn on `diskRoot` and imports its scene: `project` holds it as scene 0 (named after the
// folder, as the unit does), its samples in the pool. The caller puts it where the selected scene is.
struct ImportedScene
{
    std::unique_ptr<model::Project> project;
    std::string folder;
    MigrationReport report;
};
Result<ImportedScene> importScenePackageFile(const std::filesystem::path& scn, const std::filesystem::path& diskRoot);
} // namespace services::interop::sp16
