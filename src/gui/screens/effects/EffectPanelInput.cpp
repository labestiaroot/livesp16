#include "gui/screens/effects/EffectPanel.h"

#include "gui/core/Touch.h"
#include "gui/widgets/PresetBrowser.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace gui::screens::effects_detail
{
namespace
{
using Kind = hal::ControlEvent::Kind;
} // namespace

bool EffectPanel::handle(const hal::ControlEvent& e, UiContext&)
{
    if (host_ == nullptr)
        return false;
    refresh();
    if (isPlugin() && (! deviceMode_ || deviceActiveInMode()) && touch::isTouch(e) && e.value == touch::kDown)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (contains(hitArea(presetsRect()), x, y))
            return activateTarget(Target::Presets), true;
        if (plugin().screen && contains(hitArea(editorModeRect()), x, y))
            return activateTarget(Target::Editor), true;
    }
    if (editing() && editorInput(e))
        return true;
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
    {
        const int n = focusCount();
        focus_ = std::clamp(focus_ < 0 ? (e.value > 0 ? e.value - 1 : 0) : focus_ + e.value, 0, std::max(0, n - 1));
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        activate(focus_ < 0 ? 0 : focus_);
        return true;
    }
    if (! touch::isTouch(e) || e.value != touch::kDown)
        return false;
    const float x = touch::x(e), y = touch::y(e);
    if (deviceMode_)
    {
        const auto* dv = deviceView();
        const int hitTab = FolderTabs::hitTest(deviceTabsModel(dv), x, y);
        if (hitTab >= 0 && hitTab < static_cast<int>(kDeviceScopeTabs.size()))
        {
            const auto scope = kDeviceScopeTabs[static_cast<std::size_t>(hitTab)].scope;
            host_->command({"device.setScope", static_cast<int>(scope), 0, 0});
            return true;
        }
        if (contains(hitArea(kDevMoveLeft), x, y))
        {
            if (dv != nullptr && dv->unit > 0)
                host_->command({"device.move", dv->scope, dv->unit, dv->unit - 1});
            return true;
        }
        if (contains(hitArea(kDevMoveRight), x, y))
        {
            if (dv != nullptr && dv->unit + 1 < dv->capacity)
                host_->command({"device.move", dv->scope, dv->unit, dv->unit + 1});
            return true;
        }
        if (contains(hitArea(kDevAdd), x, y))
            return openDeviceSelectFx(), true;
        if (contains(hitArea(kDevDel), x, y))
        {
            if (dv != nullptr)
                host_->command({"device.remove", dv->scope, dv->unit, 0});
            return true;
        }
        if (contains(hitArea(kDevSc), x, y))
            return openDeviceSidechainPicker(), true;
        if (contains(hitArea(kDevAfs), x, y))
        {
            host_->open("mixer.afs");
            return true;
        }
        const auto* chain = deviceChainView();
        const int scope = dv != nullptr ? dv->scope : static_cast<int>(DeviceScope::Track);
        const auto* scopeView = chainScopeFor(chain, scope);
        const int cap = std::clamp(scopeView != nullptr ? scopeView->capacity
                                                        : (dv != nullptr ? dv->capacity : base::kTrackChainMax),
                                   1, base::kTrackChainMax);
        for (int slotIdx = 0; slotIdx < cap; ++slotIdx)
        {
            const DeviceSlotSummary* sum =
                scopeView != nullptr ? &scopeView->slots[static_cast<std::size_t>(slotIdx)] : nullptr;
            if (sum != nullptr && ! sum->available)
                continue;
            if (! contains(devCardRect(cap, slotIdx), x, y))
                continue;
            const bool populated =
                sum != nullptr ? ! fxIsNone(sum->effect)
                               : (dv != nullptr && slotIdx == dv->unit && ! fxIsNone(dv->slot.effect));
            if (dv != nullptr)
            {
                if (populated && contains(devCardBypassRect(cap, slotIdx), x, y))
                {
                    host_->command({"device.toggleBypass", dv->scope, slotIdx, dv->rack + 1});
                    return true;
                }
                if (! populated)
                {
                    host_->command({"device.selectUnit", dv->scope, slotIdx, dv->rack + 1});
                    openChainSelectGrid(dv->scope, slotIdx, fxChoicesForScope(dv->scope), {});
                    return true;
                }
                host_->command({"device.selectUnit", dv->scope, slotIdx, dv->rack + 1});
            }
            return true;
        }
        if (! deviceActiveInMode())
        {
            if (contains(hitArea(bannerButtonRect()), x, y))
            {
                if (dv != nullptr)
                    host_->command({"fx.setMode", scene() - 1, dv->scope == 0 ? 2 : 1, 0});
                return true;
            }
            return false;
        }
        if (fxIsNone(slot().effect))
            return false;
        if (showsPage() && contains(optionRect(0), x, y))
            return activateTarget(Target::PluginPage), true;
    }
    else
    {
        const bool bus = ! fxIsInsert(slot_);
        if (contains(hitArea(kSelectFx), x, y))
            return activate(0), true;
        if (contains(hitArea(kBypass), x, y))
            return activate(1), true;
        if (bus && contains(hitArea(kBusPage), x, y))
            return activate(2, x), true;
        if (bus && ! fxActive(slot_, mode()))
        {
            if (contains(hitArea(kBannerButton), x, y))
                return activate(headerCount()), true;
            return false;
        }
        if (showsPage() && contains(optionRect(0), x, y))
            return activateTarget(Target::PluginPage), true;
    }
    int index = headerCount();
    for (int c = 0; c < kKnobs; ++c)
    {
        const int oi = cellOption_[static_cast<std::size_t>(c)];
        if (oi < 0)
            continue;
        if (contains(optionRect(c), x, y))
            return activate(index, x), true;
        ++index;
    }
    // Legacy screens only: drag on a knob glyph turns its strip column (PR-D2 D-05 removes circular knobs in DeviceView).
    if (! deviceMode_)
    {
        for (int n = 0; n < kKnobs; ++n)
            if (columns_[static_cast<std::size_t>(n)] != nullptr && std::fabs(x - knobX(n)) <= kKnobR + 8 &&
                std::fabs(y - kKnobY) <= kKnobR + 8)
            {
                host_->dragColumn(n);
                return true;
            }
    }
    return false;
}

void EffectPanel::selectBusPage(FxSlot page)
{
    if (mode() != FxMode::Both) // parity modes: the segment also sets the mode (UID-839)
        host_->command({"fx.setMode", scene() - 1, page == FxSlot::Send ? 1 : 2, 0});
    slot_ = page;
    if (page == FxSlot::Master)
        sendB_ = false;
    if (host_ != nullptr)
    {
        host_->state().sessionMemory.effects.busPage = page;
        host_->state().sessionMemory.effects.sendB = sendB_;
    }
    const int idx = page == FxSlot::Master ? 1 : (sendB_ ? 2 : 0);
    host_->command({"mixer.busPage", idx}); // MIXER's view follows the page
    bound_ = false;
    refresh();
}

void EffectPanel::openChainSelectGrid(int scope, int unit, std::span<const popups::FxChoice> choices,
                                      std::string_view curEffect)
{
    if (host_ == nullptr)
        return;
    GridRequest req;
    req.title = "SELECT FX";
    int curIdx = 0;
    auto pickerFlags = std::make_shared<std::vector<bool>>();
    pickerFlags->reserve(choices.size());
    for (std::size_t i = 0; i < choices.size(); ++i)
    {
        const auto& c = choices[i];
        req.items.push_back({c.label, c.icon, true});
        pickerFlags->push_back(c.picker);
        if (! curEffect.empty() && c.icon == curEffect)
            curIdx = static_cast<int>(i);
    }
    req.current = curIdx;
    ScreenHost* h = host_;
    req.onChoose = [h, scope, unit, pickerFlags](int index)
    {
        if (index >= 0 && index < static_cast<int>(pickerFlags->size()) &&
            (*pickerFlags)[static_cast<std::size_t>(index)])
            h->open("fx.pluginSelect");
        else
            h->command({"device.select", scope, unit, index});
    };
    host_->showGrid(std::move(req));
}

void EffectPanel::openDeviceSelectFx()
{
    const auto* dv = deviceView();
    if (dv == nullptr || host_->viewAs<popups::FxSelectView>("fx.select") == nullptr)
        return;
    openChainSelectGrid(dv->scope, dv->unit, fxChoicesForScope(dv->scope), dv->slot.effect);
}

void EffectPanel::openDeviceSidechainPicker()
{
    const auto* dv = deviceView();
    if (dv == nullptr || host_ == nullptr)
        return;
    ListRequest req;
    req.title = "SIDECHAIN SOURCE";
    const auto packSidechain = [](int kind, int index, int rackPlusOne) noexcept
    { return kind + (index * base::kTracks) + (rackPlusOne * 4096); };
    auto labels = std::make_shared<std::array<std::string, base::kTracks + base::kRacks>>();
    req.items.push_back({"NONE", {}, {}, 0});
    const int curRack = dv->rack & (base::kRacks - 1);
    for (int t = 0; t < base::kTracks; ++t)
    {
        const int packed = packSidechain(1, t, curRack + 1);
        auto& s = (*labels)[static_cast<std::size_t>(t)];
        s = "TRACK " + std::to_string(t + 1);
        req.items.push_back({s, {}, {}, packed});
    }
    for (int r = 0; r < base::kRacks; ++r)
    {
        const int packed = packSidechain(2, r, 0);
        auto& s = (*labels)[static_cast<std::size_t>(base::kTracks + r)];
        s = "RACK " + std::to_string(r + 1);
        req.items.push_back({s, {}, {}, packed});
    }
    req.items.push_back({"SEND A", {}, {}, packSidechain(3, 0, 0)});
    req.items.push_back({"SEND B", {}, {}, packSidechain(3, 1, 0)});
    req.items.push_back({"MASTER", {}, {}, packSidechain(4, 0, 0)});
    ScreenHost* h = host_;
    const int scope = dv->scope;
    const int unit = dv->unit;
    req.onChoose = [h, scope, unit, labels](int, const ListItem& it)
    { h->command({"device.setSidechain", scope, unit, it.value}); };
    host_->showList(std::move(req));
}

void EffectPanel::activateOption(int oi, float x)
{
    const auto& o = slot().options[static_cast<std::size_t>(oi)];
    const auto& spec = *optionSpecs_[static_cast<std::size_t>(oi)];
    const float v = value(o.key);
    switch (o.control)
    {
    case Control::Toggle:
        setValue(o.key, v >= 0.5f ? 0.0f : 1.0f); // SYNC: the view swaps the rate/time columns (UID-830)
        break;
    case Control::Segmented:
    {
        const int n = segmentLabels(spec);
        int i = (enumIndex(spec, v) + 1) % std::max(n, 1); // push steps to the next segment
        if (x >= 0)
        {
            const auto r = optionRect(o.cell);
            i = std::clamp(static_cast<int>((x - r.x) / (r.w / static_cast<float>(n))), 0, n - 1);
        }
        setValue(o.key, spec.minValue + static_cast<float>(i));
        break;
    }
    case Control::Selector:
        host_->showOptionList(o.key);
        break;
    case Control::None:
        break;
    }
}

void EffectPanel::activateTarget(Target t)
{
    const int base = deviceMode_ ? (kDeviceHeaderFixed + deviceChainCap()) : (fxIsInsert(slot_) ? 2 : 3);
    if (t == Target::Presets)
        focus_ = base;
    else if (t == Target::Editor)
        focus_ = base + 1;
    else if (t == Target::PluginPage)
        focus_ = base + 1 + (plugin().screen ? 1 : 0);
    activate(focus_);
}

// EDITOR: the plug-in's screen takes the selector and the touches inside it (the header stays the panel's).
bool EffectPanel::editorInput(const hal::ControlEvent& e)
{
    const int scope = host_->state().trackScope();
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        return host_->command({"fx.plugin.selector", 0, e.value, scope});
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        return host_->command({"fx.plugin.selector", 1, 0, scope});
    if (! touch::isTouch(e))
        return false;
    const auto* pv = pluginView();
    const float x = touch::x(e), y = touch::y(e);
    const RectF r = pv != nullptr ? editorRect(pv->width, pv->height) : editorZone();
    if (e.value == touch::kDown)
        editorTouch_ = contains(r, x, y); // (the bands beside or above a fitted screen are not the plug-in's)
    if (! editorTouch_ || pv == nullptr || pv->width <= 0 || pv->height <= 0)
        return false;
    const int phase = e.value == touch::kDown ? 0 : (e.value == touch::kDrag ? 1 : 2);
    const int px = std::clamp(static_cast<int>((x - r.x) * static_cast<float>(pv->width) / r.w), 0, pv->width - 1);
    const int py = std::clamp(static_cast<int>((y - r.y) * static_cast<float>(pv->height) / r.h), 0, pv->height - 1);
    host_->command({"fx.plugin.touch", phase, px, py});
    editorTouch_ = phase != 2;
    return true;
}

void EffectPanel::activate(int index, float x)
{
    focus_ = index;
    int sub = 0;
    switch (focusTargetAt(index, sub))
    {
    case Target::ScopeTab:
        if (sub >= 0 && sub < static_cast<int>(kDeviceScopeTabs.size()))
            host_->command(
                {"device.setScope", static_cast<int>(kDeviceScopeTabs[static_cast<std::size_t>(sub)].scope), 0, 0});
        return;
    case Target::MoveLeft:
        if (const auto* dv = deviceView(); dv != nullptr && dv->unit > 0)
            host_->command({"device.move", dv->scope, dv->unit, dv->unit - 1});
        return;
    case Target::MoveRight:
        if (const auto* dv = deviceView(); dv != nullptr && dv->unit + 1 < dv->capacity)
            host_->command({"device.move", dv->scope, dv->unit, dv->unit + 1});
        return;
    case Target::DeleteFx:
        if (const auto* dv = deviceView(); dv != nullptr && ! fxIsNone(slot().effect))
            host_->command({"device.remove", dv->scope, dv->unit, 0});
        return;
    case Target::Sidechain:
        openDeviceSidechainPicker();
        return;
    case Target::Afs:
        host_->open("mixer.afs");
        return;
    case Target::ChainCard:
        if (const auto* dv = deviceView())
        {
            const auto* chain = deviceChainView();
            const auto* scopeView = chainScopeFor(chain, dv->scope);
            const DeviceSlotSummary* sum =
                (scopeView != nullptr && sub >= 0 && sub < base::kTrackChainMax)
                    ? &scopeView->slots[static_cast<std::size_t>(sub)]
                    : nullptr;
            if (sum != nullptr && ! sum->available)
                return;
            const bool populated =
                sum != nullptr ? ! fxIsNone(sum->effect) : (sub == dv->unit && ! fxIsNone(dv->slot.effect));
            if (! populated)
            {
                host_->command({"device.selectUnit", dv->scope, sub, dv->rack + 1});
                openChainSelectGrid(dv->scope, sub, fxChoicesForScope(dv->scope), {});
            }
            else if (sub != dv->unit)
            {
                host_->command({"device.selectUnit", dv->scope, sub, dv->rack + 1});
            }
            else
            {
                host_->command({"device.toggleBypass", dv->scope, sub, dv->rack + 1});
            }
        }
        return;
    case Target::Presets: // the PRESETS browser over this slot's presets (the plug-in's)
        editorTouch_ = false;
        openPresetBrowser(*host_, presetSource());
        return;
    case Target::Editor:
        editorTouch_ = false;
        if (deviceMode_)
        {
            if (const auto* dv = deviceView())
                host_->command({"device.plugin.editor", dv->globalSlot, dv->rack, editing() ? 0 : 1});
            return;
        }
        host_->command(
            {"fx.plugin.editor", static_cast<int>(slot_), host_->state().trackScope(), editing() ? 0 : 1});
        return;
    case Target::PluginPage:
        if (deviceMode_)
        {
            if (const auto* dv = deviceView())
                host_->command({"device.plugin.page", dv->globalSlot, dv->rack, 1});
            return;
        }
        host_->command({"fx.plugin.page", static_cast<int>(slot_), host_->state().trackScope(), 1});
        return;
    case Target::SelectFx:
        if (deviceMode_)
        {
            openDeviceSelectFx();
            return;
        }
        if (sendB_ && slot_ == FxSlot::Send)
        {
            if (const auto* sel = host_->viewAs<popups::FxSelectView>("fx.select"))
                openChainSelectGrid(static_cast<int>(DeviceScope::SendB), 0, sel->send, slot().effect);
            return;
        }
        host_->open("fx.select");
        return;
    case Target::Bypass:
        if (deviceMode_)
        {
            if (const auto* dv = deviceView())
                host_->command({"device.toggleBypass", dv->scope, dv->unit, dv->rack + 1});
            return;
        }
        if (sendB_ && slot_ == FxSlot::Send)
        {
            host_->command({"device.toggleBypass", static_cast<int>(DeviceScope::SendB), 0, 0});
            return;
        }
        host_->command({"fx.toggleBypass", static_cast<int>(slot_), scene() - 1, track() - 1});
        return;
    case Target::BusPage:
        if (x >= 0)
            selectBusPage(x < kBusPage.x + kBusPage.w / 2 ? FxSlot::Master : FxSlot::Send);
        else
            selectBusPage(slot_ == FxSlot::Send ? FxSlot::Master : FxSlot::Send);
        return;
    case Target::Banner:
        if (deviceMode_)
        {
            if (const auto* dv = deviceView())
                host_->command({"fx.setMode", scene() - 1, dv->scope == 0 ? 2 : 1, 0});
            return;
        }
        host_->command({"fx.setMode", scene() - 1, slot_ == FxSlot::Send ? 1 : 2, 0});
        return;
    case Target::OptionCell:
    {
        int k = sub;
        for (int c = 0; c < kKnobs; ++c)
        {
            const int oi = cellOption_[static_cast<std::size_t>(c)];
            if (oi < 0)
                continue;
            if (k-- == 0)
            {
                activateOption(oi, x);
                return;
            }
        }
        return;
    }
    }
}
} // namespace gui::screens::effects_detail
