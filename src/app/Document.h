// The open document (plan §4.3, §11.1): the command bus with its project, autosave and resume — what the UI loop ticks
// every frame and what a shutdown saves (quit, a termination signal), and what a standby writes and checks first.
//
//   <data>/Projects/<name>.sixteen   the user's bundles
//   <data>/System/                   resume state, autosave copies (System/autosave/), crashed/
//
// Start-up follows Resume::atStartup: the last project reopens (from its resume copy when the bundle is gone); a newer
// autosave of it is restored and the document marked unsaved — until the GUI can ask "Restore unsaved changes?".
//
// Every save (SAVE, SAVE AS, CREATE NEW) first calls the before-save hook with the bundle it writes, before the
// project's chunks are taken: what lives beside the project (the PLUGIN tracks' plug-in states,
// app/PluginHost::saveFor) is written and its ids recorded, so the chunks of this save name them. When the hook fails,
// so does the save, with its reason, before the project is written. A failed save into a bundle that was not there
// before removes what the hook wrote into it.
#pragma once

#include "base/Result.h"
#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"
#include "services/store/Autosave.h"
#include "services/store/Resume.h"

#include <filesystem>
#include <functional>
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
    // Before a standby (the POWER key, AUTO STANDBY; app/StandbyHandoff.h): the same writes, made here and each one
    // checked. A failure keeps the project open and unsaved, and the next call writes again (the whole copy).
    base::Result<void> prepareStandby();
    // The before-save hook (empty: none); `bundle` is the file the save writes (for SAVE AS, not yet bundle()). A
    // failure fails the save before the project is written (it would name what is not there), with the hook's reason.
    using BeforeSave = std::function<base::Result<void>(const std::filesystem::path& bundle)>;
    void setBeforeSave(BeforeSave hook) { beforeSave_ = std::move(hook); }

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
    BeforeSave beforeSave_;
    double startedMs_ = 0;
    bool settled_ = false;
};
} // namespace app
