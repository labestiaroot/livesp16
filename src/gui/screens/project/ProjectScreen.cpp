// PROJECT list (PR-B1B headroom split): ProjectList's build / handle / row dispatch, the body factories and the
// screen registration. The dialogs live in ProjectScreenDialogs.cpp, the project table in ProjectScreenInput.cpp,
// the shared geometry and class declarations in ProjectScreenInternal.h.
#include "gui/screens/project/ProjectScreenInternal.h"

namespace gui::screens
{
namespace project_detail
{
void ProjectList::build(DrawList& dl, const UiContext& ctx) const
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
        dl.text(r.right() - 20, r.y + r.h * 0.5f, Align::Right, TextStyleId::Title, focused ? p.accent : p.text3,
                "\xE2\x80\xBA");
    }
}

bool ProjectList::handle(const hal::ControlEvent& e, UiContext&)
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
    if (touch::isTouch(e))
    {
        const float x = touch::x(e), y = touch::y(e);
        if (! std::isfinite(x) || ! std::isfinite(y))
            return false;
        if (e.value == touch::kDown)
        {
            for (int i = 0; i < kRowCount; ++i)
                if (contains(projectCardRect(i), x, y))
                {
                    touchScroll_.begin(y, 96.0f);
                    touchCard_ = i;
                    return true;
                }
            touchScroll_.cancel();
            touchCard_ = -1;
            return false;
        }
        if (e.value == touch::kDrag)
        {
            if (! touchScroll_.active())
                return false;
            touchScroll_.move(y, shell_->state().shift);
            return true;
        }
        if (e.value == touch::kUp)
        {
            if (! touchScroll_.active())
                return false;
            const auto sr = touchScroll_.end();
            const int card = touchCard_;
            touchCard_ = -1;
            if (sr.wasCleanTap && card >= 0 && card < kRowCount)
            {
                row = card;
                run(card);
            }
            return true;
        }
    }
    return false;
}

void ProjectList::run(int row)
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
        nameDialog(shell, "SAVE AS PACKAGE", "Save current PROJECT as a package:", projectSource(shell_).currentName(),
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
} // namespace project_detail

std::unique_ptr<Widget> makeProjectList(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<project_detail::ProjectList>(a);
}
std::unique_ptr<Widget> makeProjectTable(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<project_detail::ProjectTable>(a, s.id == "project.delete", s.id == "project.importScene");
}

void registerProject(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ProjectList", &makeProjectList);
    bodies.add("ProjectTable", &makeProjectTable);
    screens.add(ScreenSpec{.id = "project",
                           .title = "PROJECT",
                           .parent = "home",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "ProjectList",
                           .strip = {"PROJECT", {}, 0},
                           .modal = true});
    screens.add(ScreenSpec{.id = "project.open",
                           .title = "OPEN PROJECT",
                           .parent = "project",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "ProjectTable",
                           .strip = {"OPEN PROJECT", {}, 0},
                           .modal = true});
    screens.add(ScreenSpec{.id = "project.delete",
                           .title = "DELETE PROJECT",
                           .parent = "project",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "ProjectTable",
                           .strip = {"DELETE PROJECT", {}, 0},
                           .modal = true});
    screens.add(ScreenSpec{.id = "project.importScene",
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
