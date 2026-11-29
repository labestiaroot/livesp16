// SELECT FX (v1 ui/widgets/FxGrid.cpp + EffectPanel.cpp makeSelectFx; screens/effects.md "SELECT FX (grid popup)";
// UID-831…833, UI-262, FX-011): the slot's effect list in SELECT FX order, five cells per row, three rows per page,
// opening on the current effect; one tap or turn + push selects and closes, BACK cancels. Extensions carry an EXT
// badge. The popup is a GridPopup; this file builds its request and draws, through the request's cell hook, what
// GridPopup does not know: the effect icons, the EXT badge, the slot note after the title ("FX1 · TRACK 5",
// "SEND FX") and the ‹ › n / N pager.
//
// By id (open("fx.select"), a rail item or TRACK MENU's FX card): the slot shown — FX2 on its page, the bus page last
// shown under MASTER/SEND FX, else FX1 of the selected track.
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/popups/Popups.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/GridPopup.h"

#include <cstdio>
#include <memory>
#include <string>

namespace gui::popups
{
namespace
{
// Popup-relative geometry of the mockup (_tools/screens/effects.py select_fx, popup at 48, 48): the note after the
// title (after the Title-style "SELECT FX", 113 lpx), the pager.
constexpr float kNoteX = 152, kNoteY = 29, kPagerY = 636, kPrevX = 1000, kDotsX = 1032, kCountX = 1144;

constexpr FxChoice kNoneOnly[] = {{"NONE", "none", false}};

struct GridState
{
    std::span<const FxChoice> list;
    std::string note; // "FX1 · TRACK 5"
};

GridRequest request(ScreenHost& h, FxSlot slot)
{
    const auto* view = h.viewAs<FxSelectView>("fx.select");
    auto state = std::make_shared<GridState>();
    const auto kind = view == nullptr          ? std::span<const FxChoice>(kNoneOnly)
                      : isInsert(slot)          ? view->insert
                      : slot == FxSlot::Send    ? view->send
                                                : view->master;
    state->list = kind.empty() ? std::span<const FxChoice>(kNoneOnly) : kind;
    const int track = h.state().selectedTrack;
    char note[48];
    const auto tab = slotTab(slot);
    if (isInsert(slot))
        std::snprintf(note, sizeof note, "%.*s \xC2\xB7 TRACK %d", static_cast<int>(tab.size()), tab.data(), track);
    else
        std::snprintf(note, sizeof note, "%.*s", static_cast<int>(tab.size()), tab.data());
    state->note = note;

    GridRequest r;
    r.title = "SELECT FX";
    for (const auto& c : state->list)
        r.items.push_back({c.label, c.icon, true});
    r.current = view != nullptr ? view->current[static_cast<std::size_t>(slot)] : 0;
    r.drawCell = [state](DrawList& dl, const GridCell& c)
    {
        EffectIcon::draw(dl, c.icon, c.icon48.x, c.icon48.y, 48, c.ink);
        if (c.item < 0 || c.item >= static_cast<int>(state->list.size()))
            return;
        const auto& p = c.palette != nullptr ? *c.palette : theme::palette(true);
        const float cx = c.cell.x, cy = c.cell.y;
        if (state->list[static_cast<std::size_t>(c.item)].extension)
        {
            dl.fill({cx + 12, cy + 10, 40, 22}, p.surface3, 4);
            dl.text(cx + 32, cy + 21, Align::Centre, TextStyleId::Caption, p.text2, "EXT");
        }
        if (c.slotOnPage != 0)
            return;
        // Once per page (drawn with its first cell): the note after the title and the pager.
        const float bx = c.popup.x, by = c.popup.y; // the popup's top-left (follows its open animation)
        dl.text(bx + kNoteX, by + kNoteY, Align::Left, TextStyleId::Caption, p.text2, state->note);
        const int pages = c.pages;
        if (pages > 1)
        {
            char count[32];
            std::snprintf(count, sizeof count, "%d / %d", c.page + 1, pages);
            dl.text(bx + kPrevX, by + kPagerY, Align::Centre, TextStyleId::Title, p.text2, "\xE2\x80\xB9");
            dl.text(bx + kDotsX + 16 * static_cast<float>(pages) - 8, by + kPagerY, Align::Centre, TextStyleId::Title,
                    p.text2, "\xE2\x80\xBA");
            dl.text(bx + kCountX, by + kPagerY, Align::Right, TextStyleId::Caption, p.text2, count);
        }
    };
    const auto scope = h.state().trackScope();
    r.onChoose = [&h, slot, scope, state](int index)
    {
        if (index >= 0 && index < static_cast<int>(state->list.size()))
            h.command({"fx.select", static_cast<int>(slot), scope, index});
    };
    return r;
}

std::unique_ptr<PopupWidget> makeSelectFx(const PopupSpec&, ScreenHost& h)
{
    const auto id = h.current().id;
    const auto* view = h.viewAs<FxSelectView>("fx.select");
    const auto slot = id == "track.fx2"     ? FxSlot::Fx2
                      : id == "mixer.busFx" ? (view != nullptr ? view->busPage : FxSlot::Send)
                                            : FxSlot::Fx1;
    return std::make_unique<GridPopup>(request(h, slot));
}
} // namespace

void registerFxSelect(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::Grid, .id = "fx.select", .title = "SELECT FX", .create = &makeSelectFx});
}
} // namespace gui::popups
