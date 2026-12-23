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

bool EffectPanel::handle(const hal::ControlEvent& e, UiContext& ctx)
{
    if (host_ == nullptr)
        return false;
    refresh();
    if (isPlugin() && (! deviceMode_ || deviceActiveInMode()) && touch::isTouch(e) && e.value == touch::kDown)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (contains(hitArea(presetsRect()), x, y))
            return cancelTouchGestures(), activateTarget(Target::Presets), true;
        if (plugin().screen && contains(hitArea(editorModeRect()), x, y))
            return cancelTouchGestures(), activateTarget(Target::Editor), true;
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
    if (! touch::isTouch(e))
        return false;
    if (reorderSourceSlot_ >= 0 && (e.value == touch::kDrag || e.value == touch::kUp))
    {
        if (e.value == touch::kDrag)
        {
            const float fx = touch::x(e);
            reorderFingerX_ = fx;
            const auto res = chainReorder_.move(fx);
            reorderTargetSlot_ = res.targetSlot;
            return true;
        }
        const auto* dv = deviceView();
        const auto res = chainReorder_.end();
        reorderSourceSlot_ = -1;
        reorderTargetSlot_ = -1;
        reorderFingerX_ = 0.0f;
        reorderStartX_ = 0.0f;
        if (res.committed && dv != nullptr && res.sourceSlot != res.targetSlot)
            host_->command({"device.move", dv->scope, res.sourceSlot, res.targetSlot});
        else if (res.wasCleanTap && dv != nullptr && res.sourceSlot >= 0)
            host_->command({"device.selectUnit", dv->scope, res.sourceSlot, dv->rack + 1});
        return true;
    }
    if (visualDragMode_ != VisualDragMode::None && (e.value == touch::kDrag || e.value == touch::kUp))
        return handleVisualTouch(e, ctx);
    if (e.value != touch::kDown)
        return false;
    cancelTouchGestures();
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
        if (contains(hitArea(kDevScTap), x, y))
            return cycleDeviceSidechainTap(), true;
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
            const bool populated = sum != nullptr
                                       ? ! fxIsNone(sum->effect)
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
                const float pitch = cap <= 4 ? 312.0f : 208.0f;
                chainReorder_.begin(x, slotIdx, pitch, cap);
                reorderSourceSlot_ = slotIdx;
                reorderTargetSlot_ = slotIdx;
                reorderStartX_ = x;
                reorderFingerX_ = x;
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
    // Legacy screens only: drag on a knob glyph turns its strip column (PR-D2 D-05 removes circular knobs in
    // DeviceView).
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
    if (! editing() && visual_ && ! fxIsNone(slot().effect) && contains(visual_->bounds(), x, y))
        return handleVisualTouch(e, ctx);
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

    static constexpr std::array<std::string_view, base::kTracks> kTrackLabels{
        "TRACK T01", "TRACK T02", "TRACK T03", "TRACK T04", "TRACK T05", "TRACK T06", "TRACK T07", "TRACK T08",
        "TRACK T09", "TRACK T10", "TRACK T11", "TRACK T12", "TRACK T13", "TRACK T14", "TRACK T15", "TRACK T16"};
    static constexpr std::array<std::string_view, base::kRacks> kRackBusLabels{
        "RACK 01", "RACK 02", "RACK 03", "RACK 04", "RACK 05", "RACK 06", "RACK 07", "RACK 08",
        "RACK 09", "RACK 10", "RACK 11", "RACK 12", "RACK 13", "RACK 14", "RACK 15", "RACK 16"};
    static constexpr std::array<std::string_view, base::kRacks> kRackPickLabels{
        "R01", "R02", "R03", "R04", "R05", "R06", "R07", "R08", "R09", "R10", "R11", "R12", "R13", "R14", "R15", "R16"};
    static constexpr std::array<std::string_view, base::kRacks> kCrossRackTitles{
        "R01 TRACK", "R02 TRACK", "R03 TRACK", "R04 TRACK", "R05 TRACK", "R06 TRACK", "R07 TRACK", "R08 TRACK",
        "R09 TRACK", "R10 TRACK", "R11 TRACK", "R12 TRACK", "R13 TRACK", "R14 TRACK", "R15 TRACK", "R16 TRACK"};
    static constexpr std::array<std::string_view, base::kTracks> kCrossTrackLabels{
        "T01", "T02", "T03", "T04", "T05", "T06", "T07", "T08", "T09", "T10", "T11", "T12", "T13", "T14", "T15", "T16"};
    constexpr int kOtherRackSentinel = -1;

    const int activeTap = static_cast<int>(dv->sidechainTap) & 0x3;
    const int curScRack = dv->sidechainRack;
    const int curScIndex = dv->sidechainIndex;
    const int curScKind = dv->sidechainKind;

    ListRequest req;
    req.title = "SIDECHAIN SOURCE";
    req.items.reserve(1 + base::kTracks + 1 + base::kRacks + 3);
    req.items.push_back({"OFF", {}, {}, 0});
    for (int t = 0; t < base::kTracks; ++t)
        req.items.push_back(
            {kTrackLabels[static_cast<std::size_t>(t)], {}, {}, packSidechainPayload(1, t, activeTap, 0)});
    req.items.push_back({"OTHER RACK TRACK...", {}, {}, kOtherRackSentinel});
    for (int r = 0; r < base::kRacks; ++r)
        req.items.push_back(
            {kRackBusLabels[static_cast<std::size_t>(r)], {}, {}, packSidechainPayload(2, r, activeTap, 0)});
    req.items.push_back({"SEND A", {}, {}, packSidechainPayload(3, 0, activeTap, 0)});
    req.items.push_back({"SEND B", {}, {}, packSidechainPayload(3, 1, activeTap, 0)});
    req.items.push_back({"MASTER", {}, {}, packSidechainPayload(4, 0, activeTap, 0)});

    if (curScKind == 0)
        req.current = 0;
    else if (curScKind == 1 && curScRack < 0)
        req.current = 1 + std::clamp(curScIndex, 0, base::kTracks - 1);
    else if (curScKind == 1 && curScRack >= 0)
        req.current = 1 + base::kTracks;
    else if (curScKind == 2)
        req.current = 1 + base::kTracks + 1 + std::clamp(curScIndex, 0, base::kRacks - 1);
    else if (curScKind == 3)
        req.current = 1 + base::kTracks + 1 + base::kRacks + (curScIndex == 1 ? 1 : 0);
    else if (curScKind == 4)
        req.current = 1 + base::kTracks + 1 + base::kRacks + 2;

    ScreenHost* h = host_;
    const int scope = dv->scope;
    const int unit = dv->unit;
    req.onChoose = [h, scope, unit, activeTap, curScKind, curScRack, curScIndex](int, const ListItem& it)
    {
        if (it.value != kOtherRackSentinel)
        {
            h->command({"device.setSidechain", scope, unit, it.value});
            return;
        }
        ListRequest rackReq;
        rackReq.title = "SIDECHAIN RACK";
        rackReq.items.reserve(base::kRacks);
        for (int r = 0; r < base::kRacks; ++r)
            rackReq.items.push_back({kRackPickLabels[static_cast<std::size_t>(r)], {}, {}, r});
        if (curScKind == 1 && curScRack >= 0 && curScRack < base::kRacks)
            rackReq.current = curScRack;
        rackReq.onChoose = [h, scope, unit, activeTap, curScKind, curScRack, curScIndex](int, const ListItem& rackIt)
        {
            const int chosenRack = std::clamp(rackIt.value, 0, base::kRacks - 1);
            ListRequest trackReq;
            trackReq.title = kCrossRackTitles[static_cast<std::size_t>(chosenRack)];
            trackReq.items.reserve(base::kTracks);
            for (int t = 0; t < base::kTracks; ++t)
                trackReq.items.push_back({kCrossTrackLabels[static_cast<std::size_t>(t)],
                                          {},
                                          {},
                                          packSidechainPayload(1, t, activeTap, chosenRack + 1)});
            if (curScKind == 1 && curScRack == chosenRack)
                trackReq.current = std::clamp(curScIndex, 0, base::kTracks - 1);
            trackReq.onChoose = [h, scope, unit](int, const ListItem& trkIt)
            { h->command({"device.setSidechain", scope, unit, trkIt.value}); };
            h->showList(std::move(trackReq));
        };
        h->showList(std::move(rackReq));
    };
    host_->showList(std::move(req));
}

void EffectPanel::cycleDeviceSidechainTap()
{
    const auto* dv = deviceView();
    if (dv == nullptr || host_ == nullptr || dv->sidechainKind == 0)
        return;
    const int nextTap = (static_cast<int>(dv->sidechainTap) + 1) % 3;
    const int rackPlusOne = dv->sidechainRack >= 0 ? (dv->sidechainRack + 1) : 0;
    const int payload = packSidechainPayload(dv->sidechainKind, dv->sidechainIndex, nextTap, rackPlusOne);
    host_->command({"device.setSidechain", dv->scope, dv->unit, payload});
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
    case Target::SidechainTap:
        cycleDeviceSidechainTap();
        return;
    case Target::Afs:
        host_->open("mixer.afs");
        return;
    case Target::ChainCard:
        if (const auto* dv = deviceView())
        {
            const auto* chain = deviceChainView();
            const auto* scopeView = chainScopeFor(chain, dv->scope);
            const DeviceSlotSummary* sum = (scopeView != nullptr && sub >= 0 && sub < base::kTrackChainMax)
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
        host_->command({"fx.plugin.editor", static_cast<int>(slot_), host_->state().trackScope(), editing() ? 0 : 1});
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
