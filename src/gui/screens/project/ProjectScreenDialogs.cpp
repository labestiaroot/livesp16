// PROJECT dialogs (PR-B1B headroom split): the save / save-as / save-to-USB / open / create-new / name dialogs and
// their toasts, errors and blocking Progress. The project list is in ProjectScreen.cpp, the project table in
// ProjectScreenInput.cpp, the shared geometry and class declarations in ProjectScreenInternal.h.
#include "gui/screens/project/ProjectScreenInternal.h"

namespace gui::screens
{
namespace project_detail
{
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

void runSave(ScreenHost& shell, SaveTarget target, const std::string& name)
{
    auto live = std::make_shared<Progress*>(shell.showProgress({"SAVING", name, false, {}}));
    projectSource(&shell).save(
        target, name,
        [live](float f)
        {
            if (*live != nullptr)
                (*live)->set(f);
        },
        [&shell, live](bool ok, std::string why)
        {
            if (auto* progress = std::exchange(*live, nullptr); progress != nullptr)
                progress->done();
            ok ? toast(shell, "Saved") : error(shell, std::move(why));
        });
}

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
} // namespace project_detail
} // namespace gui::screens
