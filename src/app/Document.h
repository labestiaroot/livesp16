// The open document (plan §4.3, §11.1): the command bus with its project, autosave and resume — what the UI loop ticks
// every frame and what a shutdown saves (quit, a termination signal; the unit's POWER key from P7 on).
//
//   <data>/Projects/<name>.sixteen   the user's bundles
//   <data>/System/                   resume state, autosave copies (System/autosave/), crashed/
//
// Start-up follows Resume::atStartup: the last project reopens (from its resume copy when the bundle is gone); a newer
// autosave of it is restored and the document marked unsaved — until the GUI can ask "Restore unsaved changes?".
#pragma once

#include "base/Result.h"
#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"
#include "services/store/Autosave.h"
#include "services/store/Resume.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace app
{
class Document
{
public:
    struct Config
    {
        std::filesystem::path dataDir;
        bool resume = true;
        bool autosave = true;
        double autosaveIdleMs = services::store::Autosave::kIdleIntervalMs;
        const base::threads::ThreadMap* threads = nullptr;
    };

    explicit Document(Config config);
    ~Document();

    // Opens what the resume state says (or starts a new project). Returns what happened, for the log.
    std::vector<std::string> start(double nowMs);
    // UI thread, once per frame: observers, autosave, the resume watch.
    void frame(double nowMs, bool playing);
    // Saves the changed chunks to the bundle (a new project: Projects/<name>.sixteen, a free name).
    base::Result<void> save();
    base::Result<void> open(const std::filesystem::path& bundle);
    void newProject();
    // Writes every chunk to `bundle` and makes it the document's file (SAVE AS; SAVE of a never-saved project).
    base::Result<void> saveAs(const std::filesystem::path& bundle);
    // CREATE NEW (PRJ-002): a new default project, saved at once as `bundle`.
    base::Result<void> create(const std::filesystem::path& bundle);
    // The document's bundle was renamed on disk: the document, the autosave and the resume state follow it.
    void moved(const std::filesystem::path& bundle);
    // Leaving: unsaved changes go to the autosave copy, the resume state keeps the selection, the watch ends.
    void shutdown();

    edit::CommandBus& bus() noexcept { return bus_; }
    const std::filesystem::path& bundle() const noexcept { return bundle_; }
    const std::string& name() const noexcept { return name_; }
    bool readOnly() const noexcept { return readOnly_; }
    std::string describe() const;

    std::filesystem::path projectsDir() const { return config_.dataDir / "Projects"; }
    std::filesystem::path systemDir() const { return config_.dataDir / "System"; }

private:
    void target(std::filesystem::path bundle);

    Config config_;
    edit::CommandBus bus_;
    services::store::Resume resume_;
    services::store::Autosave autosave_;
    std::filesystem::path bundle_;
    std::string name_ = "Untitled";
    services::store::Selection selection_ {};
    bool readOnly_ = false;
    double startedMs_ = 0;
    bool settled_ = false;
};
} // namespace app
