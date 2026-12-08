// SELECT FX (v1 ui/widgets/FxGrid.cpp + EffectPanel.cpp makeSelectFx; screens/effects.md "SELECT FX (grid popup)";
// UID-831…833, UI-262, FX-011): the slot's effect list in SELECT FX order, five cells per row, three rows per page,
// opening on the current effect; one tap or turn + push selects and closes, BACK cancels. Extensions carry an EXT
// badge. The popup is a GridPopup; this file builds its request and draws, through the request's cell hook, what
// GridPopup does not know: the effect icons, the EXT badge, the slot note after the title ("FX1 · TRACK 5",
// "SEND FX") and the ‹ › n / N pager.
//
// By id (open("fx.select"), a rail item or TRACK MENU's FX card): the slot shown — FX2 on its page, the bus page last
// shown under MASTER/SEND FX, else FX1 of the selected track.
#include "base/Limits.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/popups/Popups.h"
#include "gui/popups/ScanList.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/ListPopup.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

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
    std::string note; // "FX1 · TRACK 5" or "TRACK 05 · SLOT 1"
};

bool isDeviceHostScreen(std::string_view id) noexcept
{
    return id == "device.matrix" || id == "device.fx";
}

GridRequest buildGridRequest(ScreenHost& h, std::span<const FxChoice> list, std::string note, int current,
                             std::function<void(int)> onChoose)
{
    auto state = std::make_shared<GridState>();
    state->list = list.empty() ? std::span<const FxChoice>(kNoneOnly) : list;
    state->note = std::move(note);

    GridRequest r;
    r.title = "SELECT FX";
    for (const auto& c : state->list)
        r.items.push_back({c.label, c.icon, true});
    r.current = current;
    r.drawCell = [state](DrawList& dl, const GridCell& c)
    {
        EffectIcon::draw(dl, c.icon, c.icon48.x, c.icon48.y, 48, c.ink);
        if (c.item < 0 || c.item >= static_cast<int>(state->list.size()))
            return;
        const auto& p = c.palette != nullptr ? *c.palette : theme::palette(true);
        const float cx = c.cell.x, cy = c.cell.y;
        if (state->list[static_cast<std::size_t>(c.item)].extension)
        {
            const float rad = static_cast<float>(gui::tokens::radiusS);
            const RectF badge {cx + 12, cy + 10, 40, 22};
            dl.fill(badge, p.surface3, rad);
            dl.stroke(badge, p.borderStrong, 1.0f, rad);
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
    r.onChoose = [state, &h, choose = std::move(onChoose)](int index)
    {
        if (index < 0 || index >= static_cast<int>(state->list.size()))
            return;
        if (state->list[static_cast<std::size_t>(index)].picker)
            h.open("fx.pluginSelect"); // the plug-in is the choice
        else
            choose(index);
    };
    return r;
}

GridRequest request(ScreenHost& h, FxSlot slot)
{
    const auto* view = h.viewAs<FxSelectView>("fx.select");
    const auto kind = view == nullptr          ? std::span<const FxChoice>(kNoneOnly)
                      : isInsert(slot)          ? view->insert
                      : slot == FxSlot::Send    ? view->send
                                                : view->master;
    const int track = h.state().selectedTrack;
    char note[48];
    const auto tab = slotTab(slot);
    if (isInsert(slot))
        std::snprintf(note, sizeof note, "%.*s \xC2\xB7 TRACK %d", static_cast<int>(tab.size()), tab.data(), track);
    else
        std::snprintf(note, sizeof note, "%.*s", static_cast<int>(tab.size()), tab.data());

    const int current = view != nullptr ? view->current[static_cast<std::size_t>(slot)] : 0;
    const auto scope = h.state().trackScope();
    return buildGridRequest(h, kind, note, current,
                            [&h, slot, scope](int index)
                            { h.command({"fx.select", static_cast<int>(slot), scope, index}); });
}

GridRequest requestForDevice(ScreenHost& h, const screens::DeviceSlotView& dv)
{
    const auto* view = h.viewAs<FxSelectView>("fx.select");
    const auto scopeEnum = static_cast<screens::DeviceScope>(dv.scope);
    const auto kind = view == nullptr                          ? std::span<const FxChoice>(kNoneOnly)
                      : scopeEnum == screens::DeviceScope::Master ? view->master
                      : (scopeEnum == screens::DeviceScope::SendA || scopeEnum == screens::DeviceScope::SendB)
                          ? view->send
                          : view->insert;
    char note[48];
    switch (scopeEnum)
    {
    case screens::DeviceScope::Master:
        std::snprintf(note, sizeof note, "MASTER \xC2\xB7 SLOT %d", dv.unit + 1);
        break;
    case screens::DeviceScope::Scene:
        std::snprintf(note, sizeof note, "RACK %02d \xC2\xB7 SLOT %d", dv.rack + 1, dv.unit + 1);
        break;
    case screens::DeviceScope::Track:
        std::snprintf(note, sizeof note, "TRACK %02d \xC2\xB7 SLOT %d", dv.bus + 1, dv.unit + 1);
        break;
    case screens::DeviceScope::SendA:
        std::snprintf(note, sizeof note, "SEND A \xC2\xB7 SLOT %d", dv.unit + 1);
        break;
    case screens::DeviceScope::SendB:
        std::snprintf(note, sizeof note, "SEND B \xC2\xB7 SLOT %d", dv.unit + 1);
        break;
    }
    int current = 0;
    if (! dv.slot.effect.empty())
    {
        for (std::size_t i = 0; i < kind.size(); ++i)
        {
            if (kind[i].icon == dv.slot.effect)
            {
                current = static_cast<int>(i);
                break;
            }
        }
    }
    const int devScope = dv.scope;
    const int devUnit = dv.unit;
    return buildGridRequest(h, kind, note, current,
                            [&h, devScope, devUnit](int index)
                            { h.command({"device.select", devScope, devUnit, index}); });
}

// The slot shown: FX2 on its page, the bus page last shown under MASTER/SEND FX, else FX1 of the selected track.
FxSlot shownSlot(ScreenHost& h)
{
    const auto id = h.current().id;
    const auto* view = h.viewAs<FxSelectView>("fx.select");
    return id == "track.fx2"     ? FxSlot::Fx2
           : id == "mixer.busFx" ? (view != nullptr ? view->busPage : FxSlot::Send)
                                 : FxSlot::Fx1;
}

std::unique_ptr<PopupWidget> makeSelectFx(const PopupSpec&, ScreenHost& h)
{
    if (isDeviceHostScreen(h.current().id))
    {
        if (const auto* dv = h.viewAs<screens::DeviceSlotView>("fx.deviceSlot"))
            return std::make_unique<GridPopup>(requestForDevice(h, *dv));
    }
    return std::make_unique<GridPopup>(request(h, shownSlot(h)));
}

// SELECT EFFECT PLUGIN (v1 PluginScreen's effect picker): NONE, then the effect plug-ins ("name · vendor"); a row while
// the scan runs (the list is built again when it has finished: ScanList) or finds none. The labels live as long as the
// list (its onChoose owns them).
ListRequest selectFxPluginList(ScreenHost& h)
{
    const auto* view = h.viewAs<FxPluginSelectView>("fx.pluginSelect");
    const auto slot = shownSlot(h);
    auto labels = std::make_shared<std::vector<std::string>>();
    const std::size_t n = view != nullptr ? view->plugins.size() : 0;
    labels->reserve(n + 1);
    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& p = view->plugins[i];
        std::string text(p.name);
        if (! p.vendor.empty())
            text.append(" \xC2\xB7 ").append(p.vendor);
        labels->push_back(std::move(text));
    }
    ListRequest req;
    req.title = "SELECT EFFECT PLUGIN";
    req.items.push_back({"NONE", {}, {}, -1});
    for (std::size_t i = 0; i < n; ++i)
        req.items.push_back({(*labels)[i], {}, {}, static_cast<int>(i)});
    if (view == nullptr)
        req.items.push_back({"NO PLUG-IN HOST", {}, {}, -2, false});
    else if (view->scanning)
        req.items.push_back({"SCANNING FOR PLUG-INS\xE2\x80\xA6", {}, {}, -2, false});
    else if (n == 0)
    {
        labels->push_back("NO EFFECT PLUG-INS IN " + std::string(view->folder.empty() ? "Plugins/" : view->folder));
        req.items.push_back({labels->back(), {}, {}, -2, false});
    }
    const auto* dv = isDeviceHostScreen(h.current().id) ? h.viewAs<screens::DeviceSlotView>("fx.deviceSlot") : nullptr;
    const auto* slotsView =
        h.current().id == "mixer.busFx" ? h.viewAs<screens::FxSlotsView>("fx.slots") : nullptr;
    const bool sendB = slotsView != nullptr && slotsView->busPage == 2;
    const int current = dv != nullptr ? (view != nullptr ? view->deviceCurrent : -1)
                        : sendB       ? (view != nullptr ? view->sendBCurrent : -1)
                                      : (view != nullptr ? view->current[static_cast<std::size_t>(slot)] : -1);
    req.current = current >= 0 ? current + 1 : 0;
    const auto scope = h.state().trackScope();
    const int devScope = dv != nullptr ? dv->scope : static_cast<int>(screens::DeviceScope::SendB);
    const int devUnit = dv != nullptr ? dv->unit : 0;
    const bool useDeviceCmd = dv != nullptr || sendB;
    req.onChoose = [&h, labels, slot, scope, devScope, devUnit, useDeviceCmd](int, const ListItem& it)
    {
        if (it.value < -1)
            return;
        if (useDeviceCmd)
            h.command({"device.pluginSelect", devScope, devUnit, it.value});
        else
            h.command({"fx.pluginSelect", static_cast<int>(slot), scope, it.value});
    };
    return req;
}

std::unique_ptr<PopupWidget> makeSelectFxPlugin(const PopupSpec&, ScreenHost& h)
{
    const auto scanning = [&h]
    {
        const auto* v = h.viewAs<FxPluginSelectView>("fx.pluginSelect");
        return v != nullptr && v->scanning;
    };
    if (! scanning())
        return std::make_unique<ListPopup>(selectFxPluginList(h));
    return std::make_unique<ScanList>([&h] { return selectFxPluginList(h); }, scanning);
}

std::unique_ptr<PopupWidget> makeDuckerSource(const PopupSpec& spec, ScreenHost& h)
{
    const auto scope = h.state().trackScope();
    ListRequest req;
    req.title = spec.title;
    req.current = static_cast<int>(std::lround(h.values().get(spec.id, scope)));
    // ListItem holds string views. Keep the displayed names through project edits and the popup's closing fade.
    auto names = std::make_shared<std::array<std::string, base::kTracks>>();
    for (int i = 0; i < base::kTracks; ++i)
    {
        const int track = i + 1;
        const auto& summary = h.state().tracks[static_cast<std::size_t>(i)];
        auto& name = (*names)[static_cast<std::size_t>(i)];
        name = summary.name.empty() ? "TRACK " + std::to_string(track) : std::string(summary.name);
        req.items.push_back({name, {}, {}, i});
        req.chips.push_back({track, screens::padColour(h, track), ! summary.hasContent, summary.muted});
    }
    req.onChoose = [&h, names, key = spec.id, scope](int, const ListItem& item)
    { h.values().set(key, scope, static_cast<float>(item.value)); };
    return std::make_unique<ListPopup>(std::move(req));
}
} // namespace

void registerFxSelect(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::Grid, .id = "fx.select", .title = "SELECT FX", .create = &makeSelectFx});
    r.add({.kind = PopupSpec::Kind::List,
           .id = "fx.pluginSelect",
           .title = "SELECT EFFECT PLUGIN",
           .create = &makeSelectFxPlugin});
    for (const std::string_view key : {"fx1.ducker.type1", "fx2.ducker.type1"})
        r.add({.kind = PopupSpec::Kind::List, .id = key, .title = "SOURCE", .create = &makeDuckerSource});
}
} // namespace gui::popups
