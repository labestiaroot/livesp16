// Where a project's samples are (FMT-011/012, PRJ-040/041; plan §11.1), ported from v1 services/store/SampleRefs
// without JUCE. A pool entry (model::SampleRef) names its file by one string, SampleRef::path:
//
//     "$Lib/<rel>"          the user's sample library            (SampleRoots::library)
//     "$Bundle/<rel>"       the project bundle's samples/ folder (SampleRoots::bundle / "samples")
//     "$Ext:<name>/<rel>"   an external volume known by name     (SampleRoots::externals[name]; "$Ext:INTERNAL" =
//                                                                  the unit's stock disk, read-only)
//     anything else         an absolute path, kept verbatim      (imported stock samples are used where they are)
//
// splitLocation / joinLocation are exact inverses for every string (one that does not split cleanly is Absolute).
// Resolution never trusts a relative path: "..", ".", empty components, backslashes and absolute <rel> are refused,
// so a project can never make the app read outside its roots. A stock URL that the importer could not find stays in
// the pool as "$Int0/…" (id "sp16:<url>"): not absolute, so it resolves to nothing (a missing sample, never an error).
//
// Pure string work plus contentIdOfFile (reads the file): any thread.
#pragma once

#include "base/Result.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace services::library
{
inline constexpr std::string_view kLibPrefix = "$Lib";
inline constexpr std::string_view kBundlePrefix = "$Bundle";
inline constexpr std::string_view kExtPrefix = "$Ext:";
inline constexpr std::string_view kBundleSamplesFolder = "samples";

enum class LocationKind : std::uint8_t
{
    Library,
    Bundle,
    External,
    Absolute
};

struct SampleLocation
{
    LocationKind kind = LocationKind::Absolute;
    std::string volume; // External only: the volume name
    std::string path;   // relative to the root ('/'-separated); Absolute: the whole string
    friend bool operator== (const SampleLocation&, const SampleLocation&) = default;
};

SampleLocation splitLocation(std::string_view modelPath);
std::string joinLocation(const SampleLocation&);

// Where the roots are on this machine (the platform's paths; the composition root fills them).
struct SampleRoots
{
    std::filesystem::path library;                          // $Lib
    std::filesystem::path bundle;                           // the open project's bundle ($Bundle = bundle/samples)
    std::map<std::string, std::filesystem::path> externals; // $Ext:<name>
};

// True for a '/'-separated relative path without empty, "." or ".." components or backslashes.
bool safeRelativePath(std::string_view rel) noexcept;
// The file a location names, or nothing (unknown or unset root, unsafe relative path, relative "absolute" path).
std::optional<std::filesystem::path> resolveLocation(const SampleLocation&, const SampleRoots&);
inline std::optional<std::filesystem::path> resolveSamplePath(std::string_view modelPath, const SampleRoots& roots)
{
    return resolveLocation(splitLocation(modelPath), roots);
}
// The model path for `file`: "$Lib/…", "$Bundle/…" or "$Ext:<name>/…" when it lies below one of the roots (the most
// specific root wins), else the absolute path.
std::string modelPathOf(const std::filesystem::path& file, const SampleRoots& roots);

// A file name that is safe on FAT32 and in every root: no path separators, no characters FAT refuses, no leading or
// trailing dots/spaces, at most 64 bytes (never splitting a UTF-8 sequence), never empty.
std::string safeFileName(std::string_view name);

// "sha256:<hex>" of a file's bytes (a new SampleRef's id), streamed; an error names the file.
base::Result<std::string> contentIdOfFile(const std::filesystem::path& file);
} // namespace services::library
