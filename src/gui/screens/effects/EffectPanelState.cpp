#include "gui/screens/effects/EffectPanel.h"

#include "gui/screens/TrackInfo.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EffectIcon.h"

#include <algorithm>
#include <cmath>

namespace gui::screens::effects_detail
{
EffectPanel::EffectPanel(const BodyArgs& a, FxSlot slot, bool sendB, bool deviceMode)
    : host_(a.host), slot_(slot), sendB_(sendB), deviceMode_(deviceMode)
{
    EffectIcon::warm();
    (void)arcTable();
}

void EffectPanel::build(DrawList& dl, const UiContext& ctx) const
{
    if (host_ == nullptr)
        return;
    refresh();
    snapshotPaintedFxMod();
    const auto& p = ctx.palette;
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    if (deviceMode_)
        FolderTabs::draw(dl, ctx, deviceTabsModel(deviceView()));
    else
        dl.fill(kPanel, p.surface1, rad);
    paintHeader(dl, ctx);
    if (editing())
    {
        paintEditor(dl, ctx);
        if (! deviceMode_)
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
        paintedTelemetrySeq_ = 0;
        paintedTelemetryActive_ = 0;
        dl.text(640, deviceMode_ ? (kDevVisualZone.y + kDevVisualZone.h * 0.45f) : (kPanel.y + kPanel.h / 2),
                Align::Centre, TextStyleId::Body, p.text3,
                deviceMode_ ? "EMPTY SLOT" : "No effect in this slot. SELECT FX to choose one.");
        return;
    }
    paintOptions(dl, ctx);
    paintVisual(dl, ctx);
    if (! deviceMode_)
        paintKnobs(dl, ctx);
}

bool EffectPanel::dirty(double nowMs) const
{
    if (host_ == nullptr)
        return false;
    const auto* v = view();
    const auto* dv = deviceView();
    const auto* pv = pluginView();
    const auto* dc = deviceChainView();
    const auto* live = host_->viewAs<FxLiveView>("fx.live");
    const auto* tel = host_->viewAs<viewmodel::FxTelemetrySnapshot>(viewmodel::kFxTelemetryView);
    if ((v != nullptr ? v->changes : 0) != key_.changes || (dv != nullptr ? dv->changes : 0) != key_.deviceChanges ||
        (pv != nullptr ? pv->changes : 0) != key_.pluginChanges ||
        (dc != nullptr ? dc->changes : 0) != key_.chainChanges)
        return true;
    if (deviceMode_ && isAfsActive() != paintedAfsActive_)
        return true;
    const auto* mod = host_->viewAs<viewmodel::FocusedModSnapshot>(viewmodel::kFocusedModView);
    const int logicalSlot = currentLogicalSlot();
    const bool modMatches =
        mod != nullptr && mod->valid != 0 && logicalSlot >= 0 && static_cast<int>(mod->fxSlot) == logicalSlot;
    const std::uint16_t curSlot = modMatches ? mod->fxSlot : static_cast<std::uint16_t>(0xFFFFu);
    const std::uint8_t curMask = modMatches ? mod->fxMask : std::uint8_t{0};
    if (curSlot != paintedFxModSlot_ || curMask != paintedFxModMask_)
        return true;
    if (curMask != 0)
    {
        for (int k = 0; k < kKnobs; ++k)
            if (mod->fxKnobActive(k) && std::fabs(mod->fxVal01[static_cast<std::size_t>(k)] -
                                                  paintedFxModVal_[static_cast<std::size_t>(k)]) > 1e-4f)
                return true;
    }
    if (editing())
        return pv != nullptr && pv->pixels != nullptr && pv->serial != paintedSerial_;
    if (visual_ && ! fxIsNone(slot().effect))
    {
        if (tel != nullptr && tel->valid != 0)
        {
            if (tel->active != 0 && tel->seq != paintedTelemetrySeq_)
                return true;
            if (tel->active != paintedTelemetryActive_)
                return true;
        }
        else if (paintedTelemetryActive_ != 0)
        {
            return true;
        }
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

FolderTabsModel EffectPanel::deviceTabsModel(const DeviceSlotView* dv) const noexcept
{
    int active = 0;
    if (dv != nullptr)
    {
        for (int i = 0; i < kDeviceScopeCount; ++i)
            if (static_cast<int>(kDeviceScopeTabs[static_cast<std::size_t>(i)].scope) == dv->scope)
                active = i;
    }
    return FolderTabsModel{
        .container = kPanel,
        .tabHeight = kDevTabH,
        .tabWidth = kDevTabW,
        .tabStripW = kDevTabStripW,
        .tabGap = kDevTabGap,
        .tabs = kDevFolderTabs,
        .active = active,
        .pressed = -1,
    };
}

PresetSource* EffectPanel::presetSource() const
{
    if (deviceMode_)
    {
        if (! isPlugin())
            return nullptr;
        const auto* v = host_ != nullptr ? host_->viewAs<FxPresetsView>("fx.presets") : nullptr;
        if (v != nullptr && v->device != nullptr)
            return v->device;
        return host_ != nullptr ? plugin().presets.source : nullptr;
    }
    const auto* v = host_ != nullptr ? host_->viewAs<FxPresetsView>("fx.presets") : nullptr;
    if (v != nullptr)
        return sendB_ ? v->sendB : v->slots[static_cast<std::size_t>(slot_)];
    return host_ != nullptr && isPlugin() ? plugin().presets.source : nullptr; // an app without "fx.presets"
}

int EffectPanel::headerCount() const noexcept
{
    if (deviceMode_)
    {
        int n = kDeviceHeaderFixed + deviceChainCap(); // scope tabs + action buttons + chain cards
        if (deviceActiveInMode())
        {
            if (isPlugin())
                ++n;
            if (isPlugin() && plugin().screen)
                ++n;
            if (showsPage())
                ++n;
        }
        return n;
    }
    int n = fxIsInsert(slot_) ? 2 : 3;
    if (isPlugin())
        ++n;
    if (isPlugin() && plugin().screen)
        ++n;
    if (showsPage())
        ++n;
    return n;
}

EffectPanel::Key EffectPanel::currentKey() const
{
    const auto* v = view();
    const auto* dv = deviceView();
    const auto* pv = pluginView();
    const auto* dc = deviceChainView();
    const FxSlotView& activeSlot =
        dv != nullptr ? dv->slot : ((v != nullptr && sendB_ && slot_ == FxSlot::Send) ? v->sendB : fxSlotOf(v, slot_));
    return {slot_,
            sendB_,
            deviceMode_,
            scene(),
            track(),
            activeSlot.effect,
            v != nullptr ? v->changes : 0,
            dv != nullptr ? dv->changes : 0,
            pv != nullptr ? pv->changes : 0,
            dc != nullptr ? dc->changes : 0};
}

void EffectPanel::refresh() const
{
    const auto k = currentKey();
    if (! bound_ || ! (k == key_))
        rebind(k);
}

int EffectPanel::currentLogicalSlot() const noexcept
{
    if (host_ == nullptr)
        return -1;
    if (const auto* dv = deviceView(); dv != nullptr)
        return dv->globalSlot;
    if (sendB_ && slot_ == FxSlot::Send)
        return kSendBSlotBase;
    switch (slot_)
    {
    case FxSlot::Fx1:
        return (track() - 1) * base::kTrackChainMax;
    case FxSlot::Fx2:
        return (track() - 1) * base::kTrackChainMax + 1;
    case FxSlot::Send:
        return base::kTracks * base::kTrackChainMax + base::kRackBuses * base::kRackChainMax;
    case FxSlot::Master:
        return kSendBSlotBase + base::kSendChainMax;
    }
    return -1;
}

void EffectPanel::snapshotPaintedFxMod() const noexcept
{
    if (host_ == nullptr)
    {
        paintedFxModSlot_ = 0xFFFFu;
        paintedFxModMask_ = 0;
        paintedFxModVal_ = {};
        return;
    }
    const auto* mod = host_->viewAs<viewmodel::FocusedModSnapshot>(viewmodel::kFocusedModView);
    const int logicalSlot = currentLogicalSlot();
    if (mod != nullptr && mod->valid != 0 && logicalSlot >= 0 && static_cast<int>(mod->fxSlot) == logicalSlot)
    {
        paintedFxModSlot_ = mod->fxSlot;
        paintedFxModMask_ = mod->fxMask;
        paintedFxModVal_ = mod->fxVal01;
    }
    else
    {
        paintedFxModSlot_ = 0xFFFFu;
        paintedFxModMask_ = 0;
        paintedFxModVal_ = {};
    }
}

void EffectPanel::stripColumn(int column0, ParamColumnModel& c) const
{
    if (host_ == nullptr || column0 < 0 || column0 >= kKnobs)
        return;
    const auto* mod = host_->viewAs<viewmodel::FocusedModSnapshot>(viewmodel::kFocusedModView);
    const int logicalSlot = currentLogicalSlot();
    if (mod != nullptr && mod->valid != 0 && logicalSlot >= 0 && static_cast<int>(mod->fxSlot) == logicalSlot &&
        mod->fxKnobActive(column0))
    {
        c.hasModTick = true;
        c.modValue01 = mod->fxKnobValue(column0);
    }
}

bool EffectPanel::isAfsActive() const noexcept
{
    if (const auto* dv = deviceView(); dv != nullptr && dv->afsActive)
        return true;
    const auto* live = host_->viewAs<FxLiveView>("fx.live");
    if (live != nullptr && live->afsActive)
        return true;
    return host_->values().spec("afs.active") != nullptr && host_->values().get("afs.active", activeScope()) >= 0.5f;
}

std::uint16_t EffectPanel::activeScope() const noexcept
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

bool EffectPanel::lockedValue(const ColumnSpec& s, std::string_view key, float& v) const
{
    if (deviceMode_ || sendB_)
        return false;
    const auto& st = host_->state();
    return st.stepHeld > 0 && s.lockable && host_->values().lockOf(key, st.trackScope(), st.heldPatternStep(), v);
}

std::uint32_t EffectPanel::ink(const tk::Palette& p) const noexcept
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

void EffectPanel::rebind(const Key& k) const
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
    auto& tabBuf = tabBufs_[stripIndex_];
    if (dv != nullptr)
    {
        switch (static_cast<DeviceScope>(dv->scope))
        {
        case DeviceScope::Master:
            tabBuf.format("MASTER %d", dv->unit + 1);
            break;
        case DeviceScope::Scene:
            tabBuf.format("RACK %02d.%d", dv->rack + 1, dv->unit + 1);
            break;
        case DeviceScope::Track:
        {
            const int rack1 = ((dv->rack >= 0 ? dv->rack : host_->state().activeScene()) & (base::kRacks - 1)) + 1;
            tabBuf.format("R%02d T%02d.%d", rack1, (dv->bus & (base::kTracks - 1)) + 1, dv->unit + 1);
            break;
        }
        case DeviceScope::SendA:
            tabBuf.format("SEND A %d", dv->unit + 1);
            break;
        case DeviceScope::SendB:
            tabBuf.format("SEND B %d", dv->unit + 1);
            break;
        }
        strip.tab = tabBuf.view();
    }
    else
    {
        strip.tab = (sendB_ && slot_ == FxSlot::Send) ? std::string_view("SEND B FX") : fxTab(slot_);
    }
    strip.groupMask = 0;
    for (std::size_t n = 0; n < strip.columns.size(); ++n)
        strip.columns[n] = columns_[n] != nullptr ? s.columns[n] : std::string_view{};
    host_->bindStrip(&strip);
    if (k.effect != key_.effect)
    {
        selectedEqBand_ = 0;
        activeVisualMacro_ = -1;
    }
    // Visual: keep the renderer while the kind is unchanged (CHORUS → PHASER keeps the lfoCurve).
    const std::string_view kind = fxvis::resolveVisualKind(s.effect, s.visual);
    const RectF targetZone = deviceMode_ ? kDevVisualZone : fxvis::kZone;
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
        if (isPlugin() && ! plugin().loaded)
        {
            caption_.format("PLUGIN UNAVAILABLE");
        }
        else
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
        }
        unitText_.format("UNIT %d/%d", dv->unit + 1, dv->capacity);
        const auto tapLbl = sidechainTapLabel(dv->sidechainTap);
        switch (dv->sidechainKind)
        {
        case 1:
            if (dv->sidechainRack >= 0)
                scText_.format("SC R%02d>T%02d [%.*s]", dv->sidechainRack + 1, dv->sidechainIndex + 1,
                               static_cast<int>(tapLbl.size()), tapLbl.data());
            else
                scText_.format("SC T%02d [%.*s]", dv->sidechainIndex + 1, static_cast<int>(tapLbl.size()),
                               tapLbl.data());
            break;
        case 2:
            scText_.format("SC R%02d [%.*s]", dv->sidechainIndex + 1, static_cast<int>(tapLbl.size()), tapLbl.data());
            break;
        case 3:
            scText_.format("SC SEND %s [%.*s]", dv->sidechainIndex == 1 ? "B" : "A", static_cast<int>(tapLbl.size()),
                           tapLbl.data());
            break;
        case 4:
            scText_.format("SC MASTER [%.*s]", static_cast<int>(tapLbl.size()), tapLbl.data());
            break;
        default:
            scText_.format("SC OFF");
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
    if (focus_ >= 0)
        focus_ = std::min(focus_, std::max(0, focusCount() - 1));
    key_ = k;
}

int EffectPanel::focusCount() const noexcept
{
    int n = headerCount();
    if (deviceMode_ ? ! deviceActiveInMode() : (! fxIsInsert(slot_) && ! fxActive(slot_, mode())))
        return n + 1; // the banner's USE … button
    for (const auto c : cellOption_)
        n += c >= 0 ? 1 : 0;
    return n;
}

EffectPanel::Target EffectPanel::focusTargetAt(int index, int& sub) const noexcept
{
    sub = 0;
    if (deviceMode_)
    {
        if (index <= 0)
            return Target::ScopeTab;
        if (index < kDeviceScopeCount)
        {
            sub = index;
            return Target::ScopeTab;
        }
        static constexpr Target kActionTargets[] = {Target::MoveLeft, Target::MoveRight, Target::SelectFx,
                                                    Target::DeleteFx, Target::Sidechain, Target::SidechainTap,
                                                    Target::Afs};
        static_assert(std::size(kActionTargets) == kDeviceActionCount);
        if (index < kDeviceHeaderFixed)
            return kActionTargets[static_cast<std::size_t>(index - kDeviceScopeCount)];
        const int cap = deviceChainCap();
        if (index < kDeviceHeaderFixed + cap)
        {
            sub = index - kDeviceHeaderFixed;
            return Target::ChainCard;
        }
        int i = index - (kDeviceHeaderFixed + cap);
        if (! deviceActiveInMode())
            return Target::Banner;
        if (isPlugin() && i-- == 0)
            return Target::Presets;
        if (isPlugin() && plugin().screen && i-- == 0)
            return Target::Editor;
        if (showsPage() && i-- == 0)
            return Target::PluginPage;
        sub = i;
        return Target::OptionCell;
    }
    const int header = ! fxIsInsert(slot_) ? 3 : 2;
    if (index <= 0)
        return Target::SelectFx;
    if (index == 1)
        return Target::Bypass;
    if (index == 2 && header == 3)
        return Target::BusPage;
    int i = index - header;
    if (isPlugin() && i-- == 0)
        return Target::Presets;
    if (isPlugin() && plugin().screen && i-- == 0)
        return Target::Editor;
    if (showsPage() && i-- == 0)
        return Target::PluginPage;
    if (! fxIsInsert(slot_) && ! fxActive(slot_, mode()))
        return Target::Banner;
    sub = i;
    return Target::OptionCell;
}

// The option's enum labels (its spec's format of each value), for a Segmented control.
int EffectPanel::segmentLabels(const ColumnSpec& s) const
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
} // namespace gui::screens::effects_detail
