#pragma once

// Shared internals of the PROJECT screens (PR-B1B headroom split, the PR-F4 pattern of DeviceMatrixScreen /
// SceneManagerScreen): ProjectScreen.cpp holds the project list and the registration, ProjectScreenDialogs.cpp the
// save / open / delete / name dialogs, ProjectScreenInput.cpp the project table. One screen family, unchanged pixels
// and behaviour.
//
// PROJECT, OPEN PROJECT, DELETE PROJECT, the name dialogs and RENDER AUDIO (07-ui-design/screens/project.md;
// UI-316…319, UID-850…862). PROJECT is a full-width list under a title band (the open project's name and `· edited`
// while dirty, UID-862) in the order CREATE NEW, OPEN, SAVE, SAVE AS, DELETE, SAVE AS PACKAGE, RENDER AUDIO, then the
// Sixteen rows EXPORT SCENE, IMPORT SCENE (UID-850); slot A shows BACK on every page under PROJECT (the shell does it
// for the path through `project`, UID-851).
//   - Rotary turn moves the focus, push runs the row; a tap focuses and a tap on the focused row runs it (UI-341).
//     Default focus: the last row used in this session.
//   - Name entry is the shell's Dialog (864 × 320 + SoftwareKeyboard over the strip, UID-854) with a live
//     validateProjectName (PRJ-004; primary + DONE disabled while invalid, UID-855): SAVE (first save), SAVE AS
//     (CANCEL · SAVE · SAVE TO USB), CREATE NEW (warns first when dirty, UID-856), SAVE AS PACKAGE, RENAME.
//   - SAVE of a saved project asks OVERWRITE?, then a blocking Progress and a Toast; the list stays (UID-857). SAVE AS
//     onto an existing name asks REPLACE (destructive).
//   - OPEN PROJECT / DELETE PROJECT: a table NAME · MODIFIED · SCENES · LOCATION (USB badge for external projects, the
//     open project in accent with `✓ open`; a tap on NAME or MODIFIED sorts, UID-853); push asks first (OPEN:
//     "Open …?" + unsaved warning; DELETE: destructive, the open project disabled); SHIFT + push opens the project
//     actions list OPEN · RENAME… · DUPLICATE · DELETE… (UID-861; SHOW IN FINDER is host-only, not listed here).
//   - RENDER AUDIO (UID-858…860) is ui/screens/render/ (wired to the offline render service).
// The lifecycle calls go through ProjectSource (ProjectSource.h), which the app hands over in the "project" view; the
// snapshot tests have none (the unavailable source: the untitled project, empty lists).

#include "gui/screens/project/ProjectSource.h"

#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Progress.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gui::screens
{
namespace project_detail
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

// PR-D2 D-15: Project screens as centered floating modals (0 knobs -> KnobStrip collapses -> L::modalPanel {88,64,1104,640},
// inner {104,136,1072,552}). Clean 2-column tactile grid for `project` + modal table for open/delete/importScene.
constexpr RectF kModalInner {104, 136, 1072, 552};
constexpr RectF kStatusBar {104, 136, 1072, 48};
constexpr RectF kTableHeader {104, 188, 1072, 40};
constexpr float kTableRowY0 = 228.0f, kRowH = 44.0f;
constexpr RectF projectCardRect(int i) noexcept
{
    const int col = i < 5 ? 0 : 1;
    const int row = i < 5 ? i : (i - 5);
    return {104.0f + 544.0f * static_cast<float>(col), 200.0f + 96.0f * static_cast<float>(row), 528.0f, 84.0f};
}
static_assert(L::onGrid(kModalInner) && L::onGrid(kStatusBar) && L::onGrid(kTableHeader));
static_assert(L::onGrid(projectCardRect(0)) && L::onGrid(projectCardRect(4)) && L::onGrid(projectCardRect(5)) &&
              L::onGrid(projectCardRect(8)));

constexpr std::string_view kRows[] = {"CREATE NEW",      "OPEN",         "SAVE",         "SAVE AS",     "DELETE",
                                      "SAVE AS PACKAGE", "RENDER AUDIO", "EXPORT SCENE", "IMPORT SCENE"};
constexpr std::string_view kRowHints[] = {"Start an empty project",
                                          "Load from internal or USB",
                                          "Overwrite current project",
                                          "Save a copy or to USB",
                                          "Move a project to Trash",
                                          "Bundle project + samples",
                                          "Export racks & track stems",
                                          "Save active scene (.scn)",
                                          "Load scene file (.scn)"};
constexpr int kRowCount = 9;
constexpr std::size_t kMissingMaxLines = 6; // Message::kMaxLines: <= 6 names verbatim; > 6 shows 5 names + "and N more"
constexpr const char* kHint = "1\xE2\x80\x93"
                             "64 characters; not / \\ : * ? \" < > |";

void toast(ScreenHost& shell, std::string_view text);
void message(ScreenHost& shell, glyph::Kind icon, std::string title, std::vector<std::string> lines,
             std::vector<MessageButton> buttons, int defaultButton, std::function<void(int)> onResult);
void error(ScreenHost& shell, std::string text);
// Modal status bar (PR-D2 D-15/D-18): rigid surface-2 container with strong border inside floating modal.
void panelTitle(DrawList& dl, const UiContext& ctx, std::string_view title, std::string_view right);
// The name dialog of project.md "SAVE AS and name dialogs".
void nameDialog(ScreenHost& shell, std::string title, std::string prompt, std::string text,
                std::vector<MessageButton> buttons, std::function<void(int, std::string)> onResult);
// Runs a save with the blocking Progress and the result Toast (UID-857).
void runSave(ScreenHost& shell, SaveTarget target, const std::string& name);
// A save to `target` as `name`: asks REPLACE first when that place has a project of that name.
void saveChecked(ScreenHost& shell, SaveTarget target, const std::string& name);
// SAVE TO USB: no stick says why, one stick saves there, several ask which one first.
void saveToUsb(ScreenHost& shell, const std::string& name);
void saveAs(ScreenHost& shell, std::string proposal);
void createNew(ScreenHost& shell);
void save(ScreenHost& shell);
void notYet(ScreenHost& shell, std::string_view what);

// --- PROJECT (2-column tactile grid inside centered floating modal) -------------------------------------------------
class ProjectList final : public Widget
{
public:
    using Memory = gui::UiSessionMemory::Project;
    Memory& memory() const noexcept { return shell_->state().sessionMemory.project; }

    explicit ProjectList(const BodyArgs& a) noexcept : shell_(a.host) {}
    RectF bounds() const noexcept override { return kModalInner; }
    int focus() const noexcept { return memory().lastRow; }

    void build(DrawList& dl, const UiContext& ctx) const override;
    bool handle(const hal::ControlEvent& e, UiContext&) override;
    void run(int row);

private:
    ScreenHost* shell_;
    mutable FixedText<96> summary_;
};

// --- OPEN PROJECT / DELETE PROJECT -----------------------------------------------------------------------------------
class ProjectTable final : public Widget
{
public:
    using Memory = gui::UiSessionMemory::Project;
    Memory& memory() const noexcept { return shell_->state().sessionMemory.project; }

    static constexpr int kVisible = 10;
    // `importing`: IMPORT SCENE's chooser of scene files (.scn) instead of the projects.
    ProjectTable(const BodyArgs& a, bool deleting, bool importing = false);
    RectF bounds() const noexcept override { return kModalInner; }

    void refresh();
    int focus() const noexcept { return focus_; }
    const std::vector<ProjectEntry>& rows() const noexcept { return rows_; }

    void build(DrawList& dl, const UiContext& ctx) const override;
    bool handle(const hal::ControlEvent& e, UiContext&) override;

private:
    bool disabled(int i) const;
    void skipDisabled(int dir);
    void move(int d);
    void run(int i);
    // IMPORT SCENE: the file replaces the current scene (one undo step).
    void askImport(const ProjectEntry& entry);
    void askOpen(const ProjectEntry& entry);
    void askDelete(const ProjectEntry& entry);
    void actions(int i);

    ScreenHost* shell_;
    bool deleting_;
    bool importing_;
    std::vector<ProjectEntry> rows_;
    std::string current_;
    int focus_ = 0, first_ = 0;
    std::uint32_t seen_ = 0;
    mutable FixedText<64> summary_;
    mutable FixedText<8> scenes_;
};
} // namespace project_detail
} // namespace gui::screens
