// SELECT FX (v1 ui/widgets/FxGrid.cpp + EffectPanel.cpp makeSelectFx; screens/effects.md "SELECT FX (grid popup)";
// UID-831…833, UI-262, FX-011): self-contained popup presenting the slot's effect list organized into three tactile
// group tabs (STOCK, STUDIO, PLUGIN) with a dedicated always-visible [OFF / NONE] unload button, five cells per row,
// three rows per page, auto-selecting the active effect's group on open; one tap or turn + push selects and closes,
// SHIFT + turn / Tab switches group tabs, BACK cancels. Original list indices are preserved for fx.select /
// device.select commands. Extensions carry an EXT badge.
//
// By id (open("fx.select"), a rail item or TRACK MENU's FX card): the slot shown — device.matrix / device.fx scopes
// (Track, Rack/Scene, Send A, Send B, Master), else legacy FxSlot fallback.
#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/popups/Popups.h"
#include "gui/popups/ScanList.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/ListPopup.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gui::popups
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = ::gui::layout;
using Kind = hal::ControlEvent::Kind;

// Popup-relative geometry inside place(L::gridPopup) ({48, 48, 1184, 672}): note after title and footer pager.
constexpr float kNoteX = 152.0f, kNoteY = 29.0f, kPagerY = 636.0f, kPrevX = 1000.0f, kDotsX = 1032.0f,
                kCountX = 1144.0f;

constexpr FxChoice kNoneOnly[] = {{"NONE", "none", false, false, FxGroup::Stock}};

bool isDeviceHostScreen(std::string_view id) noexcept
{
    return id == "device.matrix" || id == "device.fx";
}

class FxSelectPopup final : public PopupWidget
{
public:
    static constexpr int kColumns = 5, kRows = 3, kPerPage = kColumns * kRows;
    static constexpr int kGroupCount = 3;

    FxSelectPopup(std::span<const FxChoice> list, std::array<int, 3> groupCounts, std::string note, int current,
                  ScreenHost& screenHost, std::function<void(int)> onChoose)
        : PopupWidget(PopupSpec::Kind::Grid), list_(list.empty() ? std::span<const FxChoice>(kNoneOnly) : list),
          groupCounts_(groupCounts), note_(std::move(note)), current_(current), host_(screenHost),
          onChoose_(std::move(onChoose))
    {
        if (groupCounts_ == std::array<int, 3>{0, 0, 0} && list_.size() > 1)
        {
            for (std::size_t i = 1; i < list_.size(); ++i)
            {
                const auto g = static_cast<std::size_t>(list_[i].group);
                if (g < groupCounts_.size())
                    ++groupCounts_[g];
            }
        }
        if (current_ > 0 && current_ < static_cast<int>(list_.size()))
        {
            const auto g = static_cast<std::size_t>(list_[static_cast<std::size_t>(current_)].group);
            activeGroup_ = g < groupCounts_.size() ? list_[static_cast<std::size_t>(current_)].group : FxGroup::Stock;
        }
        else
        {
            activeGroup_ = FxGroup::Stock;
        }
        rebuildFilter(false);
    }

    RectF bounds() const noexcept override { return place(L::gridPopup); }
    std::string_view stripTitle() const override { return "SELECT FX"; }

    int totalNav() const noexcept { return 1 + static_cast<int>(filtered_.size()); }
    int page() const noexcept { return std::max(0, focus_ - 1) / kPerPage; }
    int pages() const noexcept { return (static_cast<int>(filtered_.size()) + kPerPage - 1) / kPerPage; }

    RectF tabRect(int g) const noexcept
    {
        const auto b = bounds();
        return {b.x + 24.0f + 308.0f * static_cast<float>(g), b.y + 64.0f, 296.0f, 48.0f};
    }

    RectF clearBtnRect() const noexcept
    {
        const auto b = bounds();
        return {b.x + 960.0f, b.y + 64.0f, 200.0f, 48.0f};
    }

    RectF cellRect(int slot) const noexcept
    {
        const auto b = bounds();
        const int c = slot % kColumns, r = slot / kColumns;
        return {b.x + 24.0f + 232.0f * static_cast<float>(c), b.y + 124.0f + 164.0f * static_cast<float>(r), 208.0f,
                148.0f};
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto b = bounds();
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, L::gridTitleH, "SELECT FX", false, true, false);
        dl.text(b.x + kNoteX, b.y + kNoteY, Align::Left, TextStyleId::Caption, p.text2, note_);

        static constexpr std::array<const char*, kGroupCount> kTabNames = {"STOCK", "STUDIO", "PLUGIN"};
        for (int g = 0; g < kGroupCount; ++g)
        {
            const auto tr = tabRect(g);
            const bool active = static_cast<int>(activeGroup_) == g;
            char buf[32];
            std::snprintf(buf, sizeof buf, "%s (%d)", kTabNames[static_cast<std::size_t>(g)],
                          groupCounts_[static_cast<std::size_t>(g)]);
            if (active)
            {
                dl.fill(tr, p.accent, tk::radiusS);
                dl.text(tr.x + tr.w * 0.5f, tr.y + tr.h * 0.5f, Align::Centre, TextStyleId::Label, p.onAccent, buf);
            }
            else
            {
                dl.fill(tr, p.surface2, tk::radiusS);
                dl.stroke(tr, p.borderStrong, 1.0f, tk::radiusS);
                dl.text(tr.x + tr.w * 0.5f, tr.y + tr.h * 0.5f, Align::Centre, TextStyleId::Label, p.text1, buf);
            }
        }

        const auto clr = clearBtnRect();
        const bool isOff = current_ == 0;
        dl.fill(clr, p.surface2, tk::radiusS);
        dl.stroke(clr, isOff ? p.accent : p.borderStrong, isOff ? static_cast<float>(tk::borderFocus) : 1.0f,
                  tk::radiusS);
        dl.text(clr.x + clr.w * 0.5f, clr.y + clr.h * 0.5f, Align::Centre, TextStyleId::Label,
                isOff ? p.accent : p.text1, "OFF / NONE");
        if (isOff)
            glyph::draw(dl, glyph::Kind::Check, clr.x + clr.w - 28.0f, clr.y + 14.0f, 20.0f, p.accent);
        if (focus_ == 0)
            draw::focusRing(dl, p, clr, tk::radiusS);

        const int n = static_cast<int>(filtered_.size());
        if (n == 0)
        {
            dl.text(b.x + b.w * 0.5f, b.y + 360.0f, Align::Centre, TextStyleId::Caption, p.text3,
                    "No effects in this group");
        }
        else
        {
            for (int s = 0; s < kPerPage; ++s)
            {
                const int idx = page() * kPerPage + s;
                if (idx >= n)
                    break;
                const int origIdx = filtered_[static_cast<std::size_t>(idx)];
                const auto& ch = list_[static_cast<std::size_t>(origIdx)];
                const auto cr = cellRect(s);
                const bool cur = origIdx == current_;
                dl.fill(cr, p.surface2, tk::radiusM);
                if (cur)
                {
                    dl.stroke(cr, p.accent, tk::borderFocus, tk::radiusM);
                    glyph::draw(dl, glyph::Kind::Check, cr.x + 178.0f, cr.y + 10.0f, 20.0f, p.accent);
                }
                const auto ink = cur ? p.accent : p.text1;
                EffectIcon::draw(dl, ch.icon, cr.x + 80.0f, cr.y + 20.0f, 48.0f, ink);
                if (ch.extension)
                {
                    const float rad = static_cast<float>(tk::radiusS);
                    const RectF badge{cr.x + 12.0f, cr.y + 10.0f, 40.0f, 22.0f};
                    dl.fill(badge, p.surface3, rad);
                    dl.stroke(badge, p.borderStrong, 1.0f, rad);
                    dl.text(cr.x + 32.0f, cr.y + 21.0f, Align::Centre, TextStyleId::Caption, p.text2, "EXT");
                }
                const auto style =
                    fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, ch.label, cr.w - 16.0f);
                dl.text(cr.x + cr.w * 0.5f, cr.y + 108.0f, Align::Centre, style, ink, ch.label);
                if (focus_ == idx + 1)
                {
                    draw::focusRing(dl, p, cr, tk::radiusM);
                    for (int k = 0; k < 8; ++k)
                        dl.fill({cr.x + cr.w - 8.0f - static_cast<float>(k),
                                 cr.y + cr.h - 16.0f + static_cast<float>(k), static_cast<float>(k) + 1.0f, 1.0f},
                                p.accent);
                }
            }
        }

        dl.text(b.x + 24.0f, b.y + kPagerY, Align::Left, TextStyleId::Caption, p.text3,
                "Turn: move \xC2\xB7 SHIFT+turn: group \xC2\xB7 push/tap: select \xC2\xB7 BACK: cancel");
        const int pg = pages();
        if (pg > 1)
        {
            for (int k = 0; k < pg; ++k)
                dl.fill({b.x + kDotsX - 4.0f + 16.0f * static_cast<float>(k), b.y + kPagerY - 4.0f, 8.0f, 8.0f},
                        k == page() ? p.accent : p.borderStrong, 4.0f);
            char count[32];
            std::snprintf(count, sizeof count, "%d / %d", page() + 1, pg);
            dl.text(b.x + kPrevX, b.y + kPagerY, Align::Centre, TextStyleId::Title, p.text2, "\xE2\x80\xB9");
            dl.text(b.x + kDotsX + 16.0f * static_cast<float>(pg) - 8.0f, b.y + kPagerY, Align::Centre,
                    TextStyleId::Title, p.text2, "\xE2\x80\xBA");
            dl.text(b.x + kCountX, b.y + kPagerY, Align::Right, TextStyleId::Caption, p.text2, count);
        }
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        const int n = static_cast<int>(filtered_.size());
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (state != nullptr && state->shift)
            {
                if (e.value != 0)
                {
                    const int next =
                        (static_cast<int>(activeGroup_) + (e.value > 0 ? 1 : -1) + kGroupCount) % kGroupCount;
                    selectGroup(static_cast<FxGroup>(next));
                }
                return true;
            }
            const int total = totalNav();
            focus_ = ((focus_ + e.value) % total + total) % total;
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (focus_ == 0 || focus_ - 1 >= n)
                chooseOriginal(0);
            else
                chooseOriginal(filtered_[static_cast<std::size_t>(focus_ - 1)]);
            return true;
        }
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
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
                if (! contains(b, x, y) || (y < b.y + L::gridTitleH && x >= b.x + b.w - 28.0f - L::rowH * 0.5f))
                {
                    touchScroll_.cancel();
                    touchIdx_ = -1;
                    cancel();
                    return true;
                }
                for (int g = 0; g < kGroupCount; ++g)
                {
                    if (contains(tabRect(g), x, y))
                    {
                        touchScroll_.cancel();
                        touchIdx_ = -1;
                        selectGroup(static_cast<FxGroup>(g));
                        return true;
                    }
                }
                if (contains(clearBtnRect(), x, y))
                {
                    touchScroll_.cancel();
                    touchIdx_ = -1;
                    focus_ = 0;
                    chooseOriginal(0);
                    return true;
                }
                touchScroll_.begin(y, 88.0f);
                touchIdx_ = -1;
                for (int s = 0; s < kPerPage; ++s)
                {
                    const int idx = page() * kPerPage + s;
                    if (idx < n && contains(cellRect(s), x, y))
                    {
                        touchIdx_ = idx;
                        break;
                    }
                }
                return true;
            }
            if (e.value == touch::kDrag)
            {
                if (! touchScroll_.active())
                    return false;
                const bool shift = state != nullptr && state->shift;
                const auto sr = touchScroll_.move(y, shift);
                if (sr.dragging && sr.deltaRows != 0 && ! filtered_.empty())
                    focus_ = std::clamp(std::max(0, focus_ - 1) + sr.deltaRows * kColumns, 0, n - 1) + 1;
                return true;
            }
            if (e.value == touch::kUp)
            {
                if (! touchScroll_.active())
                    return false;
                const auto sr = touchScroll_.end();
                const int idx = touchIdx_;
                touchIdx_ = -1;
                if (sr.wasCleanTap && idx >= 0 && idx < n)
                {
                    focus_ = idx + 1;
                    chooseOriginal(filtered_[static_cast<std::size_t>(idx)]);
                }
                return true;
            }
        }
        return false;
    }

    bool textKey(TextKey k) override
    {
        const int n = static_cast<int>(filtered_.size());
        const int total = totalNav();
        switch (k)
        {
        case TextKey::Left:
            focus_ = (focus_ - 1 + total) % total;
            return true;
        case TextKey::Right:
            focus_ = (focus_ + 1) % total;
            return true;
        case TextKey::Up:
            if (focus_ <= 1)
                focus_ = 0;
            else
                focus_ = std::max(1, focus_ - kColumns);
            return true;
        case TextKey::Down:
            if (focus_ == 0 && ! filtered_.empty())
                focus_ = 1;
            else if (! filtered_.empty())
                focus_ = std::min(n, focus_ + kColumns);
            return true;
        case TextKey::Tab:
            selectGroup(static_cast<FxGroup>((static_cast<int>(activeGroup_) + 1) % kGroupCount));
            return true;
        case TextKey::Return:
            if (focus_ == 0 || focus_ - 1 >= n)
                chooseOriginal(0);
            else
                chooseOriginal(filtered_[static_cast<std::size_t>(focus_ - 1)]);
            return true;
        case TextKey::Escape:
            cancel();
            return true;
        default:
            return false;
        }
    }

private:
    void selectGroup(FxGroup g)
    {
        if (activeGroup_ == g)
            return;
        activeGroup_ = g;
        rebuildFilter(true);
    }

    void rebuildFilter(bool preferFirstEffect)
    {
        filtered_.clear();
        touchIdx_ = -1;
        int found = -1;
        for (std::size_t i = 1; i < list_.size(); ++i)
        {
            if (list_[i].group == activeGroup_)
            {
                if (current_ > 0 && static_cast<int>(i) == current_)
                    found = static_cast<int>(filtered_.size());
                filtered_.push_back(static_cast<int>(i));
            }
        }
        if (found >= 0)
            focus_ = found + 1;
        else if (current_ == 0 && ! preferFirstEffect)
            focus_ = 0;
        else if (! filtered_.empty())
            focus_ = 1;
        else
            focus_ = 0;
    }

    void chooseOriginal(int origIdx)
    {
        if (closed)
            return;
        closed = true;
        if (origIdx >= 0 && origIdx < static_cast<int>(list_.size()) && list_[static_cast<std::size_t>(origIdx)].picker)
        {
            host_.open("fx.pluginSelect");
        }
        else if (onChoose_)
        {
            onChoose_(origIdx);
        }
    }

    std::span<const FxChoice> list_;
    std::array<int, 3> groupCounts_{};
    std::string note_;
    int current_ = 0;
    ScreenHost& host_;
    std::function<void(int)> onChoose_;
    FxGroup activeGroup_ = FxGroup::Stock;
    std::vector<int> filtered_;
    int focus_ = 0;
    touch::TouchScroll touchScroll_{};
    int touchIdx_ = -1;
};

std::unique_ptr<PopupWidget> makePopupForSlot(ScreenHost& h, FxSlot slot)
{
    const auto* view = h.viewAs<FxSelectView>("fx.select");
    const auto kind = view == nullptr        ? std::span<const FxChoice>(kNoneOnly)
                      : isInsert(slot)       ? view->insert
                      : slot == FxSlot::Send ? view->send
                                             : view->master;
    const auto counts = view == nullptr        ? std::array<int, 3>{}
                        : isInsert(slot)       ? view->insertGroupCounts
                        : slot == FxSlot::Send ? view->sendGroupCounts
                                               : view->masterGroupCounts;
    const int track = h.state().selectedTrack;
    const int rack = std::clamp(h.state().activeScene(), 0, base::kRacks - 1) + 1;
    char note[48];
    const auto tab = slotTab(slot);
    if (isInsert(slot))
        std::snprintf(note, sizeof note, "%.*s \xC2\xB7 R%02d T%02d", static_cast<int>(tab.size()), tab.data(), rack,
                      track);
    else
        std::snprintf(note, sizeof note, "%.*s", static_cast<int>(tab.size()), tab.data());

    const int current = view != nullptr ? view->current[static_cast<std::size_t>(slot)] : 0;
    const auto scope = h.state().trackScope();
    return std::make_unique<FxSelectPopup>(kind, counts, std::string(note), current, h, [&h, slot, scope](int index)
                                           { h.command({"fx.select", static_cast<int>(slot), scope, index}); });
}

std::unique_ptr<PopupWidget> makePopupForDevice(ScreenHost& h, const screens::DeviceSlotView& dv)
{
    const auto* view = h.viewAs<FxSelectView>("fx.select");
    const auto scopeEnum = static_cast<screens::DeviceScope>(dv.scope);
    const auto kind = view == nullptr                             ? std::span<const FxChoice>(kNoneOnly)
                      : scopeEnum == screens::DeviceScope::Master ? view->master
                      : (scopeEnum == screens::DeviceScope::SendA || scopeEnum == screens::DeviceScope::SendB)
                          ? view->send
                          : view->insert;
    const auto counts = view == nullptr                             ? std::array<int, 3>{}
                        : scopeEnum == screens::DeviceScope::Master ? view->masterGroupCounts
                        : (scopeEnum == screens::DeviceScope::SendA || scopeEnum == screens::DeviceScope::SendB)
                            ? view->sendGroupCounts
                            : view->insertGroupCounts;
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
        std::snprintf(note, sizeof note, "R%02d T%02d \xC2\xB7 SLOT %d", dv.rack + 1, dv.bus + 1, dv.unit + 1);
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
    return std::make_unique<FxSelectPopup>(kind, counts, std::string(note), current, h,
                                           [&h, devScope, devUnit](int index)
                                           { h.command({"device.select", devScope, devUnit, index}); });
}

// Fallback slot when opened outside device.matrix / device.fx: resolve from active screen id,
// FxSelectView::busPage, and sessionMemory.effects.busPage before defaulting to FxSlot::Fx1.
FxSlot shownSlot(ScreenHost& h) noexcept
{
    const auto id = h.current().id;
    if (id == "fx.fx2")
        return FxSlot::Fx2;
    if (id == "fx.send")
        return FxSlot::Send;
    if (id == "fx.master")
        return FxSlot::Master;
    if (id == "fx.bus" || id == "fx.masterSend" || id == "mixer")
    {
        if (const auto* view = h.viewAs<FxSelectView>("fx.select");
            view != nullptr && (view->busPage == FxSlot::Send || view->busPage == FxSlot::Master))
            return view->busPage;
        return h.state().sessionMemory.effects.busPage == screens::FxSlot::Master ? FxSlot::Master : FxSlot::Send;
    }
    return FxSlot::Fx1;
}

std::unique_ptr<PopupWidget> makeSelectFx(const PopupSpec&, ScreenHost& h)
{
    if (isDeviceHostScreen(h.current().id))
    {
        if (const auto* dv = h.viewAs<screens::DeviceSlotView>("fx.deviceSlot"))
            return makePopupForDevice(h, *dv);
    }
    return makePopupForSlot(h, shownSlot(h));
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
    const int current = dv != nullptr ? (view != nullptr ? view->deviceCurrent : -1)
                                      : (view != nullptr ? view->current[static_cast<std::size_t>(slot)] : -1);
    req.current = current >= 0 ? current + 1 : 0;
    const auto scope = h.state().trackScope();
    const int devScope = dv != nullptr ? dv->scope : 0;
    const int devUnit = dv != nullptr ? dv->unit : 0;
    const bool useDeviceCmd = dv != nullptr;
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
    static constexpr std::array<std::string_view, base::kRacks> kDuckerSourceTitles = {
        "SOURCE \xC2\xB7 R01", "SOURCE \xC2\xB7 R02", "SOURCE \xC2\xB7 R03", "SOURCE \xC2\xB7 R04",
        "SOURCE \xC2\xB7 R05", "SOURCE \xC2\xB7 R06", "SOURCE \xC2\xB7 R07", "SOURCE \xC2\xB7 R08",
        "SOURCE \xC2\xB7 R09", "SOURCE \xC2\xB7 R10", "SOURCE \xC2\xB7 R11", "SOURCE \xC2\xB7 R12",
        "SOURCE \xC2\xB7 R13", "SOURCE \xC2\xB7 R14", "SOURCE \xC2\xB7 R15", "SOURCE \xC2\xB7 R16",
    };
    const auto scope = h.state().trackScope();
    const int rackIdx = std::clamp(h.state().activeScene(), 0, base::kRacks - 1);
    const int rack1 = rackIdx + 1;
    ListRequest req;
    req.title = kDuckerSourceTitles[static_cast<std::size_t>(rackIdx)];
    req.current = static_cast<int>(std::lround(h.values().get(spec.id, scope)));
    // ListItem holds string views. Keep the displayed names through project edits and the popup's closing fade.
    auto names = std::make_shared<std::array<std::string, base::kTracks>>();
    for (int i = 0; i < base::kTracks; ++i)
    {
        const int track = i + 1;
        const auto& summary = h.state().tracks[static_cast<std::size_t>(i)];
        auto& name = (*names)[static_cast<std::size_t>(i)];
        char prefix[24];
        std::snprintf(prefix, sizeof prefix, "R%02d T%02d", rack1, track);
        name = prefix;
        if (! summary.name.empty())
        {
            name.push_back(' ');
            name.append(summary.name);
        }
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
    static constexpr std::array<std::string_view, 24> kDuckerSourceKeys = {
        "fx1.ducker.type1",    "fx2.ducker.type1",    "trk2.ducker.type1",   "trk3.ducker.type1",
        "trk4.ducker.type1",   "trk5.ducker.type1",   "rack0.ducker.type1",  "rack1.ducker.type1",
        "rack2.ducker.type1",  "rack3.ducker.type1",  "send.ducker.type1",   "senda1.ducker.type1",
        "senda2.ducker.type1", "senda3.ducker.type1", "sendb0.ducker.type1", "sendb1.ducker.type1",
        "sendb2.ducker.type1", "sendb3.ducker.type1", "master.ducker.type1", "mst1.ducker.type1",
        "mst2.ducker.type1",   "mst3.ducker.type1",   "mst4.ducker.type1",   "mst5.ducker.type1",
    };
    for (const std::string_view key : kDuckerSourceKeys)
        r.add({.kind = PopupSpec::Kind::List, .id = key, .title = "SOURCE", .create = &makeDuckerSource});
}
} // namespace gui::popups
