// Pass 3 of the stock importer (plan §11.4): a stock disk's samples. A project names its samples by URL —
// "$Int0/%Smp/Kicks/k1.wav": a volume ($Int0 the internal disk, $Ext0 a USB disk), a path alias (%Smp = Samples/,
// %Tmp = not documented) and the path below it — and keeps a sidecar "<sample>.wav.dat" (SampleAdjunctData: the
// sample's bar length and BPM). StockDisk finds each URL's file on the disk the project came from (plus any volume
// the caller maps), refuses paths that leave the disk, falls back to a bounded search by file name, and reads the
// sidecars. Everything it guessed is in the MigrationReport. Worker threads only (file access).
//
// The samples are used where they are (pool id "sp16:<url>"); copying them into the library is the library's job.
#pragma once

#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/MigrationReport.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace services::interop::sp16
{
namespace fs = std::filesystem;

// SampleAdjunctData (.wav.dat): an uncompressed tree, at most 64 KB.
struct WavDat
{
    double bar = 0.0, bpm = 0.0; // the sample's length in bars and its tempo (0 = not set)
    std::int64_t sampleNum = 0;
    friend bool operator== (const WavDat&, const WavDat&) = default;
};
inline constexpr std::size_t kMaxWavDatBytes = 64 * 1024;
Result<WavDat> parseWavDat(std::span<const std::byte>);

// "…/PIONEER DJ SAMPLER/Projects/x.prj" → "…/PIONEER DJ SAMPLER" (a TORAIZ folder likewise); else the parent of a
// Projects/ or System/ folder; else the file's folder.
fs::path inferDiskRoot(const fs::path& projectFile);

// The stock projects under `root` (a disk, its "PIONEER DJ SAMPLER" folder or any folder): every *.prj and the
// resume file System/data.rsm, sorted by path. Hidden ones (".name.prj", the firmware's staging copies) are listed
// apart, for recovery; "._name" (macOS metadata), hidden folders and links are skipped. At most kMaxListedProjects
// files, in folders at most kMaxProjectDepth levels below `root` (`truncated` when the walk stopped there).
inline constexpr std::size_t kMaxListedProjects = 2000;
inline constexpr int kMaxProjectDepth = 6;
struct StockProjects
{
    std::vector<fs::path> projects, hidden;
    bool truncated = false;
};
Result<StockProjects> findStockProjects(const fs::path& root);

struct StockVolume
{
    std::string name; // "$Ext0"
    fs::path root;    // where that disk is mounted (its "PIONEER DJ SAMPLER" folder or its root)
};

struct StockDiskOptions
{
    fs::path diskRoot;                // the project's disk (inferDiskRoot); every volume falls back to it
    std::vector<StockVolume> volumes; // tried before diskRoot for their volume
    bool searchByName = true;         // a URL not found where it points: the first file of that name on the disks
    int indexMaxFiles = 20000, indexMaxDepth = 8;
};

struct StockSample
{
    fs::path file;
    bool byName = false;           // found by the name search, not where the URL points
    std::optional<WavDat> sidecar; // nullopt: none, or unreadable (reported)
};

class StockDisk
{
public:
    explicit StockDisk(StockDiskOptions options);

    // The file `url` names, or nullopt (not found, or refused: reported under "Samples › <url>").
    std::optional<StockSample> locate(const std::string& url, MigrationReport& report);

    // For ImportOptions::samples: a found file → {"sp16:<url>", its absolute path, its file name}; two URLs that
    // reach the same file share the first one's entry. The StockDisk must outlive the import.
    SampleResolver resolver();

    // What resolver() found, by pool id (the sidecars for the library, the files for the bundle import).
    const std::map<std::string, StockSample>& found() const noexcept { return found_; }

private:
    void buildIndex();

    StockDiskOptions options_;
    std::map<std::string, StockSample> found_;
    std::map<std::string, std::string> idOfFile_; // canonical path → pool id
    std::map<std::string, fs::path> index_;       // lower-case file name → first file of that name
    bool indexed_ = false;
};
} // namespace services::interop::sp16
