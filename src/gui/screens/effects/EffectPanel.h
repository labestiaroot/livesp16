// EffectPanel (components/visuals.md "EffectPanel"; UID-825…842): the one panel every effect in every slot is edited
// on, generated from what the "fx.slots" view says of the slot's effect — no effect has a bespoke screen (UID-217).
#pragma once

#include "gui/core/Owners.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/Widget.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/EffectScreensGeometry.h"
#include "gui/screens/effects/FxPluginView.h"
#include "viewmodel/FeedsView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace gui::screens::effects_detail
{
class EffectPanel final : public Widget, public PresetOwner, public StripOwner
{
public:
    enum class Target : std::uint8_t
    {
        SelectFx,
        Bypass,
        BusPage,
        OptionCell,
        Banner,
        Presets,      // PLUGIN: PRESETS
        Editor,       // PLUGIN: EDITOR | SLOT MIX
        PluginPage,   // PLUGIN: the encoders' page
        ScopeTab,     // DeviceView: TRK / RCK / SND A / SND B / MST
        MoveLeft,     // DeviceView: <
        MoveRight,    // DeviceView: >
        DeleteFx,     // DeviceView: DEL
        Sidechain,    // DeviceView: SC
        SidechainTap, // DeviceView: SC TAP (POST | PRE | POST-FX)
        Afs,          // DeviceView: AFS
        ChainCard     // DeviceView: chain cards 0..cap-1
    };

    EffectPanel(const BodyArgs& a, FxSlot slot, bool sendB = false, bool deviceMode = false);

    RectF bounds() const noexcept override { return kPanel; }
    void build(DrawList& dl, const UiContext& ctx) const override;
    bool dirty(double nowMs) const override;
    bool handle(const hal::ControlEvent& e, UiContext& ctx) override;

    // PresetOwner: the shown slot's presets (view "fx.presets"; the PRESET card in the context bar).
    PresetSource* presetSource() const override;

    // StripOwner: target the viewed device's rack/track scope rather than the globally selected track.
    std::optional<std::uint16_t> stripScope() const noexcept override { return activeScope(); }
    void stripColumn(int column0, ParamColumnModel& c) const override;

private:
    using Control = FxOptionView::Control;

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
        return deviceMode_ ? devOptionCellRect(col, span) : cell(col, span);
    }
    RectF bannerRect() const noexcept { return deviceMode_ ? kDeviceBanner : kBanner; }
    RectF bannerButtonRect() const noexcept { return deviceMode_ ? kDeviceBannerButton : kBannerButton; }
    RectF presetsRect() const noexcept { return deviceMode_ ? devOptionCellRect(4) : kPresets; }
    RectF editorModeRect() const noexcept { return deviceMode_ ? devOptionCellRect(5) : kEditorMode; }
    RectF editorZone() const noexcept { return deviceMode_ ? kDeviceEditor : kEditor; }
    RectF editorRect(int w, int h) const noexcept { return editorRectIn(editorZone(), w, h); }

    FolderTabsModel deviceTabsModel(const DeviceSlotView* dv) const noexcept;
    int deviceChainCap() const noexcept
    {
        const auto* dv = deviceView();
        const int scope = dv != nullptr ? dv->scope : static_cast<int>(DeviceScope::Track);
        const auto* scopeView = chainScopeFor(deviceChainView(), scope);
        return std::clamp(scopeView != nullptr ? scopeView->capacity
                                               : (dv != nullptr ? dv->capacity : base::kTrackChainMax),
                          1, base::kTrackChainMax);
    }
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

    const FxPluginView* pluginView() const noexcept { return host_->viewAs<FxPluginView>("fx.plugin"); }
    bool isPlugin() const noexcept { return slot().effect == "plugin"; }
    const FxPluginSlotView& plugin() const noexcept
    {
        const auto* pv = pluginView();
        if (deviceMode_)
            return pv != nullptr ? pv->device : fxPluginOf(nullptr, 0);
        return fxPluginOf(pv, static_cast<int>(slot_));
    }
    bool editing() const noexcept { return isPlugin() && plugin().screen && plugin().editor; }
    bool showsPage() const noexcept
    {
        return isPlugin() && ! editing() && plugin().pageCount > 0 &&
               (deviceMode_ ? deviceActiveInMode() : (fxIsInsert(slot_) || fxActive(slot_, mode())));
    }
    int headerCount() const noexcept;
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

    Key currentKey() const;
    void refresh() const;
    int currentLogicalSlot() const noexcept;
    void snapshotPaintedFxMod() const noexcept;
    bool isAfsActive() const noexcept;
    std::uint16_t activeScope() const noexcept;
    float value(std::string_view key) const { return host_->values().get(key, activeScope()); }
    void setValue(std::string_view key, float v) { host_->values().set(key, activeScope(), v); }
    bool lockedValue(const ColumnSpec& s, std::string_view key, float& v) const;
    std::uint32_t ink(const tk::Palette& p) const noexcept;
    void rebind(const Key& k) const;
    int focusCount() const noexcept;
    Target focusTargetAt(int index, int& sub) const noexcept;
    Target focusTarget() const noexcept
    {
        int sub = 0;
        return focusTargetAt(focus_, sub);
    }
    int segmentLabels(const ColumnSpec& s) const;
    int enumIndex(const ColumnSpec& s, float v) const noexcept
    {
        return std::max(0, static_cast<int>(std::lround(v - s.minValue)));
    }

    // --- paint ---
    void paintDeviceChain(DrawList& dl, const UiContext& ctx, const DeviceSlotView* dv) const;
    void paintHeader(DrawList& dl, const UiContext& ctx) const;
    void paintOptions(DrawList& dl, const UiContext& ctx) const;
    void paintVisual(DrawList& dl, const UiContext& ctx) const;
    void paintEditor(DrawList& dl, const UiContext& ctx) const;
    void paintKnobs(DrawList& dl, const UiContext& ctx, bool editor = false) const;

    // --- input ---
    void selectBusPage(FxSlot page);
    void openChainSelectGrid(int scope, int unit, std::span<const popups::FxChoice> choices,
                             std::string_view curEffect);
    void openDeviceSelectFx();
    void openDeviceSidechainPicker();
    void cycleDeviceSidechainTap();
    void activateOption(int oi, float x);
    void activateTarget(Target t);
    bool editorInput(const hal::ControlEvent& e);
    void activate(int index, float x = -1);

    // --- touch (EffectPanelTouch.cpp) ---
    bool handleVisualTouch(const hal::ControlEvent& e, UiContext& ctx);
    void updateVisualOverlay(float fx, float fy, std::string_view label, int colIdx, gui::touch::GesturePhase phase,
                             float ghost01, int catchDir, RectF targetRect, bool crosshair);
    void applyKnob01(int colIdx, float val01);
    float readKnob01(int colIdx) const;
    void cancelTouchGestures();

    ScreenHost* host_;
    FxSlot slot_;
    mutable bool sendB_ = false;
    bool deviceMode_ = false;
    mutable int focus_ = -1;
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
    mutable FixedText<40> caption_, mixText_, pageText_, unitText_, scText_;
    mutable std::array<FixedText<40>, 2> tabBufs_{};
    mutable std::array<char, 128> titleText_{};
    mutable std::uint64_t paintedSerial_ = 0;
    bool editorTouch_ = false;
    mutable FixedText<64> bannerText_;
    mutable std::array<std::array<char, 24>, kMaxSegments> segmentText_{};
    mutable std::array<std::string_view, kMaxSegments> segmentItems_{};
    mutable std::array<char, 32> valueText_{};
    mutable std::array<float, 2> paintedIn_{}, paintedOut_{}, paintedTelemetry_{};
    mutable bool paintedSpectrumValid_ = false;
    mutable std::array<float, FxLiveView::kSpectrumBins> paintedSpectrum_{};
    mutable bool paintedAfsActive_ = false;
    mutable std::uint32_t paintedTelemetrySeq_ = 0;
    mutable std::uint8_t paintedTelemetryActive_ = 0;
    mutable std::uint8_t paintedFxModMask_ = 0;
    mutable std::uint16_t paintedFxModSlot_ = 0xFFFFu;
    mutable std::array<float, kKnobs> paintedFxModVal_{};
    gui::touch::TouchReorder chainReorder_{};
    int reorderSourceSlot_ = -1, reorderTargetSlot_ = -1;
    float reorderFingerX_ = 0.0f, reorderStartX_ = 0.0f;
    enum class VisualDragMode : std::uint8_t
    {
        None,
        Pickup1D,
        Pickup2D
    };
    VisualDragMode visualDragMode_ = VisualDragMode::None;
    gui::touch::TouchPickup1D visualPickup1D_{};
    gui::touch::TouchPickup2D visualPickup2D_{};
    int dragColX_ = -1, dragColY_ = -1;
    bool drag1DHorizontal_ = false;
    RectF dragTargetRect_{};
    mutable int selectedEqBand_ = 0;
    mutable int activeVisualMacro_ = -1;
    double lastVisualTapMs_ = -1e9;
    float lastVisualTapX_ = -1e9f, lastVisualTapY_ = -1e9f;
    int lastVisualTapTarget_ = -1;
};
} // namespace gui::screens::effects_detail
