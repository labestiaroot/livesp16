#include "gui/screens/effects/EffectPanel.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/Segmented.h"
#include "gui/widgets/Toggle.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

namespace gui::screens::effects_detail
{
void EffectPanel::paintDeviceChain(DrawList& dl, const UiContext& ctx, const DeviceSlotView* dv) const
{
    const auto& p = ctx.palette;
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    const int scope = dv != nullptr ? dv->scope : static_cast<int>(DeviceScope::Track);
    const auto* chain = deviceChainView();
    const auto* scopeView = chainScopeFor(chain, scope);
    const int cap =
        std::clamp(scopeView != nullptr ? scopeView->capacity : (dv != nullptr ? dv->capacity : base::kTrackChainMax),
                   1, base::kTrackChainMax);
    const int activeUnit = dv != nullptr ? dv->unit : 0;
    const bool draggingReorder = chainReorder_.isDragging() && reorderSourceSlot_ >= 0 && reorderSourceSlot_ < cap;
    std::string_view ghostEff{};
    std::string_view ghostName{};
    bool ghostBypassed = false;
    int focusSub = -1;
    const bool cardFocused = focus_ >= 0 && focusTargetAt(focus_, focusSub) == Target::ChainCard;
    for (int slotIdx = 0; slotIdx < cap; ++slotIdx)
    {
        const RectF card = devCardRect(cap, slotIdx);
        if (slotIdx + 1 < cap)
        {
            const RectF next = devCardRect(cap, slotIdx + 1);
            dl.text((card.right() + next.x) * 0.5f, card.y + card.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    p.text3, ">");
        }
        const DeviceSlotSummary* sum =
            scopeView != nullptr ? &scopeView->slots[static_cast<std::size_t>(slotIdx)] : nullptr;
        const bool available = sum == nullptr || sum->available;
        if (! available)
        {
            dl.fill(card, p.surface1, rad);
            dl.text(card.x + card.w * 0.5f, card.y + card.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption, p.text3,
                    "\xE2\x80\x94");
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
            dl.fill(card, active ? p.surface2 : p.surface1, rad);
            dl.stroke({card.x + 0.8f, card.y + 0.8f, card.w - 1.6f, card.h - 1.6f}, active ? p.accent : p.border,
                      active ? ctx.style.focusOutlineWidth : 1.0f, rad);
            dl.text(card.x + card.w * 0.5f, card.y + card.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    active ? p.text1 : p.text3, "+ EMPTY");
            if (cardFocused && focusSub == slotIdx)
                draw::focusRing(dl, p, card, rad);
            continue;
        }
        const bool dimmed = draggingReorder && slotIdx == reorderSourceSlot_;
        if (dimmed)
        {
            ghostEff = eff;
            ghostName = dispName;
            ghostBypassed = bypassed;
        }
        const float alpha = dimmed ? 0.35f : 1.0f;
        const std::uint32_t cardFill = active ? p.surface3 : p.surface2;
        dl.fill(card, dimmed ? theme::withOpacity(cardFill, alpha) : cardFill, rad);
        if (dimmed)
            dl.stroke({card.x + 0.5f, card.y + 0.5f, card.w - 1.0f, card.h - 1.0f}, theme::withOpacity(p.border, 0.45f),
                      1.0f, rad);
        else if (active)
            dl.stroke({card.x + 1.0f, card.y + 1.0f, card.w - 2.0f, card.h - 2.0f}, p.accent,
                      ctx.style.focusOutlineWidth, rad);
        else
            dl.stroke({card.x + 0.5f, card.y + 0.5f, card.w - 1.0f, card.h - 1.0f}, p.border, 1.0f, rad);

        const std::uint32_t iconInk = bypassed ? p.text3 : p.accent;
        EffectIcon::draw(dl, gui::resolveEffectIconId(eff), card.x + 8.0f, card.y + (card.h - 20.0f) * 0.5f, 20.0f,
                         dimmed ? theme::withOpacity(iconInk, alpha) : iconInk);

        const RectF byp = devCardBypassRect(cap, slotIdx);
        const float nameX = card.x + 34.0f;
        const float maxNameW = std::max(24.0f, (byp.x - 6.0f) - nameX);
        std::array<char, 64> nameBuf{};
        auto shown = TrackTile::middleTruncate(dispName, maxNameW, TextStyleId::Label, ctx.measure, nameBuf.data(),
                                               nameBuf.size());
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
        const std::uint32_t nameInk = bypassed ? p.text2 : p.text1;
        dl.text(nameX, card.y + card.h * 0.5f + 1.0f, Align::Left, TextStyleId::Label,
                dimmed ? theme::withOpacity(nameInk, alpha) : nameInk, shown);

        const std::uint32_t bypBg = bypassed ? p.surface1 : (active ? p.surface2 : p.surface3);
        const std::uint32_t bypFg = bypassed ? p.warn : p.accent;
        dl.fill(byp, dimmed ? theme::withOpacity(bypBg, alpha) : bypBg, rad);
        dl.stroke({byp.x + 0.6f, byp.y + 0.6f, byp.w - 1.2f, byp.h - 1.2f},
                  dimmed ? theme::withOpacity(bypFg, alpha) : bypFg, 1.2f, rad);
        dl.text(byp.x + byp.w * 0.5f, byp.y + byp.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                dimmed ? theme::withOpacity(bypFg, alpha) : bypFg, bypassed ? "BYP" : "ON");
        if (cardFocused && focusSub == slotIdx)
            draw::focusRing(dl, p, card, rad);
    }
    if (draggingReorder)
    {
        const int target = std::clamp(reorderTargetSlot_, 0, cap - 1);
        const RectF targetCard = devCardRect(cap, target);
        const float barX = target > reorderSourceSlot_ ? (targetCard.right() - 2.0f) : (targetCard.x - 2.0f);
        dl.fill({barX, targetCard.y - 4.0f, 4.0f, targetCard.h + 8.0f}, p.accent, 2.0f);
        if (! fxIsNone(ghostEff))
        {
            const RectF srcCard = devCardRect(cap, reorderSourceSlot_);
            const float ghostX = std::clamp(srcCard.x + (reorderFingerX_ - reorderStartX_), 24.0f, 1256.0f - srcCard.w);
            const RectF ghost{ghostX, srcCard.y - 3.0f, srcCard.w, srcCard.h};
            dl.fill(ghost, theme::withOpacity(p.surface3, 0.85f), rad);
            dl.stroke(ghost, p.accent, 2.0f, rad);
            EffectIcon::draw(dl, gui::resolveEffectIconId(ghostEff), ghost.x + 8.0f, ghost.y + (ghost.h - 20.0f) * 0.5f,
                             20.0f, ghostBypassed ? p.text3 : p.accent);
            const float gNameX = ghost.x + 34.0f;
            const float gMaxW = std::max(24.0f, ghost.w - 44.0f);
            std::array<char, 64> gBuf{};
            const auto gShown =
                TrackTile::middleTruncate(ghostName, gMaxW, TextStyleId::Label, ctx.measure, gBuf.data(), gBuf.size());
            dl.text(gNameX, ghost.y + ghost.h * 0.5f + 1.0f, Align::Left, TextStyleId::Label,
                    ghostBypassed ? p.text2 : p.text1, gShown);
        }
    }
}

void EffectPanel::paintHeader(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    const auto& s = slot();
    int focusSub = 0;
    const auto target = focusTargetAt(focus_, focusSub);
    if (deviceMode_)
    {
        const auto* dv = deviceView();
        const bool afsOn = isAfsActive();
        paintedAfsActive_ = afsOn;

        // Focus ring on FolderTabs when navigated by rotary Selector.
        if (focus_ >= 0 && target == Target::ScopeTab && focusSub >= 0 && focusSub < kDeviceScopeCount)
            draw::focusRing(dl, p, FolderTabs::tabRect(deviceTabsModel(dv), focusSub), rad);

        ButtonModel moveLeft;
        moveLeft.label = "<";
        moveLeft.disabled = dv == nullptr || dv->unit <= 0;
        moveLeft.focused = focus_ >= 0 && target == Target::MoveLeft;
        Button::draw(dl, ctx, kDevMoveLeft, moveLeft);

        ButtonModel moveRight;
        moveRight.label = ">";
        moveRight.disabled = dv == nullptr || dv->unit + 1 >= dv->capacity;
        moveRight.focused = focus_ >= 0 && target == Target::MoveRight;
        Button::draw(dl, ctx, kDevMoveRight, moveRight);

        ButtonModel addBtn;
        addBtn.label = "+ ADD";
        addBtn.focused = focus_ >= 0 && target == Target::SelectFx;
        Button::draw(dl, ctx, kDevAdd, addBtn);

        ButtonModel delBtn;
        delBtn.label = "DEL";
        delBtn.style = ButtonStyle::Destructive;
        delBtn.disabled = dv == nullptr || fxIsNone(s.effect);
        delBtn.focused = focus_ >= 0 && target == Target::DeleteFx;
        Button::draw(dl, ctx, kDevDel, delBtn);

        ButtonModel scBtn;
        scBtn.label = scText_.view();
        scBtn.focused = focus_ >= 0 && target == Target::Sidechain;
        Button::draw(dl, ctx, kDevSc, scBtn);

        const bool scActive = dv != nullptr && dv->sidechainKind != 0;
        ButtonModel scTapBtn;
        scTapBtn.label = sidechainTapLabel(dv != nullptr ? dv->sidechainTap : 0);
        scTapBtn.style = scActive ? ButtonStyle::Primary : ButtonStyle::Plain;
        scTapBtn.disabled = ! scActive;
        scTapBtn.focused = focus_ >= 0 && target == Target::SidechainTap;
        Button::draw(dl, ctx, kDevScTap, scTapBtn);

        ButtonModel afsBtn;
        afsBtn.label = afsOn ? "AFS ON" : "AFS";
        afsBtn.style = afsOn ? ButtonStyle::Primary : ButtonStyle::Plain;
        afsBtn.focused = focus_ >= 0 && target == Target::Afs;
        Button::draw(dl, ctx, kDevAfs, afsBtn);

        paintDeviceChain(dl, ctx, dv);
        draw::hline(dl, 24, 1256, kDevDividerY, p.border);

        if (deviceActiveInMode() && ! fxIsNone(s.effect))
        {
            if (isPlugin())
            {
                ButtonModel presets;
                presets.label = "PRESETS";
                presets.focused = focus_ >= 0 && target == Target::Presets;
                Button::draw(dl, ctx, presetsRect(), presets);
                if (plugin().screen)
                {
                    ButtonModel ed;
                    ed.label = editing() ? "SLOT MIX" : "EDITOR";
                    ed.focused = focus_ >= 0 && target == Target::Editor;
                    Button::draw(dl, ctx, editorModeRect(), ed);
                }
            }
            EffectIcon::draw(dl, gui::resolveEffectIconId(s.effect, s.icon), 32, 308, 24, p.text1);
            dl.text(64, 320, Align::Left, TextStyleId::Caption, (isPlugin() && ! plugin().loaded) ? p.warn : p.text2,
                    caption_.view());
            const float capW = ctx.measure ? ctx.measure(TextStyleId::Caption, caption_.view())
                                           : 7.0f * static_cast<float>(caption_.view().size());
            const float titleX = 64.0f + capW + 12.0f;
            const std::string_view rawTitle =
                (isPlugin() && ! plugin().name.empty()) ? plugin().name : (s.name.empty() ? s.effect : s.name);
            const float maxTitleW = std::max(60.0f, 640.0f - titleX);
            const auto title = TrackTile::middleTruncate(rawTitle, maxTitleW, TextStyleId::BodyStrong, ctx.measure,
                                                         titleText_.data(), titleText_.size());
            dl.text(titleX, 320, Align::Left, TextStyleId::BodyStrong, p.text1, title);
            if (s.mixHint && ! editing())
            {
                dl.fill({660, 308, 232, 24}, p.surface2, rad);
                dl.stroke({660, 308, 232, 24}, p.border, 1.0f, rad);
                glyph::draw(dl, glyph::Kind::Info, 668, 312, 16, p.text2);
                dl.text(692, 320, Align::Left, TextStyleId::Caption, p.text2, mixText_.view());
            }
        }
        return;
    }
    const std::string_view effect = fxIsNone(s.effect) ? std::string_view("none") : s.effect;
    EffectIcon::draw(dl, gui::resolveEffectIconId(effect, s.icon), 40, 168, 40, p.text1);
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
        dl.fill(kMixHint, p.surface2, rad);
        dl.stroke(kMixHint, p.border, 1.0f, rad);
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

void EffectPanel::paintOptions(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto& sv = slot();
    const bool inactiveBus = deviceMode_ ? ! deviceActiveInMode() : (! fxIsInsert(slot_) && ! fxActive(slot_, mode()));
    if (inactiveBus)
    {
        // The slot is silent in this FX mode (UI-267, UID-839): a caution banner across cells 1–6 with a fix.
        const auto banR = bannerRect();
        const auto banBtnR = bannerButtonRect();
        const float banRad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
        dl.fill(banR, p.surface2, banRad);
        glyph::draw(dl, glyph::Kind::Caution, 44, banR.y + (banR.h - 24.0f) * 0.5f, 24, p.warn);
        const auto tab = deviceMode_
                             ? tabBufs_[stripIndex_].view()
                             : ((sendB_ && slot_ == FxSlot::Send) ? std::string_view("SEND B FX") : fxTab(slot_));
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
    // UID-828: bracket from bound option to its knobs (legacy mode only; DeviceView removes circular knobs for 308 lpx
    // visual).
    if (! deviceMode_ && sv.bracketOption >= 0 && sv.bracketKnobs != 0 && sv.bracketOption < kKnobs &&
        optionSpecs_[static_cast<std::size_t>(sv.bracketOption)] != nullptr)
    {
        const auto& o = sv.options[static_cast<std::size_t>(sv.bracketOption)];
        const auto optR = optionRect(o.cell);
        const float bx = optR.x + 96;
        constexpr float bracketY = 328.0f;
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

void EffectPanel::paintVisual(DrawList& dl, const UiContext& ctx) const
{
    if (! visual_)
        return;
    const auto& sv = slot();
    const auto& st = host_->state();
    fxvis::VisualInputs in;
    in.effect = sv.effect;
    for (std::size_t n = 0; n < columns_.size(); ++n)
    {
        in.knobLabels[n] = columns_[n] != nullptr ? columns_[n]->label : std::string_view{};
        if (const auto* s = columns_[n])
        {
            float v = value(sv.columns[n]);
            lockedValue(*s, sv.columns[n], v);
            in.knob01[n] = s->normalised(v);
        }
    }
    for (std::size_t i = 0; i < in.options.size(); ++i)
        if (const auto* s = optionSpecs_[i])
            in.options[i] = static_cast<int>(std::lround(value(sv.options[i].key) - s->minValue));
    in.sync = sv.sync;
    const auto* dvVis = deviceMode_ ? deviceView() : nullptr;
    const auto* tel = host_->viewAs<viewmodel::FxTelemetrySnapshot>(viewmodel::kFxTelemetryView);
    in.fxTelemetry = tel;
    in.sidechainEnabled = (dvVis != nullptr && dvVis->sidechainKind != 0);
    in.sidechainKind = dvVis != nullptr ? dvVis->sidechainKind : 0;
    in.sidechainIndex = dvVis != nullptr ? dvVis->sidechainIndex : 0;
    in.sidechainRack = dvVis != nullptr ? dvVis->sidechainRack : -1;
    in.sidechainTap = dvVis != nullptr ? dvVis->sidechainTap : std::uint8_t{0};
    in.activeRack = std::clamp(dvVis != nullptr ? dvVis->rack : st.activeScene(), 0, base::kRacks - 1) + 1;
    in.selectedBand = selectedEqBand_;
    in.activeMacro = activeVisualMacro_;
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
            if (sv.visual == "duckEnvelope")
            {
                if (in.sidechainEnabled && in.sidechainKind != 0)
                {
                    const bool sameRack = (in.sidechainRack < 0 || in.sidechainRack == st.activeScene());
                    if (in.sidechainKind == 1 && sameRack && in.sidechainIndex >= 0 &&
                        in.sidechainIndex < base::kTracks && ((live->triggerMask >> in.sidechainIndex) & 1u) != 0u)
                    {
                        lastTriggerMs_ = ctx.nowMs;
                    }
                }
                else if (dvVis == nullptr || dvVis->rack == st.activeScene())
                {
                    const int source = std::clamp(in.options[1] >= 0 ? in.options[1] : 0, 0, base::kTracks - 1);
                    if (((live->triggerMask >> source) & 1u) != 0u)
                        lastTriggerMs_ = ctx.nowMs;
                }
            }
        }
        in.spectrumValid = live->spectrumValid;
        in.spectrum = live->spectrum;
    }
    paintedIn_ = in.in;
    paintedOut_ = in.out;
    paintedTelemetry_ = in.telemetry;
    paintedSpectrumValid_ = in.spectrumValid;
    paintedSpectrum_ = in.spectrum;
    paintedTelemetrySeq_ = (tel != nullptr ? tel->seq : 0u);
    paintedTelemetryActive_ = (tel != nullptr ? tel->active : 0u);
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

// The plug-in's screen (EDITOR): its image fitted into editorZone() (editorRect, which the touches are mapped from).
void EffectPanel::paintEditor(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const RectF zone = editorZone();
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    dl.fill(zone, p.surface2, rad);
    const auto* pv = pluginView();
    paintedSerial_ = pv != nullptr ? pv->serial : 0;
    if (pv == nullptr || pv->pixels == nullptr)
    {
        dl.text(zone.x + zone.w / 2, zone.y + zone.h * 0.4f, Align::Centre, TextStyleId::Body, p.text3,
                "Opening the plug-in's screen\xE2\x80\xA6");
        return;
    }
    dl.image(editorRect(pv->width, pv->height), pv->image);
}

void EffectPanel::paintKnobs(DrawList& dl, const UiContext& ctx, bool editor) const
{
    const auto& p = ctx.palette;
    const auto& sv = slot();
    const bool bypassed = (deviceMode_ || fxIsInsert(slot_)) && sv.bypass;
    const auto* mod = host_->viewAs<viewmodel::FocusedModSnapshot>(viewmodel::kFocusedModView);
    const int logicalSlot = currentLogicalSlot();
    snapshotPaintedFxMod();
    if (editor) // EDITOR: only the encoders' captions, under the screen
    {
        const float labelY = editorZone().bottom() - 20;
        for (std::size_t n = 0; n < columns_.size(); ++n)
            if (const auto* s = columns_[n])
                dl.text(knobX(static_cast<int>(n)), labelY, Align::Centre, TextStyleId::Caption, p.text2, s->label);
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
        if (mod != nullptr && mod->valid != 0 && logicalSlot >= 0 && static_cast<int>(mod->fxSlot) == logicalSlot &&
            mod->fxKnobActive(static_cast<int>(n)))
        {
            const float mPos = std::clamp(mod->fxKnobValue(static_cast<int>(n)), 0.0f, 1.0f);
            const auto& t = arcTable();
            const int mIdx = std::clamp(static_cast<int>(std::lround(mPos * kArcSteps)), 0, kArcSteps);
            const float mc = t.c[static_cast<std::size_t>(mIdx)], ms = t.s[static_cast<std::size_t>(mIdx)];
            const float cx = knobX(static_cast<int>(n)), cy = kKnobY;
            const auto modInk = theme::withOpacity(p.mod, bypassed ? 0.4f : 1.0f);
            glyph::line(dl, cx + (kBodyR + 1.0f) * mc, cy + (kBodyR + 1.0f) * ms, cx + (kArcR + 3.0f) * mc,
                        cy + (kArcR + 3.0f) * ms, 2.5f, modInk);
            dl.fill({cx + kArcR * mc - 2.5f, cy + kArcR * ms - 2.5f, 5.0f, 5.0f}, modInk, 2.5f);
        }
    }
}
} // namespace gui::screens::effects_detail
