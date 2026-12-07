// The effect screens (screens/effects.md "Layout"; 03-ui/screens.md UI-260…268; v1 ui/screens/effects and
// ui/widgets/EffectPanel): FX1 / FX2 insert pages under TRACK MENU, each a full-width EffectPanel body. The strip
// descriptor carries only the tab: the panel binds the six columns to the slot's current effect (UID-125, UID-826).
//   track.fx1 / track.fx2: Full template, track context bar, breadcrumb HOME › TRACK MENU › FX1.
//   mixer.busFx: MIXER's MASTER/SEND FX page (FX SETTING › TYPE): Full template, menu context bar, breadcrumb
//     HOME › MIXER › MASTER/SEND FX; BACK returns to MIXER. The body factory picks the bus page for it.
//
// EffectPanel (components/visuals.md "EffectPanel"; UID-825…842): the one panel every effect in every slot is edited
// on, generated from what the "fx.slots" view says of the slot's effect — no effect has a bespoke screen (UID-217).
// Geometry: panel 16,152,1248×456; header (40 lpx icon, slot caption, name, MIX hint, MASTER | SEND on the bus page,
// BYPASS, SELECT FX); option cells x = 24 + 208·(n−1), y 240, 192 × 80; visual zone 32,336,1216×152; six knob glyphs
// centred (120 + 208·(n−1), 548), Ø 72. Nothing re-flows between effects (UID-003).
//   - knob n = the view's columns[n−1]; "" = empty column and glyph; the strip is rebound to them (tab FX1 / FX2 /
//     SEND FX / MASTER FX);
//   - options: Toggle, Segmented (caption on a hairline) or OptionSelector (the parameter's custom picker or enum list);
//   - SELECT FX: popup `fx.select` (the grid of the slot shown); BYPASS: command `fx.toggleBypass`; MASTER | SEND and
//     the bus banner's USE …: command `fx.setMode`. effects/Commands.md.
//   - the visual zone (UID-834/835): the slot's visual kind (lfoCurve, eqCurve, filterCurve, delayTaps, decayCurve,
//     meters, duckEnvelope, pitchSplice; effects/visuals/) drawn from the knob values through the kind's adapter;
//     its live parts (IN/OUT/GR, the duck dot and SOURCE flash, the LIMIT LED) read view "fx.live" of the slot the
//     panel asks the engine to meter (command `fx.meter` on every rebind).
// Rotary focus order: SELECT FX → BYPASS → MASTER | SEND → option cells left to right; push activates.
//
// A PLUGIN slot (view "fx.plugin", FxPluginView.h; freesp16 PR #16's panel): the header names the hosted plug-in
// (caption PLUGIN UNAVAILABLE while it does not run); PRESETS (kPresets) opens the plug-in's presets, the tracks' list
// (gui/screens/plugin/PluginPresets.h) over the slot's source in "fx.plugin"; with a screen, EDITOR | SLOT MIX (command
// fx.plugin.editor). SLOT MIX: a PAGE cell (the encoders' remote-control page; push / tap: the next,
// command fx.plugin.page), the meters, knobs 1–5 on the page's slots 1–5 and knob 6 = MIX (the app's columns). EDITOR:
// the plug-in's screen in kEditor at its aspect ratio, fitted and centred (touch: fx.plugin.touch in its pixels; the
// selector turns and pushes it: fx.plugin.selector) and the encoders on slots 1–6; the app closes it when the page
// goes. Focus order after BYPASS / MASTER | SEND: PRESETS, EDITOR, PAGE.
#include "gui/screens/effects/FxPluginView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualModel.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/PresetBrowser.h"
#include "gui/widgets/Segmented.h"
#include "gui/widgets/Toggle.h"
#include "gui/widgets/TrackTile.h"

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;
using Control = FxOptionView::Control;
constexpr int kKnobs = base::kKnobs;
constexpr int kMaxSegments = 8; // a Segmented option shows at most this many items

constexpr RectF kPanel{16, layout::contentTop, 1248, layout::contentH};
constexpr RectF kBanner{24, 240, 1216, 80};
constexpr RectF kBannerButton{1032, 252, 192, 56};
constexpr RectF kDeviceBanner{24, 268, 1216, 64};
constexpr RectF kDeviceBannerButton{1032, 276, 192, 48};
constexpr RectF kSelectFx{1056, 160, 192, 56}, kBypass{896, 160, 144, 56}, kBusPage{640, 160, 240, 56};
constexpr RectF kMixHint{400, 172, 224, 32};
constexpr RectF kPresets{312, 160, 144, 56}, kEditorMode{470, 160, 152, 56}; // PLUGIN
constexpr RectF kEditor{16, 236, 1248, 372};                                 // the plug-in's screen's zone
// The plug-in's w x h screen in kEditor: at its own aspect ratio, as large as it fits, centred (the rectangle drawn and
// the one touches are mapped from). The zone is 780 x 232.5 panel pixels: a 780 x 285 screen is shown a little smaller.
RectF editorRect(int w, int h) noexcept
{
    if (w <= 0 || h <= 0)
        return kEditor;
    const float s = std::min(kEditor.w / static_cast<float>(w), kEditor.h / static_cast<float>(h));
    const float dw = s * static_cast<float>(w), dh = s * static_cast<float>(h);
    return {kEditor.x + (kEditor.w - dw) / 2, kEditor.y + (kEditor.h - dh) / 2, dw, dh};
}
constexpr float kOptionY = 240, kOptionH = 80, kKnobY = fxvis::kKnobY, kKnobR = fxvis::kKnobR; // knobs on the bottom
constexpr std::string_view kBusItems[] = {"MASTER", "SEND"};
constexpr std::string_view kBusItemsSendB[] = {"MASTER", "SEND B"};
struct DeviceScopeTab
{
    std::string_view label;
    DeviceScope scope;
};
constexpr std::array<DeviceScopeTab, 5> kDeviceScopeTabs{{
    {"TRK", DeviceScope::Track},
    {"RCK", DeviceScope::Scene},
    {"SND A", DeviceScope::SendA},
    {"SND B", DeviceScope::SendB},
    {"MST", DeviceScope::Master},
}};
constexpr int kSendBSlotBase = 164;
constexpr bool sameRect(const RectF& a, const RectF& b) noexcept
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}
const DeviceChainScopeView* chainScopeFor(const DeviceChainView* chain, int scope) noexcept
{
    if (chain == nullptr)
        return nullptr;
    switch (static_cast<DeviceScope>(scope))
    {
    case DeviceScope::Master:
        return &chain->scopes[0];
    case DeviceScope::Scene:
        return &chain->scopes[1];
    case DeviceScope::Track:
        return &chain->scopes[2];
    case DeviceScope::SendA:
        return &chain->sendA;
    case DeviceScope::SendB:
        return &chain->sendB;
    }
    return nullptr;
}
constexpr RectF cell(int c0, int span = 1) noexcept
{
    return {24 + 208 * static_cast<float>(c0), kOptionY, 192 + 208 * static_cast<float>(span - 1), kOptionH};
}
constexpr float knobX(int n0) noexcept
{
    return 120 + 208 * static_cast<float>(n0);
}

// Knob glyph (components/visuals.md "KnobGlyph"): Ø 72 (value arc r 33, 4 lpx, 270° from 7:30 to 4:30), body r 26
// surface-3, pointer 3 lpx text-1 from r 8 to r 22. The value arc is a run of 4 lpx dots 2 lpx apart along a cached
// unit circle (no trigonometry per frame).
constexpr float kArcR = 33, kArcW = 4, kBodyR = 26, kStart = 135, kSweep = 270;
constexpr int kArcSteps = 78; // ≈ 2 lpx per dot along the arc
struct ArcTable
{
    std::array<float, kArcSteps + 1> c{}, s{};
    ArcTable()
    {
        for (int i = 0; i <= kArcSteps; ++i)
        {
            const float a = (kStart + kSweep * static_cast<float>(i) / kArcSteps) * 3.14159265f / 180.0f;
            c[static_cast<std::size_t>(i)] = std::cos(a);
            s[static_cast<std::size_t>(i)] = std::sin(a);
        }
    }
};
const ArcTable& arcTable()
{
    static const ArcTable t; // rt-ok: message-thread constant table, built at first use
    return t;
}

void knobGlyph(DrawList& dl, const tk::Palette& p, float cx, float cy, float pos, bool bipolar, std::uint32_t arc)
{
    pos = std::clamp(pos, 0.0f, 1.0f);
    dl.stroke({cx - kArcR, cy - kArcR, 2 * kArcR, 2 * kArcR}, p.borderStrong, kArcW, kArcR);
    dl.fill({cx - 27, cy + 24, 54, 13}, p.surface1); // the open quarter at the bottom
    const auto& t = arcTable();
    const int end = static_cast<int>(std::lround(pos * kArcSteps)), mid = kArcSteps / 2;
    const int a = bipolar ? std::min(mid, end) : 0, b = bipolar ? std::max(mid, end) : end;
    if (b > a)
        for (int i = a; i <= b; ++i)
            dl.fill({cx + kArcR * t.c[static_cast<std::size_t>(i)] - kArcW / 2,
                     cy + kArcR * t.s[static_cast<std::size_t>(i)] - kArcW / 2, kArcW, kArcW},
                    arc, kArcW / 2);
    dl.fill({cx - kBodyR, cy - kBodyR, 2 * kBodyR, 2 * kBodyR}, p.surface3, kBodyR);
    const float pc = t.c[static_cast<std::size_t>(end)], ps = t.s[static_cast<std::size_t>(end)];
    glyph::line(dl, cx + 8 * pc, cy + 8 * ps, cx + 22 * pc, cy + 22 * ps, 3, p.text1);
}

// The bus page MASTER/SEND FX opens on: the page last shown (SEND A first).
FxSlot& busPage() noexcept
{
    static FxSlot page = FxSlot::Send; // rt-ok: message-thread UI memory (v1 fx::busPage)
    return page;
}
bool& busSendB() noexcept
{
    static bool sendB = false; // rt-ok: message-thread UI memory (Send B page)
    return sendB;
}

class EffectPanel final : public Widget, public PresetOwner
{
public:
    enum class Target : std::uint8_t
    {
        SelectFx,
        Bypass,
        BusPage,
        OptionCell,
        Banner,
        Presets,   // PLUGIN: PRESETS
        Editor,    // PLUGIN: EDITOR | SLOT MIX
        PluginPage // PLUGIN: the encoders' page
    };

    EffectPanel(const BodyArgs& a, FxSlot slot, bool sendB = false, bool deviceMode = false)
        : host_(a.host), slot_(slot), sendB_(sendB), deviceMode_(deviceMode)
    {
        EffectIcon::warm();
        (void)arcTable();
    }

    RectF bounds() const noexcept override { return kPanel; }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        refresh();
        const auto& p = ctx.palette;
        dl.fill(kPanel, p.surface1, tk::radiusM);
        paintHeader(dl, ctx);
        if (editing())
        {
            paintEditor(dl, ctx);
            paintKnobs(dl, ctx, true);
            return;
        }
        if (deviceMode_ && ! deviceActiveInMode())
        {
            paintOptions(dl, ctx);
            return;
        }
        if (fxIsNone(slot().effect))
        {
            paintedIn_ = {};
            paintedOut_ = {};
            paintedTelemetry_ = {};
            paintedSpectrumValid_ = false;
            dl.text(640, deviceMode_ ? 420.0f : (kPanel.y + kPanel.h / 2), Align::Centre, TextStyleId::Body, p.text3,
                    deviceMode_ ? "No effect in this slot. Tap + FX or an empty card to add one."
                                : "No effect in this slot. SELECT FX to choose one.");
            return;
        }
        paintOptions(dl, ctx);
        paintVisual(dl, ctx);
        paintKnobs(dl, ctx);
    }
    bool dirty(double nowMs) const override
    {
        if (host_ == nullptr)
            return false;
        const auto* v = view();
        const auto* dv = deviceView();
        const auto* pv = pluginView();
        const auto* dc = deviceChainView();
        const auto* live = host_->viewAs<FxLiveView>("fx.live");
        if ((v != nullptr ? v->changes : 0) != key_.changes ||
            (dv != nullptr ? dv->changes : 0) != key_.deviceChanges ||
            (pv != nullptr ? pv->changes : 0) != key_.pluginChanges ||
            (dc != nullptr ? dc->changes : 0) != key_.chainChanges)
            return true;
        if (deviceMode_ && isAfsActive() != paintedAfsActive_)
            return true;
        if (editing())
            return pv != nullptr && pv->pixels != nullptr && pv->serial != paintedSerial_;
        if (visual_ && ! fxIsNone(slot().effect))
        {
            const bool isEq = visual_->kind() == "eqCurve";
            if (live != nullptr)
            {
                if (live->spectrumValid != paintedSpectrumValid_ ||
                    (live->spectrumValid && live->spectrum != paintedSpectrum_))
                    return true;
                if (live->valid &&
                    (live->in != paintedIn_ || live->out != paintedOut_ || live->telemetry != paintedTelemetry_))
                    return true;
            }
            else if (paintedSpectrumValid_)
            {
                return true;
            }
            if (! isEq && visual_->dirty(nowMs))
                return true;
        }
        return false;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        refresh();
        if (isPlugin() && touch::isTouch(e) && e.value == touch::kDown)
        {
            const float x = touch::x(e), y = touch::y(e);
            if (contains(hitArea(kPresets), x, y))
                return activateTarget(Target::Presets), true;
            if (plugin().screen && contains(hitArea(kEditorMode), x, y))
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
            for (int i = 0; i < static_cast<int>(kDeviceScopeTabs.size()); ++i)
            {
                if (contains(hitArea(layout::deviceScopeBtnRect(i)), x, y))
                {
                    const auto scope = kDeviceScopeTabs[static_cast<std::size_t>(i)].scope;
                    host_->command({"device.setScope", static_cast<int>(scope), 0, 0});
                    return true;
                }
            }
            if (contains(hitArea(layout::deviceMoveLeftRect), x, y))
            {
                if (dv != nullptr && dv->unit > 0)
                    host_->command({"device.move", dv->scope, dv->unit, dv->unit - 1});
                return true;
            }
            if (contains(hitArea(layout::deviceMoveRightRect), x, y))
            {
                if (dv != nullptr && dv->unit + 1 < dv->capacity)
                    host_->command({"device.move", dv->scope, dv->unit, dv->unit + 1});
                return true;
            }
            if (contains(hitArea(layout::deviceAddRect), x, y))
                return openDeviceSelectFx(), true;
            if (contains(hitArea(layout::deviceDelRect), x, y))
            {
                if (dv != nullptr)
                    host_->command({"device.remove", dv->scope, dv->unit, 0});
                return true;
            }
            if (contains(hitArea(layout::deviceScRect), x, y))
                return openDeviceSidechainPicker(), true;
            if (contains(hitArea(layout::deviceAfsRect), x, y))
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
                if (! contains(layout::deviceCardRect(cap, slotIdx), x, y))
                    continue;
                const bool populated =
                    sum != nullptr ? ! fxIsNone(sum->effect)
                                   : (dv != nullptr && slotIdx == dv->unit && ! fxIsNone(dv->slot.effect));
                if (dv != nullptr)
                {
                    if (populated && contains(layout::deviceCardBypassRect(cap, slotIdx), x, y))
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
        // A drag on a knob glyph turns its strip column (UID-163, effects.md "Interactions"): the shell turns it.
        for (int n = 0; n < kKnobs; ++n)
            if (columns_[static_cast<std::size_t>(n)] != nullptr && std::fabs(x - knobX(n)) <= kKnobR + 8 &&
                std::fabs(y - kKnobY) <= kKnobR + 8)
            {
                host_->dragColumn(n);
                return true;
            }
        return false;
    }

private:
    struct Key
    {
        FxSlot slot;
        bool sendB = false;
        bool deviceMode = false;
        int scene, track;
        std::string_view effect;
        std::uint32_t changes;
        std::uint32_t deviceChanges = 0;
        std::uint32_t pluginChanges = 0;
        std::uint32_t chainChanges = 0;
        bool operator==(const Key&) const = default;
    };

    const FxSlotsView* view() const noexcept { return host_->viewAs<FxSlotsView>("fx.slots"); }
    const DeviceSlotView* deviceView() const noexcept
    {
        return deviceMode_ ? host_->viewAs<DeviceSlotView>("fx.deviceSlot") : nullptr;
    }
    const DeviceChainView* deviceChainView() const noexcept
    {
        return deviceMode_ ? host_->viewAs<DeviceChainView>("device.chain") : nullptr;
    }
    RectF optionRect(int col, int span = 1) const noexcept
    {
        return deviceMode_ ? layout::deviceOptionCellRect(col, span) : cell(col, span);
    }
    RectF bannerRect() const noexcept { return deviceMode_ ? kDeviceBanner : kBanner; }
    RectF bannerButtonRect() const noexcept { return deviceMode_ ? kDeviceBannerButton : kBannerButton; }
    std::span<const popups::FxChoice> fxChoicesForScope(int scope) const noexcept
    {
        const auto* sel = host_->viewAs<popups::FxSelectView>("fx.select");
        if (sel == nullptr)
            return {};
        if (scope == static_cast<int>(DeviceScope::Master))
            return sel->master;
        if (scope >= static_cast<int>(DeviceScope::SendA))
            return sel->send;
        return sel->insert;
    }

public:
    // PresetOwner: the shown slot's presets (view "fx.presets"; the PRESET card in the context bar).
    PresetSource* presetSource() const override
    {
        if (deviceMode_)
            return nullptr;
        const auto* v = host_ != nullptr ? host_->viewAs<FxPresetsView>("fx.presets") : nullptr;
        if (v != nullptr)
            return sendB_ ? v->sendB : v->slots[static_cast<std::size_t>(slot_)];
        return host_ != nullptr && isPlugin() ? plugin().presets.source : nullptr; // an app without "fx.presets"
    }

private:
    const FxPluginView* pluginView() const noexcept { return host_->viewAs<FxPluginView>("fx.plugin"); }
    bool isPlugin() const noexcept { return ! deviceMode_ && slot().effect == "plugin"; }
    const FxPluginSlotView& plugin() const noexcept { return fxPluginOf(pluginView(), static_cast<int>(slot_)); }
    bool editing() const noexcept { return isPlugin() && plugin().screen && plugin().editor; }
    bool showsPage() const noexcept // the PAGE cell: a plug-in with pages, in an active slot, not editing
    {
        return isPlugin() && ! editing() && plugin().pageCount > 0 && (fxIsInsert(slot_) || fxActive(slot_, mode()));
    }
    int headerCount() const noexcept // SELECT FX, BYPASS, MASTER | SEND, then PLUGIN's PRESETS, EDITOR and PAGE
    {
        int n = fxIsInsert(slot_) ? 2 : 3;
        if (isPlugin())
            ++n;
        if (isPlugin() && plugin().screen)
            ++n;
        if (showsPage())
            ++n;
        return n;
    }
    const FxSlotView& slot() const noexcept
    {
        if (const auto* dv = deviceView())
            return dv->slot;
        const auto* v = view();
        if (v != nullptr && sendB_ && slot_ == FxSlot::Send)
            return v->sendB;
        return fxSlotOf(v, slot_);
    }
    bool deviceActiveInMode() const noexcept
    {
        const auto* dv = deviceView();
        return dv == nullptr || dv->activeInMode;
    }
    FxMode mode() const noexcept
    {
        if (const auto* dv = deviceView())
            return dv->mode;
        const auto* v = view();
        return v != nullptr ? v->mode : FxMode::Both;
    }
    int scene() const noexcept { return host_->state().activeScene() + 1; }
    int track() const noexcept { return host_->state().selectedTrack; }
    Key currentKey() const
    {
        const auto* v = view();
        const auto* dv = deviceView();
        const auto* pv = pluginView();
        const auto* dc = deviceChainView();
        return {slot_,
                sendB_,
                deviceMode_,
                scene(),
                track(),
                slot().effect,
                v != nullptr ? v->changes : 0,
                dv != nullptr ? dv->changes : 0,
                pv != nullptr ? pv->changes : 0,
                dc != nullptr ? dc->changes : 0};
    }
    void refresh() const
    {
        const auto k = currentKey();
        if (! bound_ || ! (k == key_))
            rebind(k);
    }
    bool isAfsActive() const noexcept
    {
        if (const auto* dv = deviceView(); dv != nullptr && dv->afsActive)
            return true;
        const auto* live = host_->viewAs<FxLiveView>("fx.live");
        if (live != nullptr && live->afsActive)
            return true;
        return host_->values().spec("afs.active") != nullptr &&
               host_->values().get("afs.active", activeScope()) >= 0.5f;
    }
    std::uint16_t activeScope() const noexcept
    {
        if (const auto* dv = deviceView())
        {
            const int sc = dv->rack & (base::kScenes - 1);
            const int tr = (dv->scope == static_cast<int>(DeviceScope::Track)) ? (dv->bus & (base::kTracks - 1))
                                                                               : ((track() - 1) & (base::kTracks - 1));
            return UiState::packTrackScope(sc, tr);
        }
        return host_->state().trackScope();
    }
    float value(std::string_view key) const { return host_->values().get(key, activeScope()); }
    void setValue(std::string_view key, float v) { host_->values().set(key, activeScope(), v); }
    bool lockedValue(const ColumnSpec& s, std::string_view key, float& v) const
    {
        if (deviceMode_ || sendB_)
            return false;
        const auto& st = host_->state();
        return st.stepHeld > 0 && s.lockable && host_->values().lockOf(key, st.trackScope(), st.heldPatternStep(), v);
    }
    std::uint32_t ink(const tk::Palette& p) const noexcept
    {
        if (const auto* dv = deviceView())
        {
            if (dv->scope == static_cast<int>(DeviceScope::Track))
                return theme::trackColour(padColour(*host_, (dv->bus & (base::kTracks - 1)) + 1));
            if (dv->scope == static_cast<int>(DeviceScope::Scene))
                return theme::trackColour((dv->rack & (base::kRacks - 1)) + 1);
            return p.accent;
        }
        return fxIsInsert(slot_) ? theme::trackColour(padColour(*host_, track())) : p.accent; // UID-836
    }

    void rebind(const Key& k) const
    {
        const auto& s = slot();
        bound_ = true;
        for (std::size_t n = 0; n < columns_.size(); ++n)
            columns_[n] = s.columns[n].empty() ? nullptr : host_->values().spec(s.columns[n]);
        cellOption_.fill(-1);
        for (std::size_t i = 0; i < s.options.size(); ++i)
        {
            const auto& o = s.options[i];
            optionSpecs_[i] = o.key.empty() || o.control == Control::None ? nullptr : host_->values().spec(o.key);
            if (optionSpecs_[i] == nullptr || o.cell < 0 || o.cell >= kKnobs)
                continue; // not registered for this slot: the cell stays empty (OQ-15)
            if (cellOption_[static_cast<std::size_t>(o.cell)] < 0)
                cellOption_[static_cast<std::size_t>(o.cell)] = static_cast<std::int8_t>(i);
        }
        // Knob strip (UID-125): the slot's six columns; double-buffered so the shell sees a new source each time.
        stripIndex_ ^= 1;
        auto& strip = strips_[stripIndex_];
        const auto* dv = deviceView();
        if (dv != nullptr)
        {
            switch (static_cast<DeviceScope>(dv->scope))
            {
            case DeviceScope::Master:
                tabBuf_.format("MASTER %d", dv->unit + 1);
                break;
            case DeviceScope::Scene:
                tabBuf_.format("RACK %02d.%d", dv->rack + 1, dv->unit + 1);
                break;
            case DeviceScope::Track:
                tabBuf_.format("TRK %02d.%d", dv->bus + 1, dv->unit + 1);
                break;
            case DeviceScope::SendA:
                tabBuf_.format("SEND A %d", dv->unit + 1);
                break;
            case DeviceScope::SendB:
                tabBuf_.format("SEND B %d", dv->unit + 1);
                break;
            }
            strip.tab = tabBuf_.view();
        }
        else
        {
            strip.tab = (sendB_ && slot_ == FxSlot::Send) ? std::string_view("SEND B FX") : fxTab(slot_);
        }
        strip.groupMask = 0;
        for (std::size_t n = 0; n < strip.columns.size(); ++n)
            strip.columns[n] = columns_[n] != nullptr ? s.columns[n] : std::string_view{};
        host_->bindStrip(&strip);
        // Visual: keep the renderer while the kind is unchanged (CHORUS → PHASER keeps the lfoCurve).
        const std::string_view kind = fxIsNone(s.effect) ? std::string_view{} : s.visual;
        const RectF targetZone = deviceMode_ ? layout::deviceVisualZone : fxvis::kZone;
        if (! visual_ || visual_->kind() != kind || ! sameRect(visual_->bounds(), targetZone))
            visual_ = fxvis::makeFxVisual(kind, targetZone);
        adapter_ = fxvis::visualAdapter(kind);
        if (visual_) // the engine meters this slot for the live parts (one slot at a time)
        {
            if (dv != nullptr)
                host_->command({"fx.meter", dv->globalSlot, dv->rack, -1});
            else if (sendB_ && slot_ == FxSlot::Send)
                host_->command({"fx.meter", kSendBSlotBase, k.scene - 1, -1});
            else
                host_->command({"fx.meter", static_cast<int>(slot_), k.scene - 1, k.track - 1});
        }
        else
        {
            host_->command({"fx.meter", -1, 0, 0});
        }
        // Header texts.
        if (dv != nullptr)
        {
            switch (static_cast<DeviceScope>(dv->scope))
            {
            case DeviceScope::Master:
                caption_.format("MASTER \xC2\xB7 SLOT %d/%d", dv->unit + 1, dv->capacity);
                break;
            case DeviceScope::Scene:
                caption_.format("RACK %02d \xC2\xB7 SLOT %d/%d", dv->rack + 1, dv->unit + 1, dv->capacity);
                break;
            case DeviceScope::Track:
                caption_.format("TRACK %02d \xC2\xB7 SLOT %d/%d", dv->bus + 1, dv->unit + 1, dv->capacity);
                break;
            case DeviceScope::SendA:
                caption_.format("SEND A \xC2\xB7 SLOT %d/%d", dv->unit + 1, dv->capacity);
                break;
            case DeviceScope::SendB:
                caption_.format("SEND B \xC2\xB7 SLOT %d/%d", dv->unit + 1, dv->capacity);
                break;
            }
            unitText_.format("UNIT %d/%d", dv->unit + 1, dv->capacity);
            switch (dv->sidechainKind)
            {
            case 1:
                if (dv->sidechainRack >= 0)
                    scText_.format("SC R%02d>T%02d", dv->sidechainRack + 1, dv->sidechainIndex + 1);
                else
                    scText_.format("SC T%02d", dv->sidechainIndex + 1);
                break;
            case 2:
                scText_.format("SC R%02d", dv->sidechainIndex + 1);
                break;
            case 3:
                scText_.format(dv->sidechainIndex == 1 ? "SC SND B" : "SC SND A");
                break;
            case 4:
                scText_.format("SC MST");
                break;
            default:
                scText_.format("SC NONE");
                break;
            }
        }
        else
        {
            const auto tab = (sendB_ && slot_ == FxSlot::Send) ? std::string_view("SEND B FX") : fxTab(slot_);
            if (isPlugin() && ! plugin().loaded)
                caption_.format("PLUGIN UNAVAILABLE");
            else if (fxIsInsert(slot_))
                caption_.format("%.*s \xC2\xB7 INSERT", static_cast<int>(tab.size()), tab.data());
            else
                caption_.format("%.*s \xC2\xB7 FX MODE %.*s", static_cast<int>(tab.size()), tab.data(),
                                static_cast<int>(fxModeName(mode()).size()), fxModeName(mode()).data());
        }
        if (isPlugin() && plugin().pageCount > 0)
            pageText_.format("%.*s  %d/%d", static_cast<int>(plugin().page.size()), plugin().page.data(),
                             plugin().pageIndex + 1, plugin().pageCount);
        else
            pageText_.format("-");
        if (columns_[kKnobs - 1] != nullptr)
            mixText_.format("%.*s is 0", static_cast<int>(columns_[kKnobs - 1]->label.size()),
                            columns_[kKnobs - 1]->label.data());
        key_ = k;
    }

    int focusCount() const noexcept
    {
        int n = headerCount();
        if (deviceMode_ ? ! deviceActiveInMode() : (! fxIsInsert(slot_) && ! fxActive(slot_, mode())))
            return n + 1; // the banner's USE … button
        for (const auto c : cellOption_)
            n += c >= 0 ? 1 : 0;
        return n;
    }
    Target focusTarget() const noexcept
    {
        const int header = (! deviceMode_ && ! fxIsInsert(slot_)) ? 3 : 2;
        if (focus_ <= 0)
            return Target::SelectFx;
        if (focus_ == 1)
            return Target::Bypass;
        if (focus_ == 2 && header == 3)
            return Target::BusPage;
        int i = focus_ - header;
        if (isPlugin() && i-- == 0)
            return Target::Presets;
        if (isPlugin() && plugin().screen && i-- == 0)
            return Target::Editor;
        if (showsPage() && i-- == 0)
            return Target::PluginPage;
        if (deviceMode_ ? ! deviceActiveInMode() : (! fxIsInsert(slot_) && ! fxActive(slot_, mode())))
            return Target::Banner;
        return Target::OptionCell;
    }

    // --- paint ---
    void paintDeviceChain(DrawList& dl, const UiContext& ctx, const DeviceSlotView* dv) const
    {
        const auto& p = ctx.palette;
        const int scope = dv != nullptr ? dv->scope : static_cast<int>(DeviceScope::Track);
        const auto* chain = deviceChainView();
        const auto* scopeView = chainScopeFor(chain, scope);
        const int cap = std::clamp(scopeView != nullptr ? scopeView->capacity
                                                        : (dv != nullptr ? dv->capacity : base::kTrackChainMax),
                                   1, base::kTrackChainMax);
        const int activeUnit = dv != nullptr ? dv->unit : 0;
        for (int slotIdx = 0; slotIdx < cap; ++slotIdx)
        {
            const RectF card = layout::deviceCardRect(cap, slotIdx);
            if (slotIdx + 1 < cap)
            {
                const RectF next = layout::deviceCardRect(cap, slotIdx + 1);
                dl.text((card.right() + next.x) * 0.5f, card.y + card.h * 0.5f + 1.0f, Align::Centre,
                        TextStyleId::Caption, p.text3, ">");
            }
            const DeviceSlotSummary* sum =
                scopeView != nullptr ? &scopeView->slots[static_cast<std::size_t>(slotIdx)] : nullptr;
            const bool available = sum == nullptr || sum->available;
            if (! available)
            {
                dl.fill(card, p.surface1, tk::radiusS);
                dl.text(card.x + card.w * 0.5f, card.y + card.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                        p.text3, "\xE2\x80\x94");
                continue;
            }
            const bool active = slotIdx == activeUnit;
            std::string_view eff{};
            std::string_view dispName{};
            bool bypassed = false;
            if (sum != nullptr)
            {
                eff = sum->effect;
                dispName = sum->name.empty() ? sum->effect : sum->name;
                bypassed = sum->bypass;
            }
            else if (active && dv != nullptr)
            {
                eff = dv->slot.effect;
                dispName = dv->slot.name.empty() ? dv->slot.effect : dv->slot.name;
                bypassed = dv->slot.bypass;
            }
            const bool populated = ! fxIsNone(eff);
            if (! populated)
            {
                dl.fill(card, active ? p.surface2 : p.surface1, tk::radiusS);
                dl.stroke({card.x + 0.8f, card.y + 0.8f, card.w - 1.6f, card.h - 1.6f},
                          active ? p.accent : p.border, active ? 1.5f : 1.0f, tk::radiusS);
                dl.text(card.x + card.w * 0.5f, card.y + card.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                        active ? p.text1 : p.text3, "+ EMPTY");
                continue;
            }
            dl.fill(card, active ? p.surface3 : p.surface2, tk::radiusS);
            if (active)
                dl.stroke({card.x + 1.0f, card.y + 1.0f, card.w - 2.0f, card.h - 2.0f}, p.accent, 2.0f, tk::radiusS);
            else
                dl.stroke({card.x + 0.5f, card.y + 0.5f, card.w - 1.0f, card.h - 1.0f}, p.border, 1.0f, tk::radiusS);

            const RectF byp = layout::deviceCardBypassRect(cap, slotIdx);
            const float nameX = card.x + 10.0f;
            const float maxNameW = std::max(24.0f, (byp.x - 6.0f) - nameX);
            std::array<char, 64> nameBuf{};
            auto shown = TrackTile::middleTruncate(dispName, maxNameW, TextStyleId::Label, ctx.measure,
                                                   nameBuf.data(), nameBuf.size());
            if (! ctx.measure)
            {
                const std::size_t maxChars =
                    std::clamp<std::size_t>(static_cast<std::size_t>(maxNameW / 8.0f), 4, nameBuf.size() - 4);
                if (shown.size() > maxChars)
                {
                    std::size_t keep = maxChars - 1;
                    while (keep > 1 && (static_cast<unsigned char>(shown[keep]) & 0xC0u) == 0x80u)
                        --keep;
                    std::copy_n(shown.data(), keep, nameBuf.data());
                    nameBuf[keep] = static_cast<char>(0xE2);
                    nameBuf[keep + 1] = static_cast<char>(0x80);
                    nameBuf[keep + 2] = static_cast<char>(0xA6);
                    shown = {nameBuf.data(), keep + 3};
                }
            }
            dl.text(nameX, card.y + card.h * 0.5f + 1.0f, Align::Left, TextStyleId::Label,
                    bypassed ? p.text2 : p.text1, shown);

            dl.fill(byp, bypassed ? p.surface1 : (active ? p.surface2 : p.surface3), tk::radiusXs);
            dl.stroke({byp.x + 0.6f, byp.y + 0.6f, byp.w - 1.2f, byp.h - 1.2f}, bypassed ? p.warn : p.accent, 1.2f,
                      tk::radiusXs);
            dl.text(byp.x + byp.w * 0.5f, byp.y + byp.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    bypassed ? p.warn : p.accent, bypassed ? "BYP" : "ON");
        }
    }

    void paintHeader(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto& s = slot();
        const auto target = focusTarget();
        if (deviceMode_)
        {
            const auto* dv = deviceView();
            const bool afsOn = isAfsActive();
            paintedAfsActive_ = afsOn;

            for (int i = 0; i < static_cast<int>(kDeviceScopeTabs.size()); ++i)
            {
                const auto& tab = kDeviceScopeTabs[static_cast<std::size_t>(i)];
                ButtonModel bm;
                bm.label = tab.label;
                bm.style = (dv != nullptr && dv->scope == static_cast<int>(tab.scope)) ? ButtonStyle::Primary
                                                                                       : ButtonStyle::Plain;
                Button::draw(dl, ctx, layout::deviceScopeBtnRect(i), bm);
            }
            ButtonModel moveLeft;
            moveLeft.label = "<";
            moveLeft.disabled = dv == nullptr || dv->unit <= 0;
            Button::draw(dl, ctx, layout::deviceMoveLeftRect, moveLeft);

            ButtonModel moveRight;
            moveRight.label = ">";
            moveRight.disabled = dv == nullptr || dv->unit + 1 >= dv->capacity;
            Button::draw(dl, ctx, layout::deviceMoveRightRect, moveRight);

            ButtonModel addBtn;
            addBtn.label = "+ FX";
            addBtn.focused = focus_ >= 0 && target == Target::SelectFx;
            Button::draw(dl, ctx, layout::deviceAddRect, addBtn);

            ButtonModel delBtn;
            delBtn.label = "DEL";
            delBtn.style = ButtonStyle::Destructive;
            delBtn.disabled = dv == nullptr || fxIsNone(s.effect);
            Button::draw(dl, ctx, layout::deviceDelRect, delBtn);

            ButtonModel scBtn;
            scBtn.label = scText_.view();
            Button::draw(dl, ctx, layout::deviceScRect, scBtn);

            ButtonModel afsBtn;
            afsBtn.label = afsOn ? "AFS ON" : "AFS";
            afsBtn.style = afsOn ? ButtonStyle::Primary : ButtonStyle::Plain;
            Button::draw(dl, ctx, layout::deviceAfsRect, afsBtn);

            paintDeviceChain(dl, ctx, dv);
            draw::hline(dl, 24, 1256, 264.0f, p.border);

            if (deviceActiveInMode() && ! fxIsNone(s.effect))
            {
                EffectIcon::draw(dl, s.icon.empty() ? iconIdFor(s.effect) : s.icon, 32, 498, 24, p.text1);
                dl.text(64, 510, Align::Left, TextStyleId::Caption, p.text2, caption_.view());
                const float capW = ctx.measure ? ctx.measure(TextStyleId::Caption, caption_.view())
                                               : 7.0f * static_cast<float>(caption_.view().size());
                const float titleX = 64.0f + capW + 12.0f;
                const std::string_view rawTitle = s.name.empty() ? s.effect : s.name;
                const float maxTitleW = std::max(60.0f, 448.0f - titleX);
                const auto title = TrackTile::middleTruncate(rawTitle, maxTitleW, TextStyleId::BodyStrong, ctx.measure,
                                                             titleText_.data(), titleText_.size());
                dl.text(titleX, 510, Align::Left, TextStyleId::BodyStrong, p.text1, title);
                if (s.mixHint)
                {
                    dl.fill({460, 498, 232, 24}, p.surface2, 12);
                    glyph::draw(dl, glyph::Kind::Info, 468, 502, 16, p.text2);
                    dl.text(492, 510, Align::Left, TextStyleId::Caption, p.text2, mixText_.view());
                }
            }
            return;
        }
        const std::string_view effect = fxIsNone(s.effect) ? std::string_view("none") : s.effect;
        EffectIcon::draw(dl, s.icon.empty() ? iconIdFor(effect) : s.icon, 40, 168, 40, p.text1);
        dl.text(96, 174, Align::Left, TextStyleId::Caption, isPlugin() && ! plugin().loaded ? p.warn : p.text2,
                caption_.view());
        std::string_view title = fxIsNone(s.effect) ? std::string_view("NONE") : (s.name.empty() ? s.effect : s.name);
        if (isPlugin() && ! plugin().name.empty()) // the plug-in's name, short of the PRESETS room
            title = TrackTile::middleTruncate(plugin().name, kPresets.x - 16 - 96, TextStyleId::Title, ctx.measure,
                                              titleText_.data(), titleText_.size());
        dl.text(96, 200, Align::Left, TextStyleId::Title, p.text1, title);
        if (isPlugin())
        {
            ButtonModel presets;
            presets.label = "PRESETS";
            presets.focused = focus_ >= 0 && target == Target::Presets;
            Button::draw(dl, ctx, kPresets, presets);
        }
        if (isPlugin() && plugin().screen)
        {
            ButtonModel mode;
            mode.label = editing() ? "SLOT MIX" : "EDITOR";
            mode.focused = focus_ >= 0 && target == Target::Editor;
            Button::draw(dl, ctx, kEditorMode, mode);
        }
        if (! fxIsNone(s.effect) && s.mixHint && ! isPlugin())
        {
            dl.fill(kMixHint, p.surface2, 16);
            glyph::draw(dl, glyph::Kind::Info, 408, 180, 16, p.text2);
            dl.text(440, 189, Align::Left, TextStyleId::Body, p.text2, mixText_.view());
        }
        if (! fxIsInsert(slot_))
        {
            SegmentedModel seg;
            seg.items = (sendB_ && slot_ == FxSlot::Send) ? std::span<const std::string_view>(kBusItemsSendB)
                                                           : std::span<const std::string_view>(kBusItems);
            seg.selected = slot_ == FxSlot::Send ? 1 : 0;
            seg.focused = focus_ >= 0 && target == Target::BusPage;
            Segmented::draw(dl, ctx, kBusPage, seg);
            const auto m = mode();
            for (int i = 0; i < 2; ++i) // a disabled slot's segment carries a 12 lpx ⊘
            {
                const auto bs = i == 0 ? FxSlot::Master : FxSlot::Send;
                if (! fxActive(bs, m))
                {
                    const float w = ctx.measure ? ctx.measure(TextStyleId::Label, seg.items[i]) : 48;
                    EffectIcon::draw(dl, "none", kBusPage.x + 60 + 120 * static_cast<float>(i) + w / 2 + 6, 182, 12,
                                     p.text2);
                }
            }
        }
        ToggleModel bypass;
        bypass.label = "BYPASS";
        bypass.on = s.bypass;
        bypass.onColour = p.warn;
        bypass.focused = focus_ >= 0 && target == Target::Bypass;
        Toggle::draw(dl, ctx, kBypass, bypass);
        ButtonModel select;
        select.label = "SELECT FX";
        select.focused = focus_ >= 0 && target == Target::SelectFx;
        Button::draw(dl, ctx, kSelectFx, select);
        draw::hline(dl, 32, 1232, 232.5f, p.border);
    }

    // The option's enum labels (its spec's format of each value), for a Segmented control.
    int segmentLabels(const ColumnSpec& s) const
    {
        const int n = std::clamp(static_cast<int>(std::lround(s.maxValue - s.minValue)) + 1, 1, kMaxSegments);
        for (int i = 0; i < n; ++i)
        {
            auto& t = segmentText_[static_cast<std::size_t>(i)];
            const int len = s.formatValue(s.minValue + static_cast<float>(i), t.data(), static_cast<int>(t.size()));
            segmentItems_[static_cast<std::size_t>(i)] = {t.data(), static_cast<std::size_t>(std::max(0, len))};
        }
        return n;
    }
    int enumIndex(const ColumnSpec& s, float v) const noexcept
    {
        return std::max(0, static_cast<int>(std::lround(v - s.minValue)));
    }

    void paintOptions(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto& sv = slot();
        const bool inactiveBus =
            deviceMode_ ? ! deviceActiveInMode() : (! fxIsInsert(slot_) && ! fxActive(slot_, mode()));
        if (inactiveBus)
        {
            // The slot is silent in this FX mode (UI-267, UID-839): a caution banner across cells 1–6 with a fix.
            const auto banR = bannerRect();
            const auto banBtnR = bannerButtonRect();
            dl.fill(banR, p.surface2, tk::radiusM);
            glyph::draw(dl, glyph::Kind::Caution, 44, banR.y + (banR.h - 24.0f) * 0.5f, 24, p.warn);
            const auto tab = deviceMode_ ? tabBuf_.view()
                                         : ((sendB_ && slot_ == FxSlot::Send) ? std::string_view("SEND B FX")
                                                                              : fxTab(slot_));
            bannerText_.format("%.*s is inactive in FX mode %.*s", static_cast<int>(tab.size()), tab.data(),
                               static_cast<int>(fxModeName(mode()).size()), fxModeName(mode()).data());
            dl.text(84, banR.y + banR.h * 0.5f, Align::Left, TextStyleId::Body, p.text1, bannerText_.view());
            ButtonModel fix;
            const auto* dvOpt = deviceMode_ ? deviceView() : nullptr;
            const bool isSend = deviceMode_ ? (dvOpt != nullptr && dvOpt->scope >= 3) : (slot_ == FxSlot::Send);
            fix.label = isSend ? "USE SEND" : "USE MASTER";
            fix.focused = focus_ >= 0 && focusTarget() == Target::Banner;
            Button::draw(dl, ctx, banBtnR, fix);
            return;
        }
        if (showsPage())
        {
            OptionSelectorModel m;
            m.caption = "PAGE";
            m.value = pageText_.view();
            m.focused = focus_ >= 0 && focusTarget() == Target::PluginPage;
            OptionSelector::draw(dl, ctx, optionRect(0), m);
        }
        int focusIndex = headerCount();
        for (int c = 0; c < kKnobs; ++c)
        {
            const int oi = cellOption_[static_cast<std::size_t>(c)];
            if (oi < 0)
                continue;
            const auto& o = sv.options[static_cast<std::size_t>(oi)];
            const auto& spec = *optionSpecs_[static_cast<std::size_t>(oi)];
            const bool focused = focus_ == focusIndex++;
            const float v = value(o.key);
            const auto r = optionRect(c);
            switch (o.control)
            {
            case Control::Toggle:
            {
                ToggleModel m;
                m.label = spec.label;
                m.on = v >= 0.5f;
                m.focused = focused;
                Toggle::draw(dl, ctx, r, m);
                break;
            }
            case Control::Segmented:
            {
                const int n = segmentLabels(spec);
                SegmentedModel m;
                m.items = std::span<const std::string_view>(segmentItems_.data(), static_cast<std::size_t>(n));
                m.selected = std::min(enumIndex(spec, v), n - 1);
                // An option bracketed to its knobs needs no caption: the bracket names what it governs.
                m.caption = sv.bracketOption == oi ? std::string_view{} : spec.label;
                m.captionBackground = p.surface1;
                m.focused = focused;
                const float segOffset = deviceMode_ ? 20.0f : 24.0f;
                Segmented::draw(dl, ctx, {r.x, r.y + segOffset, r.w, r.h - segOffset}, m);
                break;
            }
            case Control::Selector:
            case Control::None:
            {
                OptionSelectorModel m;
                m.caption = spec.label;
                const int len = spec.formatValue(v, valueText_.data(), static_cast<int>(valueText_.size()));
                m.value = {valueText_.data(), static_cast<std::size_t>(std::max(0, len))};
                m.focused = focused;
                OptionSelector::draw(dl, ctx, r, m);
                break;
            }
            }
        }
        // UID-828: a bracket from the bound option's bottom centre to the knobs it governs (LO-FI PRE | POST → 4–5).
        if (sv.bracketOption >= 0 && sv.bracketKnobs != 0 && sv.bracketOption < kKnobs &&
            optionSpecs_[static_cast<std::size_t>(sv.bracketOption)] != nullptr)
        {
            const auto& o = sv.options[static_cast<std::size_t>(sv.bracketOption)];
            const auto optR = optionRect(o.cell);
            const float bx = optR.x + 96;
            const float bracketY = deviceMode_ ? 336.0f : 328.0f;
            int first = kKnobs, last = -1;
            for (int n = 0; n < kKnobs; ++n)
                if ((sv.bracketKnobs >> n) & 1u)
                    first = std::min(first, n), last = std::max(last, n);
            draw::vline(dl, bx, optR.bottom(), bracketY, p.borderStrong);
            draw::hline(dl, std::min(bx, knobX(first)), std::max(bx, knobX(last)), bracketY, p.borderStrong);
            for (int n = first; n <= last; ++n)
                if ((sv.bracketKnobs >> n) & 1u)
                    draw::vline(dl, knobX(n), bracketY, kKnobY - kKnobR - 4, p.borderStrong);
        }
    }

    void paintVisual(DrawList& dl, const UiContext& ctx) const
    {
        if (! visual_)
            return;
        const auto& sv = slot();
        const auto& st = host_->state();
        fxvis::VisualInputs in;
        for (std::size_t n = 0; n < columns_.size(); ++n)
            if (const auto* s = columns_[n])
            {
                float v = value(sv.columns[n]);
                lockedValue(*s, sv.columns[n], v);
                in.knob01[n] = s->normalised(v);
            }
        for (std::size_t i = 0; i < in.options.size(); ++i)
            if (const auto* s = optionSpecs_[i])
                in.options[i] = static_cast<int>(std::lround(value(sv.options[i].key) - s->minValue));
        in.sync = sv.sync;
        const auto* dvVis = deviceMode_ ? deviceView() : nullptr;
        in.bus = deviceMode_ ? (dvVis != nullptr && dvVis->scope != 2) : ! fxIsInsert(slot_);
        in.bpm = std::strtod(st.bpm.text, nullptr);
        if (in.bpm <= 0)
            in.bpm = 120;
        in.slotColour = ink(ctx.palette);
        if (const auto* live = host_->viewAs<FxLiveView>("fx.live"); live != nullptr)
        {
            if (live->valid)
            {
                in.in = live->in;
                in.out = live->out;
                in.telemetry = live->telemetry;
                // The Ducker's chip flashes on its SOURCE track's triggers (option 2: track 1–16 → 0–15).
                const int source = in.options[1] >= 0 ? in.options[1] : 0;
                if (sv.visual == "duckEnvelope" && ((live->triggerMask >> source) & 1u) != 0)
                    lastTriggerMs_ = ctx.nowMs;
            }
            in.spectrumValid = live->spectrumValid;
            in.spectrum = live->spectrum;
        }
        paintedIn_ = in.in;
        paintedOut_ = in.out;
        paintedTelemetry_ = in.telemetry;
        paintedSpectrumValid_ = in.spectrumValid;
        paintedSpectrum_ = in.spectrum;
        in.lastTriggerMs = lastTriggerMs_;
        if (st.playing && ! wasPlaying_)
            lfoOriginMs_ = ctx.nowMs; // the LFO scroll restarts when the transport starts
        wasPlaying_ = st.playing;
        fxvis::VisualModel m;
        adapter_(in, m);
        m.colour = in.slotColour;
        m.playing = st.playing;
        m.lfoStartMs = lfoOriginMs_;
        if ((deviceMode_ || fxIsInsert(slot_)) && sv.bypass)
            m.opacity = 0.4f;
        visual_->setModel(m);
        visual_->build(dl, ctx);
    }

    // The plug-in's screen (EDITOR): its image fitted into kEditor (editorRect, which the touches are mapped from).
    void paintEditor(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        dl.fill(kEditor, p.surface2, tk::radiusM);
        const auto* pv = pluginView();
        paintedSerial_ = pv != nullptr ? pv->serial : 0;
        if (pv == nullptr || pv->pixels == nullptr)
        {
            dl.text(kEditor.x + kEditor.w / 2, kEditor.y + 150, Align::Centre, TextStyleId::Body, p.text3,
                    "Opening the plug-in's screen\xE2\x80\xA6");
            return;
        }
        dl.image(editorRect(pv->width, pv->height), pv->image);
    }

    void paintKnobs(DrawList& dl, const UiContext& ctx, bool editor = false) const
    {
        const auto& p = ctx.palette;
        const auto& sv = slot();
        const bool bypassed = (deviceMode_ || fxIsInsert(slot_)) && sv.bypass;
        if (editor) // EDITOR: only the encoders' captions, under the screen
        {
            for (std::size_t n = 0; n < columns_.size(); ++n)
                if (const auto* s = columns_[n])
                    dl.text(knobX(static_cast<int>(n)), kEditor.bottom() - 20, Align::Centre, TextStyleId::Caption,
                            p.text2, s->label);
            return;
        }
        const auto baseInk = theme::withOpacity(ink(p), bypassed ? 0.4f : 1.0f);
        for (std::size_t n = 0; n < columns_.size(); ++n)
        {
            const auto* s = columns_[n];
            if (s == nullptr)
                continue; // an empty position is an empty glyph (UID-826)
            float v = value(sv.columns[n]);
            const bool locked = lockedValue(*s, sv.columns[n], v);
            const auto arc = locked ? theme::withOpacity(p.mod, bypassed ? 0.4f : 1.0f) : baseInk; // UID-836
            knobGlyph(dl, p, knobX(static_cast<int>(n)), kKnobY, s->normalised(v), s->bipolar, arc);
        }
    }

    // --- input ---
    void selectBusPage(FxSlot page)
    {
        if (mode() != FxMode::Both) // parity modes: the segment also sets the mode (UID-839)
            host_->command({"fx.setMode", scene() - 1, page == FxSlot::Send ? 1 : 2, 0});
        slot_ = page;
        if (page == FxSlot::Master)
            sendB_ = false;
        busPage() = page;
        busSendB() = sendB_;
        const int idx = page == FxSlot::Master ? 1 : (sendB_ ? 2 : 0);
        host_->command({"mixer.busPage", idx}); // MIXER's view follows the page
        bound_ = false;
        refresh();
    }
    void openChainSelectGrid(int scope, int unit, std::span<const popups::FxChoice> choices, std::string_view curEffect)
    {
        if (host_ == nullptr)
            return;
        GridRequest req;
        req.title = "SELECT FX";
        int curIdx = 0;
        for (std::size_t i = 0; i < choices.size(); ++i)
        {
            const auto& c = choices[i];
            req.items.push_back({c.label, c.icon, true});
            if (! curEffect.empty() && c.icon == curEffect)
                curIdx = static_cast<int>(i);
        }
        req.current = curIdx;
        ScreenHost* h = host_;
        req.onChoose = [h, scope, unit](int index) { h->command({"device.select", scope, unit, index}); };
        host_->showGrid(std::move(req));
    }
    void openDeviceSelectFx()
    {
        const auto* dv = deviceView();
        if (dv == nullptr || host_->viewAs<popups::FxSelectView>("fx.select") == nullptr)
            return;
        openChainSelectGrid(dv->scope, dv->unit, fxChoicesForScope(dv->scope), dv->slot.effect);
    }
    void openDeviceSidechainPicker()
    {
        const auto* dv = deviceView();
        if (dv == nullptr || host_ == nullptr)
            return;
        ListRequest req;
        req.title = "SIDECHAIN SOURCE";
        const auto packSidechain = [](int kind, int index, int rackPlusOne) noexcept {
            return kind + (index * base::kTracks) + (rackPlusOne * 4096);
        };
        req.items.push_back({"NONE", {}, {}, 0});
        const int curRack = dv->rack & (base::kRacks - 1);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int packed = packSidechain(1, t, curRack + 1);
            auto& buf = scItemLabels_[static_cast<std::size_t>(t)];
            const int n = std::snprintf(buf.data(), buf.size(), "TRACK %d", t + 1);
            const std::size_t len =
                n > 0 ? static_cast<std::size_t>(std::min(n, static_cast<int>(buf.size()) - 1)) : 0;
            req.items.push_back({std::string_view(buf.data(), len), {}, {}, packed});
        }
        for (int r = 0; r < base::kRacks; ++r)
        {
            const int packed = packSidechain(2, r, 0);
            auto& buf = scItemLabels_[static_cast<std::size_t>(base::kTracks + r)];
            const int n = std::snprintf(buf.data(), buf.size(), "RACK %d", r + 1);
            const std::size_t len =
                n > 0 ? static_cast<std::size_t>(std::min(n, static_cast<int>(buf.size()) - 1)) : 0;
            req.items.push_back({std::string_view(buf.data(), len), {}, {}, packed});
        }
        req.items.push_back({"SEND A", {}, {}, packSidechain(3, 0, 0)});
        req.items.push_back({"SEND B", {}, {}, packSidechain(3, 1, 0)});
        req.items.push_back({"MASTER", {}, {}, packSidechain(4, 0, 0)});
        ScreenHost* h = host_;
        const int scope = dv->scope;
        const int unit = dv->unit;
        req.onChoose = [h, scope, unit](int, const ListItem& it) {
            h->command({"device.setSidechain", scope, unit, it.value});
        };
        host_->showList(std::move(req));
    }
    void activateOption(int oi, float x)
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
    void activateTarget(Target t)
    {
        const int base = fxIsInsert(slot_) ? 2 : 3; // then PRESETS, EDITOR (with a screen), PAGE
        if (t == Target::Presets)
            focus_ = base;
        else if (t == Target::Editor)
            focus_ = base + 1;
        else if (t == Target::PluginPage)
            focus_ = base + 1 + (plugin().screen ? 1 : 0);
        activate(focus_);
    }
    // EDITOR: the plug-in's screen takes the selector and the touches inside it (the header stays the panel's).
    bool editorInput(const hal::ControlEvent& e)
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
        const RectF r = pv != nullptr ? editorRect(pv->width, pv->height) : kEditor;
        if (e.value == touch::kDown)
            editorTouch_ = contains(r, x, y); // (the bands beside or above a fitted screen are not the plug-in's)
        if (! editorTouch_ || pv == nullptr || pv->width <= 0 || pv->height <= 0)
            return false;
        const int phase = e.value == touch::kDown ? 0 : (e.value == touch::kDrag ? 1 : 2);
        const int px = std::clamp(static_cast<int>((x - r.x) * static_cast<float>(pv->width) / r.w), 0, pv->width - 1);
        const int py =
            std::clamp(static_cast<int>((y - r.y) * static_cast<float>(pv->height) / r.h), 0, pv->height - 1);
        host_->command({"fx.plugin.touch", phase, px, py});
        editorTouch_ = phase != 2;
        return true;
    }
    void activate(int index, float x = -1)
    {
        focus_ = index;
        switch (focusTarget())
        {
        case Target::Presets: // the PRESETS browser over this slot's presets (the plug-in's)
            editorTouch_ = false;
            openPresetBrowser(*host_, presetSource());
            return;
        case Target::Editor:
            editorTouch_ = false;
            host_->command(
                {"fx.plugin.editor", static_cast<int>(slot_), host_->state().trackScope(), editing() ? 0 : 1});
            return;
        case Target::PluginPage:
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
            int k = index - headerCount();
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

    ScreenHost* host_;
    FxSlot slot_;
    mutable bool sendB_ = false;
    bool deviceMode_ = false;
    int focus_ = -1;
    mutable Key key_{};
    mutable bool bound_ = false;
    mutable std::array<const ColumnSpec*, kKnobs> columns_{};
    mutable std::array<const ColumnSpec*, kKnobs> optionSpecs_{};
    mutable std::array<std::int8_t, kKnobs> cellOption_{}; // option index per cell, -1 = empty
    mutable std::array<StripSpec, 2> strips_{};
    mutable std::unique_ptr<fxvis::FxVisual> visual_;
    mutable fxvis::VisualAdapter adapter_ = nullptr;
    mutable double lfoOriginMs_ = 0, lastTriggerMs_ = -1e9;
    mutable bool wasPlaying_ = false;
    mutable std::size_t stripIndex_ = 0;
    mutable FixedText<40> caption_, mixText_, pageText_, tabBuf_, unitText_, scText_;
    mutable std::array<char, 128> titleText_{};
    mutable std::uint64_t paintedSerial_ = 0;
    bool editorTouch_ = false;
    mutable FixedText<64> bannerText_;
    mutable std::array<std::array<char, 24>, kMaxSegments> segmentText_{};
    mutable std::array<std::string_view, kMaxSegments> segmentItems_{};
    mutable std::array<char, 32> valueText_{};
    mutable std::array<std::array<char, 16>, base::kTracks + base::kRacks> scItemLabels_{};
    mutable std::array<float, 2> paintedIn_{}, paintedOut_{}, paintedTelemetry_{};
    mutable bool paintedSpectrumValid_ = false;
    mutable std::array<float, FxLiveView::kSpectrumBins> paintedSpectrum_{};
    mutable bool paintedAfsActive_ = false;
};

std::unique_ptr<Widget> makeEffectPanel(const ScreenSpec& s, const BodyArgs& a)
{
    if (s.id == "device.fx")
        return std::make_unique<EffectPanel>(a, FxSlot::Fx1, false, true);
    if (s.id == "mixer.busFx" && a.host != nullptr) // the page MIXER asked for ("mixer.busPage"), else the last shown
    {
        if (const auto* v = a.host->viewAs<MixerView>("mixer"))
        {
            busPage() = v->busPage == 1 ? FxSlot::Master : FxSlot::Send;
            busSendB() = v->busPage == 2;
        }
    }
    const auto slot = s.id == "track.fx2" ? FxSlot::Fx2 : s.id == "mixer.busFx" ? busPage() : FxSlot::Fx1;
    const bool sendB = s.id == "mixer.busFx" && busSendB();
    return std::make_unique<EffectPanel>(a, slot, sendB, false);
}
} // namespace

void registerEffects(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("EffectPanel", &makeEffectPanel);
    screens.add(ScreenSpec{.id = "track.fx1",
                           .title = "FX1",
                           .parent = "track.menu",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = {},
                           .bodyComponent = "EffectPanel",
                           .strip = {"FX1", {}}});
    screens.add(ScreenSpec{.id = "track.fx2",
                           .title = "FX2",
                           .parent = "track.menu",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = {},
                           .bodyComponent = "EffectPanel",
                           .strip = {"FX2", {}}});
    screens.add(ScreenSpec{.id = "mixer.busFx",
                           .title = "MASTER/SEND FX",
                           .parent = "mixer",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "EffectPanel",
                           .strip = {"SEND FX", {}}});
    screens.add(ScreenSpec{.id = "device.fx",
                           .title = "DEVICE CHAIN FX",
                           .parent = "home",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "EffectPanel",
                           .strip = {"DEVICE", {}}});
}
} // namespace gui::screens
