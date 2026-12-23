#include "gui/widgets/PresetBrowser.h"

#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Scrollbar.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
using Saved = PresetSource::Saved;

constexpr float kListX = 24, kListY = 72, kListW = 752, kListH = 536; // in the popup
constexpr float kSideX = 800, kSideW = 360, kCardH = 176, kButtonH = 56, kButtonGap = 12;
// The buttons under the card end on the list's bottom edge.
constexpr float kButtonsY = kListH - 5 * kButtonH - 4 * kButtonGap; // from the list's top
static_assert(kButtonsY > kCardH);
constexpr std::string_view kEllipsis = "\xE2\x80\xA6"; // …
constexpr std::string_view kDot = " \xC2\xB7 ";        // ·

std::string_view groupOf(PresetKind k) noexcept
{
    return k == PresetKind::User ? std::string_view("USER") : std::string_view("FACTORY");
}

std::string_view originOf(PresetKind k) noexcept
{
    switch (k)
    {
    case PresetKind::User:
        return "USER";
    case PresetKind::Factory:
        return "FACTORY";
    case PresetKind::Init:
        return "INIT";
    }
    return {};
}

std::string_view labelOf(PresetBrowser::Action a) noexcept
{
    switch (a)
    {
    case PresetBrowser::Action::Load:
        return "LOAD";
    case PresetBrowser::Action::Save:
        return "SAVE";
    case PresetBrowser::Action::SaveAs:
        return "SAVE AS\xE2\x80\xA6";
    case PresetBrowser::Action::Rename:
        return "RENAME\xE2\x80\xA6";
    case PresetBrowser::Action::Delete:
        return "DELETE\xE2\x80\xA6";
    case PresetBrowser::Action::Count:
        break;
    }
    return {};
}

void showToast(ScreenHost* h, std::string text)
{
    if (h == nullptr || text.empty())
        return;
    ToastRequest t;
    t.text = std::move(text);
    h->showToast(std::move(t));
}
} // namespace

std::string presetCaption(const PresetInfo& i)
{
    return i.target.empty() ? std::string("PRESET") : "PRESET" + std::string(kDot) + i.target;
}

std::string presetDisplayName(const PresetInfo& i)
{
    if (i.name.empty())
        return i.modified ? "No preset *" : "No preset";
    return i.modified ? i.name + " *" : i.name;
}

PresetBrowser::PresetBrowser(PresetSource* source)
    : PopupWidget(PopupSpec::Kind::Grid), source_(source), alive_(std::make_shared<bool>(true))
{
    refresh();
    // Open on the preset the slot names (UID-902), else the first preset.
    int pick = -1;
    for (std::size_t i = 0; i < items_.size() && pick < 0; ++i)
        if (items_[i].current)
            pick = static_cast<int>(i);
    select(pick >= 0 ? pick : 0);
}

PresetBrowser::~PresetBrowser()
{
    *alive_ = false;
}

RectF PresetBrowser::bounds() const noexcept
{
    return place(L::gridPopup);
}

int PresetBrowser::selectedItem() const noexcept
{
    return selected_ >= 0 && selected_ < static_cast<int>(rows_.size())
               ? rows_[static_cast<std::size_t>(selected_)].item
               : -1;
}

void PresetBrowser::select(int item)
{
    for (int r = 0; r < static_cast<int>(rows_.size()); ++r)
        if (rows_[static_cast<std::size_t>(r)].item == item)
        {
            selected_ = r;
            scrollToSelection();
            return;
        }
}

void PresetBrowser::refresh()
{
    std::string keep;
    if (const int it = selectedItem(); it >= 0)
        keep = items_[static_cast<std::size_t>(it)].name;
    items_.clear();
    rows_.clear();
    listed_ = source_ != nullptr && source_->list(items_, token_);
    if (! listed_)
        items_.clear();
    std::string_view group;
    for (std::size_t i = 0; i < items_.size(); ++i)
    {
        const auto g = groupOf(items_[i].kind);
        if (g != group)
        {
            rows_.push_back({-1, g});
            group = g;
        }
        rows_.push_back({static_cast<int>(i), {}});
    }
    selected_ = -1;
    if (! keep.empty())
        for (std::size_t i = 0; i < items_.size() && selected_ < 0; ++i)
            if (items_[i].name == keep)
                select(static_cast<int>(i));
    if (selected_ < 0)
        for (int r = 0; r < static_cast<int>(rows_.size()) && selected_ < 0; ++r)
            if (rows_[static_cast<std::size_t>(r)].item >= 0)
                selected_ = r;
    scrollToSelection(); // also brings the offset back inside a list that shrank
    hasInfo_ = source_ != nullptr && source_->info(info_);
}

float PresetBrowser::rowsHeight(int from, int to) const noexcept
{
    float h = 0;
    for (int r = from; r < to && r < static_cast<int>(rows_.size()); ++r)
        h += rows_[static_cast<std::size_t>(r)].item < 0 ? L::groupRowH : L::rowH;
    return h;
}

void PresetBrowser::scrollToSelection()
{
    // Pixel-precise: the selection keeps one row of context on the side it moves towards (UID-170), that row flush
    // with the edge (the header of the group when the selection is its first preset); the list never scrolls past
    // its end, so the last row sits on the bottom edge.
    const int n = static_cast<int>(rows_.size());
    const float total = rowsHeight(0, n);
    if (selected_ < 0 || total <= kListH)
    {
        scroll_ = 0;
        return;
    }
    const float top = rowsHeight(0, std::max(0, selected_ - 1));
    const float bottom = rowsHeight(0, std::min(n, selected_ + 2));
    if (top < scroll_)
        scroll_ = top;
    if (bottom > scroll_ + kListH)
        scroll_ = bottom - kListH;
    scroll_ = std::clamp(scroll_, 0.0f, total - kListH);
}

int PresetBrowser::firstVisibleRow() const noexcept
{
    float y = 0;
    for (int r = 0; r < static_cast<int>(rows_.size()); ++r)
    {
        y += rows_[static_cast<std::size_t>(r)].item < 0 ? L::groupRowH : L::rowH;
        if (y > scroll_ + 0.5f)
            return r;
    }
    return static_cast<int>(rows_.size());
}

RectF PresetBrowser::rowRect(int row) const noexcept
{
    const auto b = bounds();
    const float y = b.y + kListY + rowsHeight(0, row) - scroll_;
    const float h =
        row < static_cast<int>(rows_.size()) && rows_[static_cast<std::size_t>(row)].item < 0 ? L::groupRowH : L::rowH;
    return {b.x + kListX, y, kListW, h};
}

RectF PresetBrowser::buttonRect(Action a) const noexcept
{
    const auto b = bounds();
    const float y = b.y + kListY + kButtonsY + (kButtonH + kButtonGap) * static_cast<float>(a);
    return {b.x + kSideX, y, kSideW, kButtonH};
}

bool PresetBrowser::enabled(Action a) const
{
    if (! listed_)
        return false;
    const int it = selectedItem();
    const PresetItem* sel = it >= 0 ? &items_[static_cast<std::size_t>(it)] : nullptr;
    switch (a)
    {
    case Action::Load:
        return sel != nullptr;
    case Action::Save:
        return hasInfo_ && ! info_.name.empty() && info_.origin == PresetKind::User;
    case Action::SaveAs:
        return true;
    case Action::Rename:
    case Action::Delete:
        return sel != nullptr && sel->kind == PresetKind::User;
    case Action::Count:
        break;
    }
    return false;
}

void PresetBrowser::moveSelection(int detents, bool byGroup)
{
    const int n = static_cast<int>(rows_.size());
    const int dir = detents > 0 ? 1 : -1;
    for (int d = std::abs(detents); d > 0; --d)
    {
        int t = selected_ + dir;
        if (byGroup) // the first preset of the next / previous group
        {
            const int r0 = selected_;
            int h = -1;
            if (dir > 0)
            {
                for (int k = r0 + 1; k < n && h < 0; ++k)
                    h = rows_[static_cast<std::size_t>(k)].item < 0 ? k : -1;
            }
            else
            {
                int own = -1;
                for (int k = r0 - 1; k >= 0 && own < 0; --k)
                    own = rows_[static_cast<std::size_t>(k)].item < 0 ? k : -1;
                for (int k = own - 1; k >= 0 && h < 0; --k)
                    h = rows_[static_cast<std::size_t>(k)].item < 0 ? k : -1;
            }
            if (h < 0 && dir > 0)
                continue;
            t = h + 1;
        }
        while (t >= 0 && t < n && rows_[static_cast<std::size_t>(t)].item < 0)
            t += dir;
        if (t >= 0 && t < n)
            selected_ = t; // no wrap
    }
    scrollToSelection();
}

void PresetBrowser::toast(std::string text) const
{
    showToast(host, std::move(text));
}

void PresetBrowser::loadSelected()
{
    const int it = selectedItem();
    if (it < 0 || source_ == nullptr)
        return;
    std::string message;
    if (! source_->load(token_, static_cast<std::size_t>(it), message))
        toast(message.empty() ? std::string("Could not load the preset") : message);
    refresh();
}

void PresetBrowser::saveNamed(const std::string& name, bool replace)
{
    if (source_ == nullptr)
        return;
    std::string message;
    const Saved r = source_->save(token_, name, replace, message);
    if (r == Saved::Exists && host != nullptr)
    {
        MessageRequest confirm;
        confirm.icon = glyph::Kind::Caution;
        confirm.title = "REPLACE PRESET";
        confirm.lines = {"Replace " + name + " on the data drive?"};
        confirm.buttons = {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Primary}};
        confirm.defaultButton = 0; // PR #16: CANCEL unless REPLACE is chosen
        confirm.onResult = [this, alive = alive_, name](int button)
        {
            if (*alive && button == 1)
                saveNamed(name, true);
        };
        host->showMessage(std::move(confirm));
        return;
    }
    toast(r == Saved::Done ? "Saved " + name : (message.empty() ? std::string("Could not save the preset") : message));
    refresh();
    if (r == Saved::Done)
        for (std::size_t i = 0; i < items_.size(); ++i)
            if (items_[i].kind == PresetKind::User && items_[i].name == name)
                select(static_cast<int>(i));
}

void PresetBrowser::saveAs(std::string suggested)
{
    if (host == nullptr || source_ == nullptr)
        return;
    DialogRequest d;
    d.title = "SAVE PRESET";
    d.prompt = "Preset name";
    d.text = std::move(suggested);
    d.hint = std::string(source_->saveHint());
    d.buttons = {{"CANCEL", ButtonStyle::Plain}, {"SAVE", ButtonStyle::Primary}};
    d.primary = 1;
    d.cancel = 0;
    d.validate = [source = source_](std::string_view t) { return source->validateName(t); };
    d.onResult = [this, alive = alive_](int button, std::string_view text)
    {
        if (*alive && button == 1)
            saveNamed(std::string(text), false);
    };
    host->showDialog(std::move(d));
}

void PresetBrowser::renameSelected()
{
    const int it = selectedItem();
    if (host == nullptr || source_ == nullptr || it < 0)
        return;
    const std::string from = items_[static_cast<std::size_t>(it)].name;
    DialogRequest d;
    d.title = "RENAME PRESET";
    d.prompt = "New name for " + from;
    d.text = from;
    d.hint = std::string(source_->saveHint());
    d.buttons = {{"CANCEL", ButtonStyle::Plain}, {"RENAME", ButtonStyle::Primary}};
    d.primary = 1;
    d.cancel = 0;
    d.validate = [source = source_](std::string_view t) { return source->validateName(t); };
    d.onResult = [this, alive = alive_, from](int button, std::string_view text)
    {
        if (! *alive || button != 1 || source_ == nullptr)
            return;
        // The list may have changed under the dialog: find the preset by its name again.
        int index = -1;
        for (std::size_t i = 0; i < items_.size() && index < 0; ++i)
            if (items_[i].kind == PresetKind::User && items_[i].name == from)
                index = static_cast<int>(i);
        std::string message;
        const std::string to(text);
        const Saved r =
            index < 0 ? Saved::Failed : source_->rename(token_, static_cast<std::size_t>(index), to, message);
        if (r == Saved::Exists)
            toast("A preset named " + to + " exists");
        else if (r == Saved::Failed)
            toast(message.empty() ? std::string("Could not rename the preset") : message);
        else
            toast("Renamed to " + to);
        refresh();
        if (r == Saved::Done)
            for (std::size_t i = 0; i < items_.size(); ++i)
                if (items_[i].kind == PresetKind::User && items_[i].name == to)
                    select(static_cast<int>(i));
    };
    host->showDialog(std::move(d));
}

void PresetBrowser::deleteSelected()
{
    const int it = selectedItem();
    if (host == nullptr || source_ == nullptr || it < 0)
        return;
    const std::string name = items_[static_cast<std::size_t>(it)].name;
    MessageRequest confirm;
    confirm.icon = glyph::Kind::Caution;
    confirm.title = "DELETE PRESET";
    confirm.lines = {"Delete " + name + " from the data drive?", "Every project loses it. This cannot be undone."};
    confirm.buttons = {{"CANCEL", ButtonStyle::Plain}, {"DELETE", ButtonStyle::Destructive}};
    confirm.defaultButton = 0;
    confirm.onResult = [this, alive = alive_, name](int button)
    {
        if (! *alive || button != 1 || source_ == nullptr)
            return;
        int index = -1;
        for (std::size_t i = 0; i < items_.size() && index < 0; ++i)
            if (items_[i].kind == PresetKind::User && items_[i].name == name)
                index = static_cast<int>(i);
        std::string message;
        if (index >= 0 && source_->remove(token_, static_cast<std::size_t>(index), message))
            toast("Deleted " + name);
        else
            toast(message.empty() ? std::string("Could not delete the preset") : message);
        refresh();
    };
    host->showMessage(std::move(confirm));
}

void PresetBrowser::act(Action a)
{
    if (! enabled(a))
        return;
    switch (a)
    {
    case Action::Load:
        loadSelected();
        break;
    case Action::Save:
        saveNamed(info_.name, true);
        break;
    case Action::SaveAs:
        saveAs(hasInfo_ && info_.origin == PresetKind::User ? info_.name : std::string());
        break;
    case Action::Rename:
        renameSelected();
        break;
    case Action::Delete:
        deleteSelected();
        break;
    case Action::Count:
        break;
    }
}

bool PresetBrowser::handle(const hal::ControlEvent& e, UiContext&)
{
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
    {
        if (button_ >= 0) // the side panel: turn walks the buttons
            button_ = std::clamp(button_ + e.value, 0, kActions - 1);
        else
            moveSelection(e.value, state != nullptr && state->shift);
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        if (button_ >= 0)
            act(static_cast<Action>(button_));
        else if (state != nullptr && state->shift) // SHIFT + push: SAVE AS…
            act(Action::SaveAs);
        else
            loadSelected();
        return true;
    }
    if (e.control == hal::Control::Back && e.kind == Kind::Press)
    {
        if (button_ >= 0)
            button_ = -1; // BACK leaves the side panel first
        else
            cancel();
        return true;
    }
    if (touch::isTouch(e))
    {
        const float x = touch::x(e), y = touch::y(e);
        if (! std::isfinite(x) || ! std::isfinite(y))
            return false;
        if (e.value == touch::kDown)
        {
            const auto b = bounds();
            if (! contains(b, x, y))
            {
                touchScroll_.cancel();
                touchRow_ = -1;
                cancel();
                return true;
            }
            if (y < b.y + L::gridTitleH && x >= b.x + b.w - 28 - L::rowH / 2)
            {
                touchScroll_.cancel();
                touchRow_ = -1;
                cancel();
                return true;
            }
            for (int a = 0; a < kActions; ++a)
                if (contains(buttonRect(static_cast<Action>(a)), x, y))
                {
                    touchScroll_.cancel();
                    touchRow_ = -1;
                    button_ = -1;
                    act(static_cast<Action>(a));
                    return true;
                }
            const RectF listRect{b.x + kListX, b.y + kListY, kListW, kListH};
            if (contains(listRect, x, y))
            {
                touchScroll_.begin(y, L::rowH);
                touchRow_ = -1;
                for (int row = firstVisibleRow(); row < static_cast<int>(rows_.size()); ++row)
                {
                    const auto r = rowRect(row);
                    if (r.y >= listRect.bottom())
                        break;
                    if (contains(r, x, y) && rows_[static_cast<std::size_t>(row)].item >= 0)
                    {
                        touchRow_ = row;
                        break;
                    }
                }
                return true;
            }
            touchScroll_.cancel();
            touchRow_ = -1;
            return true;
        }
        if (e.value == touch::kDrag)
        {
            if (! touchScroll_.active())
                return false;
            const bool shift = state != nullptr && state->shift;
            const auto sr = touchScroll_.move(y, shift);
            if (sr.dragging && sr.deltaRows != 0)
            {
                const float maxScroll = std::max(0.0f, rowsHeight(0, static_cast<int>(rows_.size())) - kListH);
                scroll_ = std::clamp(scroll_ + static_cast<float>(sr.deltaRows) * L::rowH, 0.0f, maxScroll);
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            if (! touchScroll_.active())
                return false;
            const auto sr = touchScroll_.end();
            const int row = touchRow_;
            touchRow_ = -1;
            if (sr.wasCleanTap && row >= 0 && row < static_cast<int>(rows_.size()) &&
                rows_[static_cast<std::size_t>(row)].item >= 0)
            {
                button_ = -1;
                selected_ = row; // one tap loads it (audition, UI-262); a cut row scrolls into view
                loadSelected();
            }
            return true;
        }
    }
    return false;
}

bool PresetBrowser::textKey(TextKey k)
{
    switch (k)
    {
    case TextKey::Up:
        button_ >= 0 ? (void)(button_ = std::max(0, button_ - 1)) : moveSelection(-1, false);
        return true;
    case TextKey::Down:
        button_ >= 0 ? (void)(button_ = std::min(kActions - 1, button_ + 1)) : moveSelection(1, false);
        return true;
    case TextKey::PageUp:
        moveSelection(-1, true);
        return true;
    case TextKey::PageDown:
        moveSelection(1, true);
        return true;
    case TextKey::Right:
    case TextKey::Tab:
        button_ = button_ < 0 ? 0 : (k == TextKey::Tab ? (button_ + 1) % kActions : button_);
        return true;
    case TextKey::Left:
        button_ = -1;
        return true;
    case TextKey::Return:
        if (button_ >= 0)
            act(static_cast<Action>(button_));
        else
            loadSelected();
        return true;
    case TextKey::Escape:
        cancel();
        return true;
    default:
        return false;
    }
}

void PresetBrowser::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto b = bounds();
    hasInfo_ = source_ != nullptr && source_->info(info_); // the slot may change under the popup (knobs keep working)
    draw::panel(dl, p, b);

    // The list: a well with rounded corners (rows are square: the corners are cut after them), a hairline around it.
    const RectF list{b.x + kListX, b.y + kListY, kListW, kListH};
    dl.fill(list, p.surface1, tk::radiusM);
    if (! listed_ || items_.empty())
        dl.text(list.x + list.w / 2, list.y + list.h / 2, Align::Centre, TextStyleId::Body, p.text3,
                listed_ ? "No presets yet. SAVE AS\xE2\x80\xA6 makes the first one." : "Nothing here has presets");
    int zebra = 0;
    for (int k = 0; k < firstVisibleRow(); ++k) // the zebra counts from the group's header, off screen too
        zebra = rows_[static_cast<std::size_t>(k)].item < 0 ? 0 : zebra + 1;
    for (int at = firstVisibleRow(); at < static_cast<int>(rows_.size()); ++at)
    {
        const auto r = rowRect(at); // the first and the last may be cut by the list's edges (below)
        if (r.y >= list.bottom() - 0.5f)
            break;
        const auto& row = rows_[static_cast<std::size_t>(at)];
        ListRowModel m;
        if (row.item < 0)
        {
            m.label = row.group;
            m.header = true;
            zebra = 0;
            ListRow::draw(dl, ctx, r, m);
            continue;
        }
        const auto& it = items_[static_cast<std::size_t>(row.item)];
        m.label = it.name;
        m.zebra = zebra++;
        m.current = it.current;
        m.focused = at == selected_; // the selection is what LOAD / RENAME / DELETE act on, whatever has focus
        m.value = it.kind == PresetKind::Init ? std::string_view("defaults") : std::string_view{};
        m.valueX = kListW - 200;
        ListRow::draw(dl, ctx, r, m);
        if (it.current && hasInfo_ && info_.modified) // the "*" after the name, in warn as on the card
        {
            const auto style = m.focused ? TextStyleId::BodyStrong : TextStyleId::Body;
            const float w = ctx.measure ? ctx.measure(style, it.name) : 10.0f * static_cast<float>(it.name.size());
            dl.text(r.x + m.labelX + w + 6, r.y + r.h / 2, Align::Left, style, p.warn, "*");
        }
    }
    // Rows cut by the edges: what spills outside is painted over with the panel's fill (the title band and the footer
    // come later, over it).
    dl.fill({list.x - 8, list.y - L::rowH, list.w + 16, L::rowH}, p.surface1);
    dl.fill({list.x - 8, list.bottom(), list.w + 16, L::rowH}, p.surface1);
    if (rowsHeight(0, static_cast<int>(rows_.size())) > kListH)
    {
        ScrollbarModel sb;
        sb.total = rowsHeight(0, static_cast<int>(rows_.size()));
        sb.visible = kListH;
        sb.first = scroll_;
        Scrollbar::draw(dl, ctx, {list.right() - 8, list.y + 4, 4, list.h - 8}, sb); // inset 4, over the rows
    }
    // The corners: a ring of the panel's fill whose inner edge is the list's rounded outline (a stroke is centred on
    // its rect: this one covers 0 … kCut lpx outside the outline), then the hairline.
    constexpr float kCut = 8;
    dl.stroke({list.x - kCut / 2, list.y - kCut / 2, list.w + kCut, list.h + kCut}, p.surface1, kCut,
              tk::radiusM + kCut / 2);
    dl.stroke(list, p.border, tk::borderHairline, tk::radiusM);

    std::string title = "PRESETS";
    if (hasInfo_ && ! info_.target.empty())
        title += std::string(kDot) + info_.target;
    draw::titleBand(dl, p, b, L::gridTitleH, title, false, true, false);

    // The CURRENT card.
    const RectF card{b.x + kSideX, b.y + kListY, kSideW, kCardH};
    dl.fill(card, p.surface2, tk::radiusM);
    dl.text(card.x + 20, card.y + 28, Align::Left, TextStyleId::Label, p.text2, "CURRENT PRESET");
    if (hasInfo_)
    {
        const bool none = info_.name.empty();
        char buf[160];
        const auto shown =
            TrackTile::middleTruncate(none ? std::string_view("No preset") : info_.name, kSideW - 40 - 24,
                                      TextStyleId::Title, ctx.measure, buf, sizeof buf);
        dl.text(card.x + 20, card.y + 68, Align::Left, TextStyleId::Title, none ? p.text3 : p.text1, shown);
        if (info_.modified) // the "*" right after the name, in warn
        {
            const float w =
                ctx.measure ? ctx.measure(TextStyleId::Title, shown) : 12.0f * static_cast<float>(shown.size());
            dl.text(card.x + 20 + w + 6, card.y + 68, Align::Left, TextStyleId::Title, p.warn, "*");
        }
        if (! none)
        {
            const auto origin = originOf(info_.origin);
            const float w = (ctx.measure ? ctx.measure(TextStyleId::Label, origin) : 9.0f * 7) + 16;
            dl.fill({card.x + 20, card.y + 96, w, 26}, p.surface3, tk::radiusXs);
            dl.text(card.x + 20 + w / 2, card.y + 109, Align::Centre, TextStyleId::Label,
                    info_.origin == PresetKind::User ? p.accent : p.text2, origin);
        }
        if (info_.modified)
        {
            dl.fill({card.x + 20, card.y + 140, 8, 8}, p.warn, 4);
            dl.text(card.x + 36, card.y + 144, Align::Left, TextStyleId::Caption, p.warn,
                    info_.origin == PresetKind::User ? "MODIFIED \xC2\xB7 SAVE keeps the changes"
                                                     : "MODIFIED \xC2\xB7 SAVE AS\xE2\x80\xA6 keeps the changes");
        }
        else
            dl.text(card.x + 20, card.y + 144, Align::Left, TextStyleId::Caption, p.text3,
                    none ? "The slot's own settings" : "Unchanged since loaded or saved");
    }
    else
        dl.text(card.x + 20, card.y + 68, Align::Left, TextStyleId::Title, p.text3, "No preset");

    // The actions.
    for (int a = 0; a < kActions; ++a)
    {
        const auto act = static_cast<Action>(a);
        ButtonModel bm;
        bm.label = labelOf(act);
        bm.style = act == Action::Load     ? ButtonStyle::Primary
                   : act == Action::Delete ? ButtonStyle::Destructive
                                           : ButtonStyle::Plain;
        bm.disabled = ! enabled(act);
        bm.focused = button_ == a;
        Button::draw(dl, ctx, buttonRect(act), bm);
    }

    std::string footer = "Turn to browse \xC2\xB7 push or tap loads \xC2\xB7 SHIFT + push saves as";
    footer += kEllipsis;
    footer += " \xC2\xB7 BACK closes";
    dl.text(b.x + 24, b.y + 636, Align::Left, TextStyleId::Caption, p.text3, footer);
    int users = 0, factory = 0;
    for (const auto& it : items_)
        if (it.kind != PresetKind::Init)
            (it.kind == PresetKind::User ? users : factory) += 1;
    char count[64];
    std::snprintf(count, sizeof count, "%d USER \xC2\xB7 %d FACTORY", users, factory);
    dl.text(b.x + b.w - 24, b.y + 636, Align::Right, TextStyleId::Caption, p.text3, count);
}

void openPresetBrowser(ScreenHost& h, PresetSource* source)
{
    PresetInfo info;
    if (source == nullptr || ! source->info(info))
    {
        showToast(&h, "Nothing here has presets");
        return;
    }
    h.showPopup(std::make_unique<PresetBrowser>(source));
}

bool stepPreset(ScreenHost& h, PresetSource& source, int dir)
{
    std::vector<PresetItem> items;
    std::uint64_t token = 0;
    if (! source.list(items, token) || items.empty())
    {
        showToast(&h, "No presets");
        return false;
    }
    const int n = static_cast<int>(items.size());
    int at = -1;
    for (int i = 0; i < n && at < 0; ++i)
        if (items[static_cast<std::size_t>(i)].current)
            at = i;
    const int next = at < 0 ? (dir > 0 ? 0 : n - 1) : ((at + (dir > 0 ? 1 : -1)) % n + n) % n;
    std::string message;
    if (! source.load(token, static_cast<std::size_t>(next), message))
    {
        showToast(&h, message.empty() ? std::string("Could not load the preset") : message);
        return false;
    }
    showToast(&h, items[static_cast<std::size_t>(next)].name);
    return true;
}
} // namespace gui
