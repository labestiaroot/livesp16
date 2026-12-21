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
#include "gui/core/Touch.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Progress.h"
#include "gui/screens/Screens.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace gui::screens
{
namespace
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
constexpr std::size_t kMissingShown = 6; // MISSING SAMPLES lists six names, then "and N more" (≤ 6 body lines)
constexpr const char* kHint = "1\xE2\x80\x93"
                              "64 characters; not / \\ : * ? \" < > |";

void toast(ScreenHost& shell, std::string_view text)
{
    ToastRequest t;
    t.text.assign(text);
    shell.showToast(std::move(t));
}

void message(ScreenHost& shell, glyph::Kind icon, std::string title, std::vector<std::string> lines,
             std::vector<MessageButton> buttons, int defaultButton, std::function<void(int)> onResult)
{
    MessageRequest r;
    r.icon = icon;
    r.title = std::move(title);
    r.lines = std::move(lines);
    r.buttons = std::move(buttons);
    r.defaultButton = defaultButton;
    r.onResult = std::move(onResult);
    shell.showMessage(std::move(r));
}

void error(ScreenHost& shell, std::string text)
{
    message(shell, glyph::Kind::Error, "ERROR", {std::move(text)}, {{"OK", ButtonStyle::Primary}}, -1, {});
}

// Modal status bar (PR-D2 D-15/D-18): rigid surface-2 container with strong border inside floating modal.
void panelTitle(DrawList& dl, const UiContext& ctx, std::string_view title, std::string_view right)
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    dl.fill(kStatusBar, p.surface2, rad);
    dl.stroke(kStatusBar, p.borderStrong, ctx.style.outlineWidth, rad);
    dl.text(kStatusBar.x + 20, kStatusBar.y + kStatusBar.h / 2, Align::Left, TextStyleId::Label, p.text2, title);
    if (! right.empty())
        dl.text(kStatusBar.x + kStatusBar.w - 20, kStatusBar.y + kStatusBar.h / 2, Align::Right, TextStyleId::BodyStrong,
                p.text1, right);
}

// The name dialog of project.md "SAVE AS and name dialogs".
void nameDialog(ScreenHost& shell, std::string title, std::string prompt, std::string text,
                std::vector<MessageButton> buttons, std::function<void(int, std::string)> onResult)
{
    DialogRequest r;
    r.title = std::move(title);
    r.prompt = std::move(prompt);
    r.text = std::move(text);
    r.hint = kHint;
    r.buttons = std::move(buttons);
    r.primary = 1;
    r.cancel = 0;
    r.validate = [h = &shell](std::string_view t) -> std::string { return projectSource(h).validateName(t); };
    r.onResult = [onResult = std::move(onResult)](int button, std::string_view t) { onResult(button, std::string(t)); };
    shell.showDialog(std::move(r));
}

// Runs a save with the blocking Progress and the result Toast (UID-857).
void runSave(ScreenHost& shell, SaveTarget target, const std::string& name)
{
    ProgressRequest pr;
    pr.title = "SAVING";
    pr.detail = name;
    auto* progress = shell.showProgress(std::move(pr));
    auto live = std::make_shared<Progress*>(progress);
    projectSource(&shell).save(
        target, name,
        [live](float f)
        {
            if (*live != nullptr)
                (*live)->set(f);
        },
        [&shell, live](bool ok, std::string why)
        {
            if (*live != nullptr)
                (*live)->done();
            *live = nullptr;
            if (ok)
                toast(shell, "Saved");
            else
                error(shell, std::move(why));
        });
}

// A save to `target` as `name`: asks REPLACE first when that place has a project of that name.
void saveChecked(ScreenHost& shell, SaveTarget target, const std::string& name)
{
    if (projectSource(&shell).existsAt(target, name) &&
        (target == SaveTarget::SaveTo || name != projectSource(&shell).currentName()))
    {
        message(shell, glyph::Kind::Caution, "SAVE AS", {"Replace the existing project " + name + "?"},
                {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Destructive}}, 0,
                [&shell, target, name](int b)
                {
                    if (b == 1)
                        runSave(shell, target, name);
                });
        return;
    }
    runSave(shell, target, name);
}

// SAVE TO USB: no stick says why, one stick saves there, several ask which one first.
void saveToUsb(ScreenHost& shell, const std::string& name)
{
    auto& src = projectSource(&shell);
    std::string why;
    auto places = std::make_shared<std::vector<std::string>>(src.usbTargets(why));
    if (places->empty())
        return error(shell, why);
    if (places->size() == 1)
    {
        src.chooseUsbTarget(0);
        return saveChecked(shell, SaveTarget::SaveTo, name);
    }
    ListRequest r;
    r.title = "SAVE TO";
    for (std::size_t i = 0; i < places->size(); ++i)
        r.items.push_back({.label = (*places)[i], .value = static_cast<int>(i)});
    r.current = 0;
    r.onChoose = [&shell, name, places](int index, const ListItem&) // `places` keeps the labels alive
    {
        projectSource(&shell).chooseUsbTarget(index);
        saveChecked(shell, SaveTarget::SaveTo, name);
    };
    shell.showList(std::move(r));
}

void saveAs(ScreenHost& shell, std::string proposal)
{
    nameDialog(shell, "SAVE AS", "Save current PROJECT as:", std::move(proposal),
               {{"CANCEL", ButtonStyle::Plain}, {"SAVE", ButtonStyle::Primary}, {"SAVE TO USB", ButtonStyle::Plain}},
               [&shell](int button, std::string name)
               {
                   if (button == 2)
                       saveToUsb(shell, name);
                   else if (button == 1)
                       saveChecked(shell, SaveTarget::SaveAs, name);
               });
}

void createNew(ScreenHost& shell)
{
    auto ask = [&shell]
    {
        nameDialog(shell, "CREATE NEW", "Name of the new project:", newProjectName(projectSource(&shell)),
                   {{"CANCEL", ButtonStyle::Plain}, {"CREATE", ButtonStyle::Primary}},
                   [&shell](int button, std::string name)
                   {
                       if (button != 1)
                           return;
                       projectSource(&shell).create(name,
                                                       [&shell](bool ok, std::string why)
                                                       {
                                                           if (! ok)
                                                               error(shell, std::move(why));
                                                           else
                                                               shell.home(); // after CREATE NEW: HOME
                                                       });
                   });
    };
    auto& src = projectSource(&shell);
    if (! src.dirty())
    {
        ask();
        return;
    }
    message(shell, glyph::Kind::Caution, "CREATE NEW",
            {"Create a new project?", "Unsaved changes to " + src.currentName() + " will be lost."},
            {{"CANCEL", ButtonStyle::Plain}, {"OK", ButtonStyle::Primary}}, -1,
            [ask](int b)
            {
                if (b == 1)
                    ask();
            });
}

void save(ScreenHost& shell)
{
    auto& src = projectSource(&shell);
    if (! src.hasFile())
    {
        nameDialog(shell, "SAVE", "Save current PROJECT as:", src.currentName(),
                   {{"CANCEL", ButtonStyle::Plain}, {"SAVE", ButtonStyle::Primary}},
                   [&shell](int button, std::string name)
                   {
                       if (button == 1)
                           runSave(shell, SaveTarget::Save, name);
                   });
        return;
    }
    const std::string name = src.currentName();
    message(shell, glyph::Kind::Info, "SAVE", {"Overwrite " + name + "?"},
            {{"CANCEL", ButtonStyle::Plain}, {"OVERWRITE", ButtonStyle::Primary}}, -1,
            [&shell, name](int b)
            {
                if (b == 1)
                    runSave(shell, SaveTarget::Save, name);
            });
}

void notYet(ScreenHost& shell, std::string_view what)
{
    toast(shell, std::string(what) + " is not available yet");
}

// --- PROJECT (2-column tactile grid inside centered floating modal) -------------------------------------------------
class ProjectList final : public Widget
{
public:
    using Memory = gui::UiSessionMemory::Project;
    Memory& memory() const noexcept { return shell_->state().sessionMemory.project; }

    explicit ProjectList(const BodyArgs& a) noexcept : shell_(a.host) {}
    RectF bounds() const noexcept override { return kModalInner; }
    int focus() const noexcept { return memory().lastRow; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        auto& src = projectSource(shell_);
        src.poll(); // a running save's progress → its Progress popup
        const bool dirty = src.dirty();
        const auto& name = src.currentName();
        summary_.format("%.*s%s", static_cast<int>(name.size()), name.data(), dirty ? " \xC2\xB7 edited" : "");
        panelTitle(dl, ctx, "CURRENT PROJECT", summary_.view());
        for (int i = 0; i < kRowCount; ++i)
        {
            const RectF r = projectCardRect(i);
            const bool focused = i == memory().lastRow;
            const bool destructive = i == 4; // DELETE
            dl.fill(r, focused ? p.surface3 : p.surface2, rad);
            if (focused)
            {
                dl.fill(r, p.accentWeak, rad);
                dl.fill({r.x, r.y, 4.0f, r.h}, destructive ? p.rec : p.accent, rad);
            }
            dl.stroke(r, focused ? (destructive ? p.rec : p.accent) : p.borderStrong,
                      focused ? ctx.style.focusOutlineWidth : ctx.style.outlineWidth, rad);
            dl.text(r.x + 20, r.y + 30, Align::Left, TextStyleId::Title, destructive ? p.rec : p.text1, kRows[i]);
            dl.text(r.x + 20, r.y + 58, Align::Left, TextStyleId::Caption, p.text2, kRowHints[i]);
            dl.text(r.right() - 20, r.y + r.h * 0.5f, Align::Right, TextStyleId::Title,
                    focused ? p.accent : p.text3, "\xE2\x80\xBA");
        }
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr)
            return false;
        auto& row = memory().lastRow;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            row = std::clamp(row + e.value, 0, kRowCount - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            run(row);
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            const float x = touch::x(e), y = touch::y(e);
            for (int i = 0; i < kRowCount; ++i)
                if (contains(projectCardRect(i), x, y))
                {
                    row = i;
                    run(i);
                    return true;
                }
            return false;
        }
        return false;
    }

    void run(int row)
    {
        auto& shell = *shell_;
        memory().lastRow = row;
        switch (row)
        {
        case 0:
            createNew(shell);
            break;
        case 1:
            shell.open("project.open");
            break;
        case 2:
            save(shell);
            break;
        case 3:
            saveAs(shell, nextName(projectSource(shell_).currentName()));
            break;
        case 4:
            shell.open("project.delete");
            break;
        case 5:
            nameDialog(shell, "SAVE AS PACKAGE",
                       "Save current PROJECT as a package:", projectSource(shell_).currentName(),
                       {{"CANCEL", ButtonStyle::Plain}, {"SAVE PACKAGE", ButtonStyle::Primary}},
                       [&shell](int b, std::string name)
                       {
                           if (b != 1)
                               return;
                           auto& source = projectSource(&shell);
                           if (auto why = source.validateName(name); ! why.empty())
                               return toast(shell, why);
                           source.savePackage(name, [&shell](bool, std::string text) { toast(shell, text); });
                       });
            break;
        case 6:
            if (! shell.open("project.renderAudio"))
                notYet(shell, "RENDER AUDIO");
            break;
        case 7:
            nameDialog(shell, "EXPORT SCENE", "Save current SCENE as:", projectSource(shell_).sceneExportName(),
                       {{"CANCEL", ButtonStyle::Plain}, {"EXPORT", ButtonStyle::Primary}},
                       [&shell](int b, std::string name)
                       {
                           if (b != 1)
                               return;
                           auto& source = projectSource(&shell);
                           if (auto why = source.validateName(name); ! why.empty())
                               return toast(shell, why);
                           source.exportScene(name, [&shell](bool, std::string text) { toast(shell, text); });
                       });
            break;
        case 8:
            shell.open("project.importScene");
            break;
        default: // every row has its case above
            break;
        }
    }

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
    ProjectTable(const BodyArgs& a, bool deleting, bool importing = false)
        : shell_(a.host), deleting_(deleting), importing_(importing)
    {
        refresh();
    }
    RectF bounds() const noexcept override { return kModalInner; }

    void refresh()
    {
        rows_ = importing_ ? projectSource(shell_).scenePacks() : projectSource(shell_).list(memory().sort);
        if (deleting_) // reference projects (INTERNAL / USB .prj) are read-only: never offered for deletion
            rows_.erase(std::remove_if(rows_.begin(), rows_.end(), [](const ProjectEntry& r) { return r.foreign; }),
                        rows_.end());
        current_ = projectSource(shell_).currentName();
        focus_ = std::clamp(focus_, 0, std::max(0, static_cast<int>(rows_.size()) - 1));
        if (deleting_)
            skipDisabled(1);
        seen_ = projectSource(shell_).revision();
    }
    int focus() const noexcept { return focus_; }
    const std::vector<ProjectEntry>& rows() const noexcept { return rows_; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        projectSource(shell_).poll(); // a running load's progress → its Progress popup
        const bool byName = memory().sort == ProjectSort::Name;
        summary_.format("%d %s%s \xC2\xB7 sorted by %s \xE2\x8C\x84", static_cast<int>(rows_.size()),
                        importing_ ? "scene file" : "project", rows_.size() == 1 ? "" : "s", byName ? "name" : "date");
        panelTitle(dl, ctx, importing_ ? "IMPORT SCENE" : (deleting_ ? "DELETE PROJECT" : "OPEN PROJECT"),
                   summary_.view());
        dl.fill(kTableHeader, p.surface3, rad);
        dl.stroke(kTableHeader, p.borderStrong, 1.0f, rad);
        const float hdrCy = kTableHeader.y + kTableHeader.h * 0.5f;
        dl.text(132, hdrCy, Align::Left, TextStyleId::Caption, byName ? p.text1 : p.text2,
                byName ? "NAME \xE2\x8C\x84" : "NAME");
        dl.text(684, hdrCy, Align::Left, TextStyleId::Caption, byName ? p.text2 : p.text1,
                byName ? "MODIFIED" : "MODIFIED \xE2\x8C\x84");
        dl.text(900, hdrCy, Align::Left, TextStyleId::Caption, p.text2, "SCENES");
        dl.text(1024, hdrCy, Align::Left, TextStyleId::Caption, p.text2, "LOCATION");
        if (rows_.empty())
        {
            dl.text(kModalInner.x + kModalInner.w * 0.5f, 440, Align::Centre, TextStyleId::Body, p.text3,
                    importing_ ? "No scene files yet. EXPORT SCENE makes one."
                    : deleting_ ? "No projects yet. CREATE NEW makes one."
                                : "No projects here, on the internal disk or a USB stick. CREATE NEW makes one.");
            return;
        }
        for (int i = first_; i < static_cast<int>(rows_.size()) && i < first_ + kVisible; ++i)
        {
            const auto& r = rows_[static_cast<std::size_t>(i)];
            const float y = kTableRowY0 + kRowH * static_cast<float>(i - first_);
            const bool focused = i == focus_;
            const bool open = r.name == current_ && ! r.foreign;
            const bool disabled = deleting_ && open;
            dl.fill({kModalInner.x, y, kModalInner.w - 12, kRowH}, (i - first_) % 2 == 0 ? p.surface2 : p.surface1);
            if (focused)
            {
                dl.fill({kModalInner.x, y, kModalInner.w - 12, kRowH}, p.accentWeak);
                dl.fill({kModalInner.x, y, 3, kRowH}, p.accent);
            }
            const float cy = y + kRowH / 2;
            const auto style = focused ? TextStyleId::BodyStrong : TextStyleId::Body;
            dl.text(132, cy, Align::Left, style, disabled ? p.text3 : (open ? p.accent : p.text1), r.name);
            if (open)
            {
                const float w = ctx.measure ? ctx.measure(style, r.name) : 9.0f * static_cast<float>(r.name.size());
                dl.text(132 + w + 16, cy, Align::Left, TextStyleId::Body, disabled ? p.text3 : p.accent,
                        "\xE2\x9C\x93 open");
            }
            dl.text(684, cy, Align::Left, TextStyleId::Body, disabled ? p.text3 : p.text2, r.modified);
            scenes_.format("%d", r.scenes);
            dl.text(900, cy, Align::Left, TextStyleId::Body, disabled ? p.text3 : p.text2, scenes_.view());
            if (r.external || r.v1)
            {
                const std::string_view badge =
                    r.location.empty() ? std::string_view("USB") : std::string_view(r.location);
                const float w = std::max(48.0f, (ctx.measure ? ctx.measure(TextStyleId::Caption, badge) : 24.0f) + 16);
                dl.fill({1024, y + 11, w, 22}, p.surface3, rad);
                dl.text(1024 + w / 2, y + 23, Align::Centre, TextStyleId::Caption, p.text1, badge);
            }
            else
                dl.text(1024, cy, Align::Left, TextStyleId::Body, p.text3, "Internal");
        }
        // Scrollbar inside modal right edge.
        const float trackH = kRowH * static_cast<float>(kVisible) - 8.0f;
        const float frac = std::min(1.0f, static_cast<float>(kVisible) / static_cast<float>(rows_.size()));
        const float start = rows_.size() > static_cast<std::size_t>(kVisible)
                                ? static_cast<float>(first_) / static_cast<float>(rows_.size())
                                : 0.0f;
        dl.fill({kModalInner.right() - 8, kTableRowY0 + 4 + trackH * start, 4, std::max(16.0f, trackH * frac)},
                p.borderStrong, 2);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr)
            return false;
        if (projectSource(shell_).revision() != seen_)
            refresh();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            move(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            shell_->state().shift && ! importing_ ? actions(focus_) : run(focus_);
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            const float x = touch::x(e), y = touch::y(e);
            if (contains(kTableHeader, x, y)) // header: NAME / MODIFIED sort (PRJ-005)
            {
                if (x < 890)
                    memory().sort = x < 670 ? ProjectSort::Name : ProjectSort::Modified;
                refresh();
                return true;
            }
            if (! std::isfinite(y) || y < kTableRowY0)
                return false;
            const double row = std::floor(static_cast<double>(y - kTableRowY0) / static_cast<double>(kRowH));
            if (! std::isfinite(row) || row < 0.0 || row >= static_cast<double>(kVisible))
                return false;
            const int i = first_ + static_cast<int>(row);
            if (i < 0 || i < first_ || i >= static_cast<int>(rows_.size()) || i >= first_ + kVisible)
                return false;
            if (i == focus_)
                run(i);
            else
                focus_ = i;
            return true;
        }
        return false;
    }

private:
    bool disabled(int i) const
    {
        return deleting_ && i >= 0 && i < static_cast<int>(rows_.size()) &&
               rows_[static_cast<std::size_t>(i)].name == current_ && ! rows_[static_cast<std::size_t>(i)].foreign;
    }
    void skipDisabled(int dir)
    {
        const int n = static_cast<int>(rows_.size());
        for (int k = 0; k < n && disabled(focus_); ++k)
            focus_ = std::clamp(focus_ + dir, 0, n - 1);
    }
    void move(int d)
    {
        const int n = static_cast<int>(rows_.size());
        if (n == 0)
            return;
        focus_ = std::clamp(focus_ + d, 0, n - 1);
        if (disabled(focus_))
        {
            skipDisabled(d > 0 ? 1 : -1);
            if (disabled(focus_))
                skipDisabled(d > 0 ? -1 : 1);
        }
        // Keep one row of context around the focus (UID-170).
        if (focus_ < first_ + 1)
            first_ = std::max(0, focus_ - 1);
        if (focus_ > first_ + kVisible - 2)
            first_ = std::min(std::max(0, n - kVisible), focus_ - kVisible + 2);
    }

    void run(int i)
    {
        if (rows_.empty()) // a push on an empty list says so (it did nothing before)
        {
            toast(*shell_, importing_ ? "No scene file to import"
                           : deleting_ ? "No project to delete" : "No project to open");
            return;
        }
        if (i < 0 || i >= static_cast<int>(rows_.size()) || disabled(i))
            return;
        const auto entry = rows_[static_cast<std::size_t>(i)];
        if (importing_)
            askImport(entry);
        else if (deleting_)
            askDelete(entry);
        else
            askOpen(entry);
    }

    // IMPORT SCENE: the file replaces the current scene (one undo step).
    void askImport(const ProjectEntry& entry)
    {
        auto& shell = *shell_;
        message(shell, glyph::Kind::Caution, "IMPORT SCENE",
                {"Import " + entry.name + " into the current SCENE?", "It replaces the scene (UNDO brings it back)."},
                {{"CANCEL", ButtonStyle::Plain}, {"IMPORT", ButtonStyle::Primary}}, -1,
                [&shell, entry](int b)
                {
                    if (b == 1)
                        projectSource(&shell).importScene(entry, [&shell](bool, std::string text) { toast(shell, text); });
                });
    }

    void askOpen(const ProjectEntry& entry)
    {
        auto& shell = *shell_;
        auto& src = projectSource(shell_);
        std::vector<std::string> lines;
        if (entry.v1)
            lines = {entry.name + " was saved by freesp16 v1.", "Import its stock project again as a new project?",
                     "Changes made in v1 are not carried over."};
        else
            lines = {entry.foreign ? "Import " + entry.name + " from " + entry.location + " as a new project?"
                                   : "Open " + entry.name + "?"};
        if (src.dirty())
            lines.push_back("Unsaved changes to " + src.currentName() + " will be lost.");
        message(shell, src.dirty() ? glyph::Kind::Caution : glyph::Kind::Info, "OPEN", std::move(lines),
                {{"CANCEL", ButtonStyle::Plain}, {"OPEN", ButtonStyle::Primary}}, -1,
                [&shell, entry](int b)
                {
                    if (b != 1)
                        return;
                    ProgressRequest pr;
                    pr.title = "LOADING";
                    pr.detail = entry.name;
                    pr.cancellable = true;
                    pr.onCancel = [&shell] { projectSource(&shell).cancel(); };
                    auto live = std::make_shared<Progress*>(shell.showProgress(std::move(pr)));
                    projectSource(&shell).open(
                        entry,
                        [live](float f)
                        {
                            if (*live != nullptr)
                                (*live)->set(f);
                        },
                        [&shell, live](bool ok, std::string why, std::vector<std::string> missing)
                        {
                            if (*live != nullptr)
                                (*live)->done();
                            *live = nullptr;
                            if (! ok)
                            {
                                error(shell, std::move(why));
                                return;
                            }
                            shell.home(); // the saved screen is restored by the project session's Resume (PRJ-023)
                            if (! missing.empty())
                            {
                                std::vector<std::string> names;
                                for (std::size_t k = 0; k < missing.size() && k < kMissingShown; ++k)
                                    names.push_back(missing[k]);
                                if (missing.size() > kMissingShown)
                                    names.push_back("and " + std::to_string(missing.size() - kMissingShown) + " more");
                                message(shell, glyph::Kind::Caution, "MISSING SAMPLES", std::move(names),
                                        {{"OK", ButtonStyle::Primary}}, -1, {});
                            }
                        });
                });
    }

    void askDelete(const ProjectEntry& entry)
    {
        auto& shell = *shell_;
        message(shell, glyph::Kind::Caution, "DELETE", {"Move " + entry.name + " to the Trash?"},
                {{"CANCEL", ButtonStyle::Plain}, {"DELETE", ButtonStyle::Destructive}}, 0,
                [this, entry](int b)
                {
                    if (b != 1)
                        return;
                    std::string why;
                    if (! projectSource(shell_).remove(entry, why))
                        error(*shell_, why);
                    else
                        toast(*shell_, entry.name + " moved to the Trash");
                    refresh();
                });
    }

    void actions(int i)
    {
        if (i < 0 || i >= static_cast<int>(rows_.size()))
            return;
        const auto entry = rows_[static_cast<std::size_t>(i)];
        ListRequest r;
        r.title = "PROJECT";
        const bool writable = ! entry.foreign; // a reference project (INTERNAL / USB .prj) is read-only
        r.items = {{"OPEN", {}, {}, 0},
                   {"RENAME\xE2\x80\xA6", {}, {}, 1, writable},
                   {"DUPLICATE", {}, {}, 2, writable},
                   {"DELETE\xE2\x80\xA6", {}, {}, 3, writable && entry.name != current_}};
        r.onChoose = [this, entry](int, const ListItem& item)
        {
            auto& shell = *shell_;
            std::string why;
            switch (item.value)
            {
            case 0:
                askOpen(entry);
                break;
            case 1:
                nameDialog(shell, "RENAME", "New name of " + entry.name + ":", entry.name,
                           {{"CANCEL", ButtonStyle::Plain}, {"RENAME", ButtonStyle::Primary}},
                           [this, entry](int b, std::string name)
                           {
                               std::string e;
                               if (b == 1 && ! projectSource(shell_).rename(entry, name, e))
                                   error(*shell_, e);
                               refresh();
                           });
                break;
            case 2:
                if (! projectSource(shell_).duplicate(entry, why))
                    error(shell, why);
                refresh();
                break;
            default:
                askDelete(entry);
                break;
            }
        };
        shell_->showList(std::move(r));
    }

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

std::unique_ptr<Widget> makeProjectList(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<ProjectList>(a);
}
std::unique_ptr<Widget> makeProjectTable(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<ProjectTable>(a, s.id == "project.delete", s.id == "project.importScene");
}
} // namespace

void registerProject(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ProjectList", &makeProjectList);
    bodies.add("ProjectTable", &makeProjectTable);
    screens.add(ScreenSpec {.id = "project",
                            .title = "PROJECT",
                            .parent = "home",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "ProjectList",
                            .strip = {"PROJECT", {}, 0},
                            .modal = true});
    screens.add(ScreenSpec {.id = "project.open",
                            .title = "OPEN PROJECT",
                            .parent = "project",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "ProjectTable",
                            .strip = {"OPEN PROJECT", {}, 0},
                            .modal = true});
    screens.add(ScreenSpec {.id = "project.delete",
                            .title = "DELETE PROJECT",
                            .parent = "project",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "ProjectTable",
                            .strip = {"DELETE PROJECT", {}, 0},
                            .modal = true});
    screens.add(ScreenSpec {.id = "project.importScene",
                            .title = "IMPORT SCENE",
                            .parent = "project",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "ProjectTable",
                            .strip = {"IMPORT SCENE", {}, 0},
                            .modal = true});
    // RENDER AUDIO (project.renderAudio): gui/screens/render/RenderScreen.cpp.
}
} // namespace gui::screens
