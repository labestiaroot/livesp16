// What an import (or an export) did with every stock value that did not map one to one (plan §11.4): one item per
// value, with where it was ("Scene 3 › Track 5 › MidiCc2Data.param4Value"), what the stock file held, what the model
// got, the rule that decided and how sure that rule is. Shown as a list after the import (GUI, P6), written to the
// bundle as source/import-report.json, and its headline counts are MIDI-aware.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace services::interop::sp16
{
// info: kept differently but losslessly or not needed (an unused property, a default); approx: mapped to the nearest
// model value; lost: not representable in the model (the original stays in source/original.prj).
enum class Severity : std::uint8_t { Info, Approx, Lost };

// How the rule is known: read in the firmware's code, seen in real project files, documented by the research, or an
// assumption of the spec still to be confirmed by a controlled export (plan §17).
enum class Evidence : std::uint8_t { Firmware, Observed, Documented, Assumed };

std::string_view toString(Severity) noexcept;
std::string_view toString(Evidence) noexcept;

struct MigrationItem
{
    Severity severity = Severity::Info;
    std::string path;        // "Scene 3 › Track 5 › MidiCc2Data.param4Value"
    std::string stockValue;  // as the file held it ("int 300", "string \"FxType_Foo\"")
    std::string mappedValue; // what the model got ("127", "—" when nothing)
    std::string rule;        // "clamped to 0–127", "unknown effect type", "not used by freesp16"
    Evidence evidence = Evidence::Documented;
};

struct MigrationCounts
{
    int scenes = 0, tracks = 0, sampleTracks = 0, midiTracks = 0, as1Tracks = 0, thruTracks = 0;
    int patterns = 0, steps = 0, notes = 0, locks = 0, droppedLocks = 0; // steps: triggers; notes: on MIDI/AS-1
    int samples = 0, samplesMissing = 0;
    friend bool operator== (const MigrationCounts&, const MigrationCounts&) = default;
};

// Items that differ only in their scene / track / pattern numbers ("Scene 3 › Track 5 › …" and "Scene 9 › Track 1 › …"
// with the same value and rule): one group, its path with those numbers as "*", the item count and the first item.
struct MigrationGroup
{
    MigrationItem first;
    std::string pathPattern; // "Scene * › Track * › MidiCc2Data.ccNo1"; == first.path when count is 1
    int count = 0;
};

class MigrationReport
{
public:
    void add(MigrationItem item) { items_.push_back(std::move(item)); }
    void add(Severity s, std::string path, std::string stock, std::string mapped, std::string rule, Evidence e)
    {
        items_.push_back({s, std::move(path), std::move(stock), std::move(mapped), std::move(rule), e});
    }

    const std::vector<MigrationItem>& items() const noexcept { return items_; }
    int count(Severity s) const noexcept;
    MigrationCounts counts;
    // An export's report counts what was written ("Exported 16 scenes, …").
    bool exported = false;

    // "Imported 16 scenes, 3 MIDI and 1 AS-1 tracks, 1,204 notes; 2 values approximated, 1 lost." for the headline.
    std::string headline() const;
    // In first-seen order; a file's 256 tracks with the same unknown property make one group, not 256 lines.
    std::vector<MigrationGroup> groups() const;
    // One line per group (" ×256" when more than one item), for "copy as text" and the log.
    std::string toText() const;
    // source/import-report.json: {"counts": {...}, "items": [{...}]}, every item (stable key order, UTF-8).
    std::string toJson() const;

private:
    std::vector<MigrationItem> items_;
};

// Report path prefixes, 1-based as the unit shows them: trackPath(2, 4) + " › MidiCc2Data.param4Value".
std::string scenePath(int scene0);
std::string trackPath(int scene0, int track0);
} // namespace services::interop::sp16
