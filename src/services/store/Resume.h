// Resume, "last memory" (plan §11.1; v1 PRJ-020…023 ported to bundles):
//
//   <system>/resume.cbor      {1 format, 2 project bundle, 3 selection {1 scene, 2 pattern, 3 track, 4 screen},
//                              4 early exits}
//   <system>/resume.sixteen   the project as last saved or loaded (hard links: no copy of the data)
//   <system>/resuming/        crash guard: created before the boot load, removed after it
//   <system>/resumed          early-exit watch: created after a good boot load, removed once the session has run
//                             kSettleMs (or shut down cleanly)
//   <system>/crashed/         quarantine: resume.cbor + resume.sixteen of a project that stopped the program
//
// Start-up (atStartup):
//   - the guard exists → the previous boot load never finished: no resume, the resume file and copy move to crashed/,
//     the user is told, a new project starts (the stock behaviour);
//   - the early-exit marker exists → the program stopped within kSettleMs of reopening the project (a crash, a kill,
//     a power cut): early exits + 1; at kMaxEarlyExits the project is not reopened automatically;
//   - otherwise, with resume on, the last project reopens with its selection; when the bundle is gone, from the copy.
//     A newer autosave of it is offered ("Restore unsaved changes?").
// Any thread but audio; calls are serialised.
#pragma once

#include "base/Result.h"

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>

namespace services::store
{
struct Selection
{
    int scene = 0, pattern = 0, track = 0;
    std::string screen {}; // the UI's screen id ("" = home)
    friend bool operator== (const Selection&, const Selection&) = default;
};

struct StartupDecision
{
    enum class Kind : std::uint8_t { NewProject, Resume } kind = Kind::NewProject;
    std::filesystem::path source;   // the bundle to open (the project, or the resume copy when it is gone)
    std::filesystem::path identity; // the bundle it saves to
    Selection selection {};
    std::optional<std::filesystem::path> newerAutosave;
    std::string message; // for the user, when not empty
    bool crashed = false;
};

class Resume
{
public:
    static constexpr int kMaxEarlyExits = 2;
    static constexpr double kSettleMs = 60000.0;

    struct Config
    {
        std::filesystem::path systemDir;   // <data>/System
        std::filesystem::path autosaveDir; // <data>/System/autosave
    };
    explicit Resume(Config config);

    StartupDecision atStartup(bool resumeEnabled);
    base::Result<void> beginLoad(); // creates the guard
    void endLoad(bool ok);          // removes the guard; ok → starts the early-exit watch
    void settle();                  // ends the watch
    // After a save or a load: the resume file and the copy. Another project starts its early-exit count at 0.
    base::Result<void> markLoaded(const std::filesystem::path& bundle, const Selection& selection);
    // A clean exit or a standby keeps the selection (ok when there is no record to update).
    base::Result<void> updateSelection(const Selection& selection);
    void forget();   // the resume target was deleted
    void setAside(); // the resume target failed to load: into crashed/

    struct Record
    {
        std::filesystem::path project;
        Selection selection {};
        int earlyExits = 0;
    };
    std::optional<Record> read() const;

    std::filesystem::path resumeFile() const { return config_.systemDir / "resume.cbor"; }
    std::filesystem::path copyBundle() const { return config_.systemDir / "resume.sixteen"; }
    std::filesystem::path guardDir() const { return config_.systemDir / "resuming"; }
    std::filesystem::path watchMarker() const { return config_.systemDir / "resumed"; }
    std::filesystem::path crashedDir() const { return config_.systemDir / "crashed"; }

private:
    base::Result<void> write(const Record& r) const;
    void quarantine();

    Config config_;
    mutable std::mutex mutex_;
};
} // namespace services::store
