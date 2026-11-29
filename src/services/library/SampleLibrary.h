// The sample library's folder tree for BROWSE (LIB-001…003, LIB-010, LIB-014; ported from v1
// services/library/SampleLibrary without JUCE): the library root plus extra locations shown as one tree, listings and
// search on a worker. Alias paths name every node (the same strings a SampleRef::path holds, Locations.h):
//
//   ""                          the tree root: one folder per location, in order (library first)
//   "$Lib/Samples/Drums"        the library root's folders (only its audio folders are browsable: Samples/,
//                               RenderedAudio/, Recordings/)
//   "$Ext:<name>/…"             an added or removable location (a USB stick, the unit's internal stock disk)
//
// Listing drops names starting with '.' and non-audio files (LIB-003, LIB-010), lists folders first, sorts by natural
// order without case; length / channels / rate come from the file header only (AudioFile.h), BPM / bars from the stock
// "<file>.dat" sidecar (looked up only when the folder holds one). A symbolic link to a file is listed, one to a folder
// is not followed (no loops). Budget: 10,000 entries ≤ 300 ms on the A9.
//
// Which removable volumes exist is the platform's knowledge (hal storage: mount points never reach services/); the
// composition root passes them in with setRemovable(). File operations (copy / move / rename / trash) live
// separately (FileOps.h). Message thread API; list() / search() run on Workers.
#pragma once

#include "base/Result.h"
#include "services/library/Locations.h"
#include "services/library/Workers.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace services::library
{
enum class SortOrder : std::uint8_t
{
    AToZ,
    ZToA
}; // browse.sort (UI-312); folders always first

struct Location
{
    std::string alias; // "$Lib", "$Ext:<name>" (LIB-002)
    std::filesystem::path root;
    std::string name;      // shown in the tree root ("" = derived from the alias)
    bool removable = false;
    bool readOnly = false; // the stock firmware's tree, a stick's TORAIZ folder (UI-315)
};

struct Entry
{
    std::string name;
    bool folder = false;
    std::int64_t frames = 0; // 0 for folders and unreadable files
    int channels = 0;
    double rate = 0;
    double bpm = 0, bars = 0; // the stock sidecar's (0 = none)
    bool removable = false;
    std::string aliasPath; // "$Lib/Samples/kick.wav" — what a load stores as SampleRef::path
    std::filesystem::path file;
    bool readable = true; // false: an audio name whose header does not parse (shown, never loaded)
};

class SampleLibrary
{
public:
    static constexpr std::size_t kMaxSearchResults = 2000;
    static constexpr int kMaxSearchDepth = 32;
    static constexpr const char* kLayout[] = {"Projects", "Samples",  "RenderedAudio", "Recordings",
                                              "Scenes",   "Profiles", "System"};
    static constexpr const char* kAudioFolders[] = {"Samples", "RenderedAudio", "Recordings"};

    explicit SampleLibrary(Workers& workers) : workers_(workers) {}

    // LIB-001: creates the layout folders under `root` and makes it the "$Lib" location.
    base::Result<void> setRoot(const std::filesystem::path& root);
    const std::filesystem::path& root() const noexcept { return root_; }

    std::span<const Location> locations() const noexcept { return locations_; }
    void addLocation(Location); // LIB-002; replaces one with the same alias
    void removeLocation(std::string_view alias);
    // The platform's current removable volumes: replaces every removable location (true when the list changed).
    bool setRemovable(std::vector<Location> volumes);
    const Location* findLocation(std::string_view alias) const noexcept;

    // Alias path ↔ file (refuses "..", absolute rests and unknown aliases).
    std::optional<std::filesystem::path> resolve(std::string_view aliasPath) const;
    std::optional<std::string> aliasPathOf(const std::filesystem::path&) const;
    // The roots for sample resolution ($Lib and every $Ext:<name>; the bundle is the open project's, set by the
    // caller).
    SampleRoots roots() const;
    // `f` is (inside) a read-only location's root.
    bool isReadOnly(const std::filesystem::path& f) const;

    // Listing / search on a worker; `done` runs on the message thread.
    void list(std::string aliasPath, SortOrder, std::function<void(std::vector<Entry>)> done);
    void search(std::string text, std::function<void(std::vector<Entry>)> done); // LIB-014, all locations
    // The same work, synchronously (worker threads, tests, bench).
    std::vector<Entry> listNow(std::string_view aliasPath, SortOrder sort) const
    {
        return listIn(locations_, aliasPath, sort);
    }
    std::vector<Entry> searchNow(std::string_view text, std::size_t maxResults = kMaxSearchResults) const
    {
        return searchIn(locations_, text, maxResults);
    }

    static std::vector<Entry> listIn(const std::vector<Location>&, std::string_view aliasPath, SortOrder);
    static std::vector<Entry> searchIn(const std::vector<Location>&, std::string_view text, std::size_t maxResults);

private:
    Workers& workers_;
    std::filesystem::path root_;
    std::vector<Location> locations_;
};

void sortEntries(std::vector<Entry>&, SortOrder);
// Natural order without case: "kick 2" < "kick 10" < "Kick 11". Negative / 0 / positive.
int compareNatural(std::string_view a, std::string_view b) noexcept;
} // namespace services::library
