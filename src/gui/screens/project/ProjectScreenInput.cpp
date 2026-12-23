// PROJECT table (PR-B1B headroom split): ProjectTable's navigation, sorting, scrolling, open / import / delete /
// actions flows. The project list is in ProjectScreen.cpp, the dialogs in ProjectScreenDialogs.cpp, the shared
// geometry and class declarations in ProjectScreenInternal.h.
#include "gui/screens/project/ProjectScreenInternal.h"

namespace gui::screens
{
namespace project_detail
{
ProjectTable::ProjectTable(const BodyArgs& a, bool deleting, bool importing)
    : shell_(a.host), deleting_(deleting), importing_(importing)
{
    refresh();
}

void ProjectTable::refresh()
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

void ProjectTable::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    projectSource(shell_).poll(); // a running load's progress → its Progress popup
    const bool byName = memory().sort == ProjectSort::Name;
    summary_.format("%d %s%s \xC2\xB7 sorted by %s \xE2\x8C\x84", static_cast<int>(rows_.size()),
                    importing_ ? "scene file" : "project", rows_.size() == 1 ? "" : "s", byName ? "name" : "date");
    panelTitle(dl, ctx, importing_ ? "IMPORT SCENE" : (deleting_ ? "DELETE PROJECT" : "OPEN PROJECT"), summary_.view());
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
                importing_  ? "No scene files yet. EXPORT SCENE makes one."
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
            const std::string_view badge = r.location.empty() ? std::string_view("USB") : std::string_view(r.location);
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

bool ProjectTable::handle(const hal::ControlEvent& e, UiContext&)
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
    if (touch::isTouch(e))
    {
        const float x = touch::x(e), y = touch::y(e);
        if (! std::isfinite(x) || ! std::isfinite(y))
            return false;
        if (e.value == touch::kDown)
        {
            if (contains(kTableHeader, x, y)) // header: NAME / MODIFIED sort (PRJ-005)
            {
                touchScroll_.cancel();
                touchRow_ = -1;
                if (x < 890)
                    memory().sort = x < 670 ? ProjectSort::Name : ProjectSort::Modified;
                refresh();
                return true;
            }
            if (y < kTableRowY0)
                return false;
            const double row = std::floor(static_cast<double>(y - kTableRowY0) / static_cast<double>(kRowH));
            if (! std::isfinite(row) || row < 0.0 || row >= static_cast<double>(kVisible))
                return false;
            const int i = first_ + static_cast<int>(row);
            if (i < 0 || i < first_ || i >= static_cast<int>(rows_.size()) || i >= first_ + kVisible)
                return false;
            touchScroll_.begin(y, kRowH);
            touchRow_ = i;
            return true;
        }
        if (e.value == touch::kDrag)
        {
            if (! touchScroll_.active())
                return false;
            const auto sr = touchScroll_.move(y, shell_->state().shift);
            if (sr.dragging && sr.deltaRows != 0)
            {
                const int maxFirst = std::max(0, static_cast<int>(rows_.size()) - kVisible);
                first_ = std::clamp(first_ + sr.deltaRows, 0, maxFirst);
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            if (! touchScroll_.active())
                return false;
            const auto sr = touchScroll_.end();
            const int i = touchRow_;
            touchRow_ = -1;
            if (sr.wasCleanTap && i >= 0 && i < static_cast<int>(rows_.size()))
            {
                if (i == focus_)
                    run(i);
                else
                    focus_ = i;
            }
            return true;
        }
    }
    return false;
}

bool ProjectTable::disabled(int i) const
{
    return deleting_ && i >= 0 && i < static_cast<int>(rows_.size()) &&
           rows_[static_cast<std::size_t>(i)].name == current_ && ! rows_[static_cast<std::size_t>(i)].foreign;
}

void ProjectTable::skipDisabled(int dir)
{
    const int n = static_cast<int>(rows_.size());
    for (int k = 0; k < n && disabled(focus_); ++k)
        focus_ = std::clamp(focus_ + dir, 0, n - 1);
}

void ProjectTable::move(int d)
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

void ProjectTable::run(int i)
{
    if (rows_.empty()) // a push on an empty list says so (it did nothing before)
    {
        toast(*shell_, importing_  ? "No scene file to import"
                       : deleting_ ? "No project to delete"
                                   : "No project to open");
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

void ProjectTable::askImport(const ProjectEntry& entry)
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

void ProjectTable::askOpen(const ProjectEntry& entry)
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
                auto live = std::make_shared<Progress*>(nullptr);
                auto onCancel = [&shell, live]
                {
                    *live = nullptr;
                    projectSource(&shell).cancel();
                };
                *live = shell.showProgress({"LOADING", entry.name, true, std::move(onCancel)});
                projectSource(&shell).open(
                    entry,
                    [live](float f)
                    {
                        if (*live != nullptr)
                            (*live)->set(f);
                    },
                    [&shell, live](bool ok, std::string why, std::vector<std::string> missing)
                    {
                        if (auto* progress = std::exchange(*live, nullptr); progress != nullptr)
                            progress->done();
                        if (! ok)
                            return error(shell, std::move(why));
                        shell.home(); // the saved screen is restored by the project session's Resume (PRJ-023)
                        if (! missing.empty())
                        {
                            const std::size_t shown =
                                missing.size() > kMissingMaxLines ? kMissingMaxLines - 1 : missing.size();
                            std::vector<std::string> names(missing.begin(),
                                                           missing.begin() + static_cast<std::ptrdiff_t>(shown));
                            if (missing.size() > shown)
                                names.push_back("and " + std::to_string(missing.size() - shown) + " more");
                            message(shell, glyph::Kind::Caution, "MISSING SAMPLES", std::move(names),
                                    {{"OK", ButtonStyle::Primary}}, -1, {});
                        }
                    });
            });
}

void ProjectTable::askDelete(const ProjectEntry& entry)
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

void ProjectTable::actions(int i)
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
} // namespace project_detail
} // namespace gui::screens
