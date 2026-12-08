// What the PROJECT screens need of the project lifecycle (PRJ-001…061, UI-316…319; v1 ui/screens/project/
// ProjectSource.h): list / create / open / save / remove / rename / duplicate, and the name rule (PRJ-004). The
// product implementation lives outside gui (over the project store); the app hands it to the screens through the
// "project" view (ProjectView). Without one the screens get an unavailable source: an empty list, the untitled
// project, every action reporting that project storage is not available. Message thread only. Completions may run
// later or at once; callers handle both.
//
// The lifecycle needs text arguments (project names) and progress callbacks, which a UiCommand cannot carry, so it is
// an interface the domain implements rather than a set of command ids.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace gui::screens
{
struct ProjectEntry
{
    std::string name;
    std::string modified;         // display text ("Today 14:12", "18 Nov 2026")
    std::int64_t modifiedKey = 0; // sort key (seconds), newer = larger
    int scenes = 0;               // scenes with content
    bool external = false;        // on a removable volume (USB badge, PRJ-060)
    std::string location;         // badge text for external entries ("USB" or the volume name)
    std::string path;             // where it is (the source's key: two locations may hold the same name)
    bool foreign = false;         // a reference project (.prj) in a read-only location: OPEN imports it as a copy
    bool v1 = false;              // saved by freesp16 v1 (V1 badge): OPEN imports its stock project again
};

enum class ProjectSort : std::uint8_t
{
    Modified, // newest first (default)
    Name      // A → Z
};
enum class SaveTarget : std::uint8_t
{
    Save,   // the current file (an unsaved project takes `name`)
    SaveAs, // `name` in the projects folder
    SaveTo  // `name` on an external location (SAVE TO USB, PRJ-060)
};

class ProjectSource
{
public:
    virtual ~ProjectSource() = default;
    virtual std::vector<ProjectEntry> list(ProjectSort) = 0;
    virtual const std::string& currentName() const = 0; // a reference: the title band reads it every frame
    virtual bool dirty() const = 0;                     // unsaved changes
    virtual bool hasFile() const = 0;                   // saved at least once (else SAVE asks for a name)
    virtual bool exists(std::string_view name) = 0;
    // exists() where a save to `target` writes (SAVE TO USB: the stick's projects folder).
    virtual bool existsAt(SaveTarget target, std::string_view name)
    {
        return target != SaveTarget::SaveTo && exists(name);
    }
    // SAVE TO USB's places (the USB sticks it can save to), by name; empty: none, `why` says why. The screen asks which
    // one when there are several (chooseUsbTarget, by index), and save(SaveTo) writes to the one chosen.
    virtual std::vector<std::string> usbTargets(std::string& why)
    {
        why = "No USB stick: insert one to save to it";
        return {};
    }
    virtual void chooseUsbTarget(int index) { (void) index; }
    // PRJ-004 (UTF-8 in): empty = valid, else the reason in UI wording.
    virtual std::string validateName(std::string_view utf8) const = 0;
    virtual void create(const std::string& name, std::function<void(bool ok, std::string error)> done) = 0;
    virtual void open(const ProjectEntry&, std::function<void(float)> progress,
                      std::function<void(bool ok, std::string error, std::vector<std::string> missing)> done) = 0;
    virtual void save(SaveTarget, const std::string& name, std::function<void(float)> progress,
                      std::function<void(bool ok, std::string error)> done) = 0;
    virtual bool remove(const ProjectEntry&, std::string& error) = 0;
    virtual bool rename(const ProjectEntry&, const std::string& name, std::string& error) = 0;
    virtual bool duplicate(const ProjectEntry&, std::string& error) = 0;
    // SAVE AS PACKAGE (PRJ-007, manual A p.74): the project with its samples as one stock .tpkg named `name`. `done`
    // gets the message to show (what was written, or why not).
    virtual void savePackage(const std::string& name, std::function<void(bool ok, std::string message)> done)
    {
        (void) name;
        done(false, "SAVE AS PACKAGE is not available yet");
    }
    // EXPORT SCENE / IMPORT SCENE (the PROJECT menu): the current scene as a stock .scn named `name`; the scene files
    // IMPORT SCENE offers; one of them into the current scene (it replaces it). `done` gets the message to show.
    virtual std::string sceneExportName() const { return "SCENE 1"; }
    virtual void exportScene(const std::string& name, std::function<void(bool ok, std::string message)> done)
    {
        (void) name;
        done(false, "EXPORT SCENE is not available yet");
    }
    virtual std::vector<ProjectEntry> scenePacks() { return {}; }
    virtual void importScene(const ProjectEntry& entry, std::function<void(bool ok, std::string message)> done)
    {
        (void) entry;
        done(false, "IMPORT SCENE is not available yet");
    }
    virtual void cancel() {} // a running open (PRJ-051)
    // Once per frame while the screens show a job's Progress: forwards a polled progress to its callback.
    virtual void poll() {}
    // Bumped whenever the project list may have changed (v1: the session revision): the tables re-read it.
    virtual std::uint32_t revision() const { return 0; }
};

// The "project" view: the app's project source (null source = unavailable).
struct ProjectView
{
    ProjectSource* source = nullptr;
};

} // namespace gui::screens

namespace gui
{
class ScreenHost;
}

namespace gui::screens
{
// The view's source, else the unavailable one (null host too).
ProjectSource& projectSource(const ::gui::ScreenHost* host);

// The name a SAVE AS proposes: the current name with its trailing number incremented ("Groove_Sketch_03" →
// "Groove_Sketch_04"), "<name>_2" without one; CREATE NEW proposes "Project_NNN" (the next free number).
std::string nextName(std::string_view name);
std::string newProjectName(ProjectSource&);
} // namespace gui::screens
