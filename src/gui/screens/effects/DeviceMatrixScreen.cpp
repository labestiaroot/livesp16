// BUSES / DEVICE MATRIX (PR-D2 D-06 / D-18 / O1, ADR-TWL-06): Full-width 4-tab container matrix ("device.matrix")
// consuming the zero-allocation POD view "device.matrix" (DeviceMatrixView).
//   Tab 0 [TRACKS]       : 16 Tracks x 6 FX slots with vertical touch-drag scroll + Scrollbar (zero T1-8/T9-16 buttons)
//                          and Selector / Pad 1..16 row jump.
//   Tab 1 [RACKS 1-16]   : Dense 16 x 4 industrial matrix with zero scroll.
//   Tab 2 [GLOBAL BUSES] : SEND A (4) + SEND B (4) + MASTER (6) with live stereo meters + dedicated PROPHET-6 AFS card.
//   Tab 3 [OUTPUTS] (O1) : Rigid sub-bar (ASSIGN MODE, HP CUE, LAYER: RACKS/TRACKS) + 16 x 10 1-tap routing patchbay
//                          ([MST/1-2] [3-4] [5-6] [7-8] [M3] [M4] [M5] [M6] [M7] [M8]) + THRU BYP indicator.
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/FolderTabs.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/Scrollbar.h"
#include "gui/widgets/TrackTile.h"

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kTracks = base::kTracks;
constexpr int kRacks = base::kRacks;
constexpr int kTrackSlots = base::kTrackChainMax;   // 6
constexpr int kRackSlots = base::kRackChainMax;     // 4
constexpr int kSendSlots = base::kSendChainMax;     // 4
constexpr int kMasterSlots = base::kMasterChainMax; // 6

constexpr float kTabH = 44.0f;
constexpr float kTabW = 176.0f;
constexpr float kTabGap = 4.0f;
constexpr float kTabStripW = kTabW * 4.0f + kTabGap * 3.0f; // 716 lpx

// Right-slot controls inside y = 128..168 (h = 40, 4 lpx aligned).
constexpr float kRightY = L::contentTop;
constexpr float kRightH = 40.0f;
constexpr RectF kRackPrevBtn {748.0f, kRightY, 44.0f, kRightH};
constexpr RectF kRackNameBox {796.0f, kRightY, 224.0f, kRightH};
constexpr RectF kRackNextBtn {1024.0f, kRightY, 44.0f, kRightH};
constexpr RectF kChainsBadge {1084.0f, kRightY, 180.0f, kRightH};

// Tab 0 [TRACKS] geometry (strict 4 lpx grid).
constexpr float kTracksHeaderY = L::contentTop + kTabH + 8.0f; // 180
constexpr float kTracksHeaderH = 24.0f;
constexpr float kTracksVpX = 24.0f;
constexpr float kTracksVpY = kTracksHeaderY + kTracksHeaderH + 4.0f; // 208
constexpr float kTracksVpW = 1224.0f;
constexpr float kTrackLabelW = 180.0f;
constexpr float kTrackSlotX0 = 208.0f;
constexpr float kTrackSlotW = 168.0f;
constexpr float kTrackSlotPitch = 172.0f;
constexpr float kTrackRowH = 44.0f;
constexpr float kTrackRowPitch = 48.0f;
constexpr float kTrackScrollTotal = kTrackRowPitch * static_cast<float>(kTracks); // 768 lpx
constexpr float kScrollbarX = 1252.0f;

// Tab 1 [RACKS 1-16] geometry (zero scroll, strict 4 lpx grid).
constexpr float kRacksHeaderY = L::contentTop + kTabH + 4.0f; // 176
constexpr float kRacksHeaderH = 20.0f;
constexpr float kRackLabelX = 24.0f;
constexpr float kRackLabelW = 184.0f;
constexpr float kRackSlotX0 = 216.0f;
constexpr float kRackSlotW = 256.0f;
constexpr float kRackSlotPitch = 260.0f;

// Tab 2 [GLOBAL BUSES] geometry (fits in both 528 and 624 heights, strict 4 lpx grid).
constexpr RectF kSendARow {24.0f, 184.0f, 1232.0f, 104.0f};
constexpr RectF kSendBRow {24.0f, 296.0f, 1232.0f, 104.0f};
constexpr RectF kMasterRow {24.0f, 408.0f, 1232.0f, 104.0f};
constexpr RectF kAfsCard {24.0f, 520.0f, 1232.0f, 124.0f};
constexpr float kBusBadgeW = 196.0f;
constexpr float kBusSlotX0 = 228.0f;
constexpr float kSendSlotW = 248.0f;
constexpr float kSendSlotPitch = 256.0f;
constexpr float kMasterSlotW = 164.0f;
constexpr float kMasterSlotPitch = 172.0f;
constexpr RectF kAfsToggleBtn {892.0f, 556.0f, 152.0f, 52.0f};
constexpr RectF kAfsInspectBtn {1056.0f, 556.0f, 184.0f, 52.0f};

// Tab 3 [OUTPUTS] (O1) geometry (strict 4 lpx grid).
constexpr float kOutSubY = L::contentTop + kTabH + 8.0f; // 180
constexpr float kOutSubH = 44.0f;
constexpr RectF kOutAssignBtn {24.0f, kOutSubY, 224.0f, kOutSubH};
constexpr RectF kOutCueBtn {256.0f, kOutSubY, 240.0f, kOutSubH};
constexpr RectF kOutLayerRackBtn {512.0f, kOutSubY, 128.0f, kOutSubH};
constexpr RectF kOutLayerTrackBtn {644.0f, kOutSubY, 128.0f, kOutSubH};
constexpr float kOutHeaderY = kOutSubY + kOutSubH + 8.0f; // 232
constexpr float kOutHeaderH = 24.0f;
constexpr float kOutVpY = kOutHeaderY + kOutHeaderH + 4.0f; // 260
constexpr float kOutLabelX = 24.0f;
constexpr float kOutLabelW = 192.0f;
constexpr float kOutColX0 = 224.0f;
constexpr float kOutColW = 92.0f;
constexpr float kOutColPitch = 96.0f;
constexpr int kOutCols = 10;
constexpr float kOutThruX = 1184.0f;
constexpr float kOutThruW = 68.0f;
constexpr float kOutRowH = 24.0f;
constexpr float kOutRowPitch = 28.0f;
constexpr float kOutScrollTotal = kOutRowPitch * static_cast<float>(kTracks); // 448 lpx

constexpr std::array<FolderTabItem, 4> kMatrixTabs {{
    {"TRACKS"},
    {"RACKS 1-16"},
    {"GLOBAL BUSES"},
    {"OUTPUTS"},
}};

constexpr std::array<int, kOutCols> kOutValuesM6 {{0, 2, 3, 4, 7, 8, 9, 10, 11, 12}};
constexpr std::array<int, kOutCols> kOutValues8Ch {{1, 2, 3, 4, 7, 8, 9, 10, 11, 12}};
constexpr std::array<std::string_view, kOutCols> kOutLabelsM6 {
    {"MST", "3-4", "5-6", "7-8", "M3", "M4", "M5", "M6", "M7", "M8"}};
constexpr std::array<std::string_view, kOutCols> kOutLabels8Ch {
    {"1-2", "3-4", "5-6", "7-8", "M3", "M4", "M5", "M6", "M7", "M8"}};

constexpr int kCueM6[] = {0, 2, 3, 4, 7, 8, 9, 10, 11, 12};
constexpr int kCue8[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
constexpr std::array<std::string_view, 13> kOutputEnumNames {
    {"MASTER", "OUT 1-2", "OUT 3-4", "OUT 5-6", "OUT 7-8", "MONO 1", "MONO 2",
     "MONO 3", "MONO 4", "MONO 5", "MONO 6", "MONO 7", "MONO 8"}};

constexpr bool checkDeviceMatrixLayout() noexcept
{
    const RectF collapsed {16.0f, L::contentTop, 1248.0f, L::contentHCollapsed};
    const RectF normal {16.0f, L::contentTop, 1248.0f, L::contentH};
    const RectF lastTrackSlot {kTrackSlotX0 + kTrackSlotPitch * static_cast<float>(kTrackSlots - 1), kTracksVpY,
                               kTrackSlotW, kTrackRowH};
    const RectF lastRackSlot {kRackSlotX0 + kRackSlotPitch * static_cast<float>(kRackSlots - 1), 200.0f, kRackSlotW,
                              28.0f};
    const RectF lastSendSlot {kBusSlotX0 + kSendSlotPitch * static_cast<float>(kSendSlots - 1), 196.0f, kSendSlotW,
                              80.0f};
    const RectF lastMasterSlot {kBusSlotX0 + kMasterSlotPitch * static_cast<float>(kMasterSlots - 1), 420.0f,
                                kMasterSlotW, 80.0f};
    const RectF lastOutCol {kOutColX0 + kOutColPitch * static_cast<float>(kOutCols - 1), kOutVpY, kOutColW, kOutRowH};
    const RectF thruCol {kOutThruX, kOutVpY, kOutThruW, kOutRowH};
    return L::onGrid(collapsed) && L::onGrid(normal) && L::onGrid(kRackPrevBtn) && L::onGrid(kRackNameBox) &&
           L::onGrid(kRackNextBtn) && L::onGrid(kChainsBadge) && L::onGrid(lastTrackSlot) && L::onGrid(lastRackSlot) &&
           L::onGrid(kSendARow) && L::onGrid(kSendBRow) && L::onGrid(kMasterRow) && L::onGrid(kAfsCard) &&
           L::onGrid(kAfsToggleBtn) && L::onGrid(kAfsInspectBtn) && L::onGrid(lastSendSlot) &&
           L::onGrid(lastMasterSlot) && L::onGrid(kOutAssignBtn) && L::onGrid(kOutCueBtn) &&
           L::onGrid(kOutLayerRackBtn) && L::onGrid(kOutLayerTrackBtn) && L::onGrid(lastOutCol) && L::onGrid(thruCol) &&
           L::insideTemplate(BodyTemplate::Full, kAfsCard, false) &&
           L::insideTemplate(BodyTemplate::Full, kChainsBadge, false) &&
           (lastTrackSlot.x + lastTrackSlot.w) <= kTracksVpX + kTracksVpW &&
           (lastRackSlot.x + lastRackSlot.w) <= (collapsed.x + collapsed.w) - 8.0f &&
           (lastMasterSlot.x + lastMasterSlot.w) <= (kMasterRow.x + kMasterRow.w) - 4.0f &&
           (thruCol.x + thruCol.w) <= (collapsed.x + collapsed.w) - 8.0f;
}
static_assert(checkDeviceMatrixLayout(), "PR-D2 D-06 BUSES DeviceMatrix layout must lie on 4 lpx grid");

float rigidRadius(const UiContext& ctx) noexcept
{
    return std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
}

RectF slotBypassRect(const RectF& cell, float badgeW) noexcept
{
    const float h = std::max(16.0f, cell.h - 12.0f);
    const float y = cell.y + (cell.h - h) * 0.5f;
    return {cell.right() - badgeW - 4.0f, y, badgeW, h};
}

class DeviceMatrixBody final : public Widget
{
public:
    explicit DeviceMatrixBody(const BodyArgs& a) noexcept
        : host_(a.host), baseBounds_(a.bounds.w > 0 ? a.bounds : RectF {16.0f, L::contentTop, 1248.0f, L::contentHCollapsed})
    {
    }

    RectF bounds() const noexcept override { return activeContainer(); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        const auto* mv = matrixView();
        const RectF outer = activeContainer();
        const FolderTabsModel tabs = tabsModel(outer);
        FolderTabs::draw(dl, ctx, tabs);
        drawRightSlot(dl, ctx, mv);

        const RectF body = FolderTabs::bodyRect(tabs);
        switch (activeTab())
        {
        case 0:
            drawTracksTab(dl, ctx, body, mv);
            break;
        case 1:
            drawRacksTab(dl, ctx, body, mv);
            break;
        case 2:
            drawGlobalBusesTab(dl, ctx, body, mv);
            break;
        case 3:
            drawOutputsTab(dl, ctx, body, mv);
            break;
        default:
            break;
        }
    }

    bool dirty(double) const override
    {
        if (host_ == nullptr)
            return false;
        const auto* mv = matrixView();
        const std::uint32_t ch = mv != nullptr ? mv->changes : 0;
        if (ch != paintedChanges_)
            return true;
        if (activeTab() == 2)
        {
            const auto& f = host_->feeds();
            if (f.send().db[0] > -120.0f || f.send().db[1] > -120.0f || f.sendB().db[0] > -120.0f ||
                f.sendB().db[1] > -120.0f || f.master().db[0] > -120.0f || f.master().db[1] > -120.0f)
                return true;
        }
        return false;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;

        // Hardware Pad 1..16 jumps directly to track/rack row on Tabs 0, 1, 3.
        if (e.kind == Kind::Press && e.control >= hal::Control::Pad1 && e.control <= hal::Control::Pad16)
        {
            const int idx0 = static_cast<int>(e.control) - static_cast<int>(hal::Control::Pad1);
            const int tab = activeTab();
            if (tab == 0)
            {
                host_->selectTrack(idx0 + 1);
                ensureTrackRowVisible(idx0);
                return true;
            }
            if (tab == 1)
            {
                selectRack(idx0);
                return true;
            }
            if (tab == 3)
            {
                if (outputLayer_ == 0)
                    selectRack(idx0);
                else
                    host_->selectTrack(idx0 + 1);
                ensureOutputRowVisible(idx0);
                return true;
            }
            return false;
        }

        // Physical Selector steps row focus (and scrolls smoothly into view).
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int tab = activeTab();
            if (tab == 0)
            {
                const int next = std::clamp(host_->state().selectedTrack + e.value, 1, kTracks);
                host_->selectTrack(next);
                ensureTrackRowVisible(next - 1);
                return true;
            }
            if (tab == 1)
            {
                const int cur = effectiveRack(matrixView());
                selectRack(std::clamp(cur + e.value, 0, kRacks - 1));
                return true;
            }
            if (tab == 3)
            {
                if (outputLayer_ == 0)
                {
                    const int next = std::clamp(effectiveRack(matrixView()) + e.value, 0, kRacks - 1);
                    selectRack(next);
                    ensureOutputRowVisible(next);
                }
                else
                {
                    const int next = std::clamp(host_->state().selectedTrack + e.value, 1, kTracks);
                    host_->selectTrack(next);
                    ensureOutputRowVisible(next - 1);
                }
                return true;
            }
            return false;
        }

        if (touch::isTouch(e))
            return handleTouch(e);
        return false;
    }

private:
    const DeviceMatrixView* matrixView() const noexcept
    {
        return host_ != nullptr ? host_->viewAs<DeviceMatrixView>("device.matrix") : nullptr;
    }

    int activeTab() const noexcept
    {
        return host_ != nullptr ? std::clamp(host_->state().deviceMatrixTab, 0, 3) : 0;
    }

    int effectiveRack(const DeviceMatrixView* mv) const noexcept
    {
        if (mv != nullptr)
            return std::clamp(mv->selectedRack, 0, kRacks - 1);
        if (host_ != nullptr)
        {
            if (host_->state().deviceMatrixRack >= 0 && host_->state().deviceMatrixRack < kRacks)
                return host_->state().deviceMatrixRack;
            return host_->state().activeScene();
        }
        return 0;
    }

    RectF activeContainer() const noexcept
    {
        if (host_ != nullptr && host_->state().effectiveStepHeldMask() != 0)
            return {16.0f, L::contentTop, 1248.0f, L::contentH};
        return {16.0f, L::contentTop, 1248.0f, baseBounds_.h >= L::contentHCollapsed ? L::contentHCollapsed : L::contentH};
    }

    FolderTabsModel tabsModel(const RectF& outer) const noexcept
    {
        return FolderTabsModel {
            .container = outer,
            .tabHeight = kTabH,
            .tabWidth = kTabW,
            .tabStripW = kTabStripW,
            .tabGap = kTabGap,
            .tabs = kMatrixTabs,
            .active = activeTab(),
            .pressed = pressedTab_,
        };
    }

    RectF tracksViewport(const RectF& body) const noexcept
    {
        const float h = std::max(kTrackRowH, body.bottom() - kTracksVpY - 8.0f);
        return {kTracksVpX, kTracksVpY, kTracksVpW, h};
    }

    float maxTracksScroll(const RectF& vp) const noexcept
    {
        return std::max(0.0f, kTrackScrollTotal - vp.h);
    }

    float clampedTracksScroll(const RectF& vp) const noexcept
    {
        const int raw = host_ != nullptr ? host_->state().deviceMatrixScroll : 0;
        return std::clamp(static_cast<float>(raw), 0.0f, maxTracksScroll(vp));
    }

    void setTracksScroll(float v, const RectF& vp) noexcept
    {
        if (host_ != nullptr)
            host_->state().deviceMatrixScroll = static_cast<int>(std::lround(std::clamp(v, 0.0f, maxTracksScroll(vp))));
    }

    void ensureTrackRowVisible(int row0) noexcept
    {
        const RectF body = FolderTabs::bodyRect(tabsModel(activeContainer()));
        const RectF vp = tracksViewport(body);
        const float scroll = clampedTracksScroll(vp);
        const float rowTop = static_cast<float>(row0) * kTrackRowPitch;
        const float rowBot = rowTop + kTrackRowH;
        if (rowTop < scroll)
            setTracksScroll(rowTop, vp);
        else if (rowBot > scroll + vp.h)
            setTracksScroll(rowBot - vp.h, vp);
    }

    RectF outputsViewport(const RectF& body) const noexcept
    {
        const float h = std::max(kOutRowH, body.bottom() - kOutVpY - 8.0f);
        return {kOutLabelX, kOutVpY, 1232.0f, h};
    }

    float maxOutputsScroll(const RectF& vp) const noexcept
    {
        return std::max(0.0f, kOutScrollTotal - vp.h);
    }

    void ensureOutputRowVisible(int row0) noexcept
    {
        const RectF body = FolderTabs::bodyRect(tabsModel(activeContainer()));
        const RectF vp = outputsViewport(body);
        const float maxSc = maxOutputsScroll(vp);
        outputScroll_ = std::clamp(outputScroll_, 0.0f, maxSc);
        const float rowTop = static_cast<float>(row0) * kOutRowPitch;
        const float rowBot = rowTop + kOutRowH;
        if (rowTop < outputScroll_)
            outputScroll_ = std::clamp(rowTop, 0.0f, maxSc);
        else if (rowBot > outputScroll_ + vp.h)
            outputScroll_ = std::clamp(rowBot - vp.h, 0.0f, maxSc);
    }

    void selectRack(int rack0)
    {
        const int clamped = std::clamp(rack0, 0, kRacks - 1);
        host_->state().deviceMatrixRack = clamped;
        host_->command({"device.matrix.setRack", clamped, 0, 0});
    }

    void drawSlotCell(DrawList& dl, const UiContext& ctx, const RectF& cell, const DeviceMatrixSlot& slot,
                      bool targeted, float badgeW, bool compact) const
    {
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);
        if (! slot.available)
        {
            dl.fill(cell, p.surface1, rad);
            dl.stroke(cell, p.border, 1.0f, rad);
            dl.text(cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    p.text3, "\xE2\x80\x94");
            return;
        }
        if (! slot.occupied)
        {
            dl.fill(cell, p.surface1, rad);
            dl.stroke(cell, targeted ? p.accent : p.border, targeted ? ctx.style.focusOutlineWidth : 1.0f, rad);
            dl.text(cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    targeted ? p.text1 : p.text3, "+");
            return;
        }

        dl.fill(cell, p.surface2, rad);
        dl.stroke(cell, targeted ? p.accent : p.borderStrong, targeted ? ctx.style.focusOutlineWidth : 1.0f, rad);

        const RectF byp = slotBypassRect(cell, badgeW);
        const std::string_view raw = slot.name.view().empty() ? slot.effect.view() : slot.name.view();
        const float nameX = cell.x + 8.0f;
        const float maxW = std::max(24.0f, (byp.x - 4.0f) - nameX);
        char buf[32];
        const TextStyleId styleId = compact ? TextStyleId::Caption : TextStyleId::Label;
        const auto shown = TrackTile::middleTruncate(raw, maxW, styleId, ctx.measure, buf, sizeof buf);
        dl.text(nameX, cell.y + cell.h * 0.5f + 1.0f, Align::Left, styleId, slot.bypass ? p.text3 : p.text1, shown);

        dl.fill(byp, slot.bypass ? p.surface1 : p.surface3, rad);
        dl.stroke(byp, slot.bypass ? p.warn : p.accent, 1.0f, rad);
        dl.text(byp.x + byp.w * 0.5f, byp.y + byp.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                slot.bypass ? p.warn : p.accent, slot.bypass ? "BYP" : "ON");
    }

    void drawRightSlot(DrawList& dl, const UiContext& ctx, const DeviceMatrixView* mv) const
    {
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);
        const int tab = activeTab();
        const bool showRackNav = (tab == 0) || (tab == 3 && outputLayer_ == 1);
        if (showRackNav)
        {
            const int r0 = effectiveRack(mv);
            ButtonModel prev;
            prev.label = "<";
            prev.disabled = r0 <= 0;
            Button::draw(dl, ctx, kRackPrevBtn, prev);

            const auto& rk = host_->state().racks[static_cast<std::size_t>(r0)];
            const int colIdx = rk.colour >= 0 ? (rk.colour & (kRacks - 1)) + 1 : (r0 + 1);
            dl.fill(kRackNameBox, p.surface2, rad);
            dl.stroke(kRackNameBox, p.borderStrong, 1.0f, rad);
            dl.fill({kRackNameBox.x, kRackNameBox.y, 4.0f, kRackNameBox.h}, theme::trackColour(colIdx));
            const auto rname = rk.name.view();
            if (! rname.empty())
                rackTitle_.format("R%02d %.*s", r0 + 1, static_cast<int>(rname.size()), rname.data());
            else
                rackTitle_.format("RACK %02d", r0 + 1);
            char truncBuf[32];
            const auto shown = TrackTile::middleTruncate(rackTitle_.view(), kRackNameBox.w - 16.0f, TextStyleId::Label,
                                                         ctx.measure, truncBuf, sizeof truncBuf);
            dl.text(kRackNameBox.x + 12.0f, kRackNameBox.y + kRackNameBox.h * 0.5f + 1.0f, Align::Left,
                    TextStyleId::Label, p.text1, shown);

            ButtonModel next;
            next.label = ">";
            next.disabled = r0 >= kRacks - 1;
            Button::draw(dl, ctx, kRackNextBtn, next);
        }

        const int activeChains = mv != nullptr ? mv->activeChains : 0;
        const int maxChains = mv != nullptr ? mv->maxChains : base::kMaxActiveTrackChains;
        chainsText_.format("CHAINS %d/%d", activeChains, maxChains);
        const bool highBudget = maxChains > 0 && activeChains >= maxChains - 4;
        dl.fill(kChainsBadge, p.surface2, rad);
        dl.stroke(kChainsBadge, highBudget ? p.warn : p.borderStrong, 1.0f, rad);
        dl.text(kChainsBadge.x + kChainsBadge.w * 0.5f, kChainsBadge.y + kChainsBadge.h * 0.5f + 1.0f, Align::Centre,
                TextStyleId::Caption, highBudget ? p.warn : p.text2, chainsText_.view());
    }

    void drawTracksTab(DrawList& dl, const UiContext& ctx, const RectF& body, const DeviceMatrixView* mv) const
    {
        paintedChanges_ = mv != nullptr ? mv->changes : 0;
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);

        // Column headers (zero dev/debug banners).
        dl.text(kTracksVpX + 8.0f, kTracksHeaderY + 12.0f, Align::Left, TextStyleId::Caption, p.text2, "TRACK");
        for (int u = 0; u < kTrackSlots; ++u)
        {
            char hdr[8];
            std::snprintf(hdr, sizeof hdr, "FX %d", u + 1);
            const float x = kTrackSlotX0 + kTrackSlotPitch * static_cast<float>(u);
            dl.text(x + kTrackSlotW * 0.5f, kTracksHeaderY + 12.0f, Align::Centre, TextStyleId::Caption, p.text2, hdr);
        }

        const RectF vp = tracksViewport(body);
        const float scroll = clampedTracksScroll(vp);
        const int selTrack = host_->state().selectedTrack;

        for (int t0 = 0; t0 < kTracks; ++t0)
        {
            const float ry = vp.y + static_cast<float>(t0) * kTrackRowPitch - scroll;
            if (ry < vp.y - 0.5f || ry + kTrackRowH > vp.bottom() + 0.5f)
                continue;

            const int t1 = t0 + 1;
            const bool selected = t1 == selTrack;
            const auto& ts = host_->state().tracks[static_cast<std::size_t>(t0)];
            const std::uint32_t tCol = theme::trackColour(padColour(*host_, t1));
            const RectF lblR {kTracksVpX, ry, kTrackLabelW, kTrackRowH};

            dl.fill(lblR, p.surface2, rad);
            dl.fill({lblR.x, lblR.y, 4.0f, lblR.h}, ts.hasContent ? tCol : theme::trackColour(padColour(*host_, t1), true));
            dl.stroke(lblR, selected ? p.accent : p.border, selected ? ctx.style.focusOutlineWidth : 1.0f, rad);

            char tNum[8];
            std::snprintf(tNum, sizeof tNum, "T%02d", t1);
            dl.text(lblR.x + 12.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Label,
                    selected ? p.accent : p.text1, tNum);

            if (! ts.name.empty())
            {
                char nBuf[28];
                const auto nm = TrackTile::middleTruncate(ts.name, lblR.w - 56.0f, TextStyleId::Caption, ctx.measure,
                                                          nBuf, sizeof nBuf);
                dl.text(lblR.x + 48.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption,
                        ts.hasContent ? p.text2 : p.text3, nm);
            }

            for (int u = 0; u < kTrackSlots; ++u)
            {
                const RectF cell {kTrackSlotX0 + kTrackSlotPitch * static_cast<float>(u), ry, kTrackSlotW, kTrackRowH};
                const DeviceMatrixSlot empty {};
                const DeviceMatrixSlot& s = mv != nullptr ? mv->tracks[static_cast<std::size_t>(t0)][static_cast<std::size_t>(u)] : empty;
                const bool targeted = mv != nullptr && mv->targetScope == DeviceScope::Track && mv->targetBus == t0 &&
                                      mv->targetUnit == u;
                drawSlotCell(dl, ctx, cell, s, targeted, 36.0f, false);
            }
        }

        if (kTrackScrollTotal > vp.h)
        {
            Scrollbar::draw(dl, ctx, {kScrollbarX, vp.y, 4.0f, vp.h},
                            ScrollbarModel {.total = kTrackScrollTotal, .visible = vp.h, .first = scroll, .hover = dragging_});
        }
    }

    void racksRowMetrics(const RectF& body, float& y0, float& rowH, float& pitch) const noexcept
    {
        if (body.h >= 540.0f)
        {
            y0 = kRacksHeaderY + kRacksHeaderH + 4.0f; // 200
            rowH = 28.0f;
            pitch = 32.0f; // 16 * 32 = 512 -> ends 712 <= 752
        }
        else
        {
            y0 = kRacksHeaderY + kRacksHeaderH + 4.0f; // 200
            rowH = 24.0f;
            pitch = 28.0f; // 16 * 28 = 448 -> ends 648 <= 656
        }
    }

    void drawRacksTab(DrawList& dl, const UiContext& ctx, const RectF& body, const DeviceMatrixView* mv) const
    {
        paintedChanges_ = mv != nullptr ? mv->changes : 0;
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);

        dl.text(kRackLabelX + 8.0f, kRacksHeaderY + 10.0f, Align::Left, TextStyleId::Caption, p.text2, "RACK");
        for (int u = 0; u < kRackSlots; ++u)
        {
            char hdr[8];
            std::snprintf(hdr, sizeof hdr, "FX %d", u + 1);
            const float x = kRackSlotX0 + kRackSlotPitch * static_cast<float>(u);
            dl.text(x + kRackSlotW * 0.5f, kRacksHeaderY + 10.0f, Align::Centre, TextStyleId::Caption, p.text2, hdr);
        }

        float y0 = 0.0f, rowH = 0.0f, pitch = 0.0f;
        racksRowMetrics(body, y0, rowH, pitch);
        const int selRack = effectiveRack(mv);

        for (int r0 = 0; r0 < kRacks; ++r0)
        {
            const float ry = y0 + static_cast<float>(r0) * pitch;
            const bool selected = r0 == selRack;
            const auto& rk = host_->state().racks[static_cast<std::size_t>(r0)];
            const int colIdx = rk.colour >= 0 ? (rk.colour & (kRacks - 1)) + 1 : (r0 + 1);
            const RectF lblR {kRackLabelX, ry, kRackLabelW, rowH};

            dl.fill(lblR, p.surface2, rad);
            dl.fill({lblR.x, lblR.y, 4.0f, lblR.h}, theme::trackColour(colIdx));
            dl.stroke(lblR, selected ? p.accent : p.border, selected ? ctx.style.focusOutlineWidth : 1.0f, rad);

            char rNum[8];
            std::snprintf(rNum, sizeof rNum, "R%02d", r0 + 1);
            dl.text(lblR.x + 12.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption,
                    selected ? p.accent : p.text1, rNum);
            const auto rname = rk.name.view();
            if (! rname.empty())
            {
                char nBuf[24];
                const auto shown = TrackTile::middleTruncate(rname, lblR.w - 52.0f, TextStyleId::Caption, ctx.measure,
                                                             nBuf, sizeof nBuf);
                dl.text(lblR.x + 48.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption, p.text2,
                        shown);
            }

            for (int u = 0; u < kRackSlots; ++u)
            {
                const RectF cell {kRackSlotX0 + kRackSlotPitch * static_cast<float>(u), ry, kRackSlotW, rowH};
                const DeviceMatrixSlot empty {};
                const DeviceMatrixSlot& s = mv != nullptr ? mv->racks[static_cast<std::size_t>(r0)][static_cast<std::size_t>(u)] : empty;
                const bool targeted = mv != nullptr && mv->targetScope == DeviceScope::Scene && mv->targetRack == r0 &&
                                      mv->targetUnit == u;
                drawSlotCell(dl, ctx, cell, s, targeted, 36.0f, true);
            }
        }
    }

    void drawBusMeterBlock(DrawList& dl, const UiContext& ctx, const RectF& row, std::string_view title,
                           const EngineFeeds::Level& lvl, float peakHoldDb) const
    {
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);
        const RectF badge {row.x + 8.0f, row.y + 8.0f, kBusBadgeW - 16.0f, row.h - 16.0f};
        dl.fill(badge, p.surface2, rad);
        dl.stroke(badge, p.borderStrong, 1.0f, rad);

        dl.text(badge.x + 12.0f, badge.y + 24.0f, Align::Left, TextStyleId::BodyStrong, p.text1, title);

        char dbBuf[12];
        const float hold = std::max(peakHoldDb, std::max(lvl.peakDb[0], lvl.peakDb[1]));
        formatPeakDb(hold, dbBuf, sizeof dbBuf);
        const std::uint32_t dbInk = hold >= -0.05f ? p.meterHigh : (hold >= -6.0f ? p.warn : p.text2);
        dl.text(badge.x + 12.0f, badge.y + 48.0f, Align::Left, TextStyleId::Caption, dbInk, dbBuf);

        // Compact live stereo horizontal VU bars inside the bus badge.
        const float barX = badge.x + 12.0f;
        const float barW = badge.w - 24.0f;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float by = badge.y + 62.0f + static_cast<float>(ch) * 8.0f;
            dl.fill({barX, by, barW, 4.0f}, p.surface3);
            const float norm = std::clamp((lvl.db[ch] + 50.0f) / 56.0f, 0.0f, 1.0f);
            if (norm > 0.01f)
            {
                const std::uint32_t col = lvl.db[ch] >= -1.0f ? p.meterHigh : (lvl.db[ch] >= -9.0f ? p.meterMid : p.meterLow);
                dl.fill({barX, by, barW * norm, 4.0f}, col);
            }
        }
    }

    void drawGlobalBusesTab(DrawList& dl, const UiContext& ctx, const RectF&, const DeviceMatrixView* mv) const
    {
        paintedChanges_ = mv != nullptr ? mv->changes : 0;
        const auto& p = ctx.palette;
        const auto& f = host_->feeds();
        const float rad = rigidRadius(ctx);

        const auto drawBusRow = [&](const RectF& row, std::string_view title, DeviceScope scope,
                                    const EngineFeeds::Level& lvl, float holdDb,
                                    std::span<const DeviceMatrixSlot> slots, float slotW, float slotPitch)
        {
            dl.fill(row, p.surface1, rad);
            dl.stroke(row, p.borderStrong, 1.0f, rad);
            drawBusMeterBlock(dl, ctx, row, title, lvl, holdDb);
            for (int u = 0; u < static_cast<int>(slots.size()); ++u)
            {
                const RectF cell {kBusSlotX0 + slotPitch * static_cast<float>(u), row.y + 12.0f, slotW, row.h - 24.0f};
                const bool targeted = mv != nullptr && mv->targetScope == scope && mv->targetUnit == u;
                drawSlotCell(dl, ctx, cell, slots[static_cast<std::size_t>(u)], targeted, 40.0f, false);
            }
        };

        const std::array<DeviceMatrixSlot, kSendSlots> emptySend {};
        const std::array<DeviceMatrixSlot, kMasterSlots> emptyMaster {};
        drawBusRow(kSendARow, "SEND A", DeviceScope::SendA, f.send(), f.sendPeakHoldDb(),
                   mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->sendA) : std::span<const DeviceMatrixSlot>(emptySend),
                   kSendSlotW, kSendSlotPitch);
        drawBusRow(kSendBRow, "SEND B", DeviceScope::SendB, f.sendB(), f.sendBPeakHoldDb(),
                   mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->sendB) : std::span<const DeviceMatrixSlot>(emptySend),
                   kSendSlotW, kSendSlotPitch);
        drawBusRow(kMasterRow, "MASTER", DeviceScope::Master, f.master(), f.masterPeakHoldDb(),
                   mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->master) : std::span<const DeviceMatrixSlot>(emptyMaster),
                   kMasterSlotW, kMasterSlotPitch);

        // Dedicated PROPHET-6 AFS Hardware Card.
        const bool afsActive = mv != nullptr ? mv->afs.active : (afsValue(host_, "afs.active") >= 0.5f);
        dl.fill(kAfsCard, p.surface2, rad);
        dl.stroke(kAfsCard, afsActive ? p.accent : p.borderStrong, afsActive ? ctx.style.focusOutlineWidth : 1.0f, rad);
        dl.fill({kAfsCard.x, kAfsCard.y, 4.0f, kAfsCard.h}, afsActive ? p.accent : p.borderStrong);

        dl.text(kAfsCard.x + 20.0f, kAfsCard.y + 28.0f, Align::Left, TextStyleId::Title, p.text1, "PROPHET-6 AFS");

        // Owner & pre/post routing summary.
        char ownerBuf[32];
        std::string_view ownerStr = "NONE";
        if (afsActive)
        {
            if (mv != nullptr)
            {
                const int trk1 = mv->afs.track >= 0 ? mv->afs.track + 1 : 0;
                ownerStr = formatAfsTarget(mv->afs.targetKind, mv->afs.rack, trk1, ownerBuf, sizeof ownerBuf);
            }
            else
            {
                ownerStr = formatAfsOwner(host_, ownerBuf, sizeof ownerBuf);
            }
        }
        const bool postFx = mv != nullptr ? mv->afs.postFx : (afsValue(host_, "afs.insertOrder") >= 0.5f);
        if (afsActive)
            afsOwnerLine_.format("OWNER: %.*s  \xC2\xB7  %s", static_cast<int>(ownerStr.size()), ownerStr.data(),
                                 postFx ? "POST FX" : "PRE FX");
        else
            afsOwnerLine_.set("OWNER: NONE  \xC2\xB7  BYPASSED");
        dl.text(kAfsCard.x + 20.0f, kAfsCard.y + 64.0f, Align::Left, TextStyleId::BodyStrong,
                afsActive ? p.accent : p.text2, afsOwnerLine_.view());

        // Analog filter parameter summary (DRIVE, HP CUTOFF; LP/RES hardware pots).
        char driveBuf[20] {}, hpBuf[20] {};
        if (const auto* drvSpec = afsParam("afs.drive"))
            drvSpec->column.formatValue(afsValue(host_, "afs.drive"), driveBuf, static_cast<int>(sizeof driveBuf));
        if (const auto* hpSpec = afsParam("afs.hpCutoff"))
            hpSpec->column.formatValue(afsValue(host_, "afs.hpCutoff"), hpBuf, static_cast<int>(sizeof hpBuf));
        afsSummaryLine_.format("DRIVE %s  \xC2\xB7  HP CUTOFF %s  \xC2\xB7  LP / RES HARDWARE POTS",
                               driveBuf[0] != 0 ? driveBuf : "0", hpBuf[0] != 0 ? hpBuf : "OFF");
        dl.text(kAfsCard.x + 20.0f, kAfsCard.y + 96.0f, Align::Left, TextStyleId::Caption, p.text2,
                afsSummaryLine_.view());

        ButtonModel toggleBtn;
        toggleBtn.label = afsActive ? "AFS ACTIVE" : "AFS BYPASS";
        toggleBtn.style = afsActive ? ButtonStyle::Primary : ButtonStyle::Plain;
        Button::draw(dl, ctx, kAfsToggleBtn, toggleBtn);

        ButtonModel inspectBtn;
        inspectBtn.label = "INSPECT AFS";
        Button::draw(dl, ctx, kAfsInspectBtn, inspectBtn);
    }

    int assignMode(const DeviceMatrixView* mv) const noexcept
    {
        if (mv != nullptr)
            return mv->assignMode & 1;
        if (host_ != nullptr && host_->values().spec("routing.assign") != nullptr)
            return static_cast<int>(std::lround(host_->values().get("routing.assign", host_->state().trackScope()))) & 1;
        return 0;
    }

    int headphoneCue(const DeviceMatrixView* mv) const noexcept
    {
        if (mv != nullptr)
            return std::clamp<int>(mv->headphoneSource, 0, static_cast<int>(kOutputEnumNames.size()) - 1);
        if (host_ != nullptr && host_->values().spec("routing.headphone") != nullptr)
            return std::clamp(static_cast<int>(std::lround(host_->values().get("routing.headphone", host_->state().trackScope()))),
                              0, static_cast<int>(kOutputEnumNames.size()) - 1);
        return 0;
    }

    void drawOutputsTab(DrawList& dl, const UiContext& ctx, const RectF& body, const DeviceMatrixView* mv) const
    {
        paintedChanges_ = mv != nullptr ? mv->changes : 0;
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);
        const int mode = assignMode(mv);
        const int cue = headphoneCue(mv);

        // Top sub-bar: ASSIGN MODE, HP CUE, LAYER [RACKS | TRACKS].
        assignBtnText_.format("ASSIGN: %s", mode == 0 ? "M+6CH" : "8CH");
        ButtonModel assignBtn;
        assignBtn.label = assignBtnText_.view();
        Button::draw(dl, ctx, kOutAssignBtn, assignBtn);

        const auto cueName = kOutputEnumNames[static_cast<std::size_t>(cue)];
        cueBtnText_.format("HP CUE: %.*s", static_cast<int>(cueName.size()), cueName.data());
        ButtonModel cueBtn;
        cueBtn.label = cueBtnText_.view();
        Button::draw(dl, ctx, kOutCueBtn, cueBtn);

        ButtonModel rackLayerBtn;
        rackLayerBtn.label = "RACKS";
        rackLayerBtn.style = outputLayer_ == 0 ? ButtonStyle::Primary : ButtonStyle::Plain;
        Button::draw(dl, ctx, kOutLayerRackBtn, rackLayerBtn);

        ButtonModel trackLayerBtn;
        trackLayerBtn.label = "TRACKS";
        trackLayerBtn.style = outputLayer_ == 1 ? ButtonStyle::Primary : ButtonStyle::Plain;
        Button::draw(dl, ctx, kOutLayerTrackBtn, trackLayerBtn);

        // Matrix header.
        const auto& labels = mode == 0 ? kOutLabelsM6 : kOutLabels8Ch;
        const auto& values = mode == 0 ? kOutValuesM6 : kOutValues8Ch;
        dl.text(kOutLabelX + 8.0f, kOutHeaderY + 12.0f, Align::Left, TextStyleId::Caption, p.text2,
                outputLayer_ == 0 ? "RACK" : "TRACK");
        for (int c = 0; c < kOutCols; ++c)
        {
            const float cx = kOutColX0 + kOutColPitch * static_cast<float>(c) + kOutColW * 0.5f;
            dl.text(cx, kOutHeaderY + 12.0f, Align::Centre, TextStyleId::Caption, p.text2, labels[static_cast<std::size_t>(c)]);
        }
        dl.text(kOutThruX + kOutThruW * 0.5f, kOutHeaderY + 12.0f, Align::Centre, TextStyleId::Caption, p.text2, "THRU");

        const RectF vp = outputsViewport(body);
        const float maxSc = maxOutputsScroll(vp);
        const float scroll = std::clamp(outputScroll_, 0.0f, maxSc);
        const int selRow = outputLayer_ == 0 ? effectiveRack(mv) : (host_->state().selectedTrack - 1);

        for (int row = 0; row < kTracks; ++row)
        {
            const float ry = vp.y + static_cast<float>(row) * kOutRowPitch - scroll;
            if (ry < vp.y - 0.5f || ry + kOutRowH > vp.bottom() + 0.5f)
                continue;

            const DeviceMatrixOutputRow emptyRow {};
            const DeviceMatrixOutputRow& rData =
                mv != nullptr ? (outputLayer_ == 0 ? mv->rackOutputs[static_cast<std::size_t>(row)]
                                                   : mv->trackOutputs[static_cast<std::size_t>(row)])
                              : emptyRow;
            const bool selected = row == selRow;
            const RectF lblR {kOutLabelX, ry, kOutLabelW, kOutRowH};
            const std::uint32_t col =
                outputLayer_ == 0
                    ? theme::trackColour(host_->state().racks[static_cast<std::size_t>(row)].colour >= 0
                                             ? (host_->state().racks[static_cast<std::size_t>(row)].colour & (kRacks - 1)) + 1
                                             : (row + 1))
                    : theme::trackColour(padColour(*host_, row + 1));

            dl.fill(lblR, p.surface2, rad);
            dl.fill({lblR.x, lblR.y, 4.0f, lblR.h}, col);
            dl.stroke(lblR, selected ? p.accent : p.border, selected ? ctx.style.focusOutlineWidth : 1.0f, rad);

            char idxBuf[8];
            std::snprintf(idxBuf, sizeof idxBuf, "%c%02d", outputLayer_ == 0 ? 'R' : 'T', row + 1);
            dl.text(lblR.x + 12.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption,
                    selected ? p.accent : p.text1, idxBuf);
            const auto rname = rData.name.view();
            if (! rname.empty())
            {
                char nBuf[24];
                const auto shown = TrackTile::middleTruncate(rname, lblR.w - 50.0f, TextStyleId::Caption, ctx.measure,
                                                             nBuf, sizeof nBuf);
                dl.text(lblR.x + 46.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption, p.text2,
                        shown);
            }

            for (int c = 0; c < kOutCols; ++c)
            {
                const RectF cell {kOutColX0 + kOutColPitch * static_cast<float>(c), ry, kOutColW, kOutRowH};
                const bool active = rData.output == static_cast<std::uint8_t>(values[static_cast<std::size_t>(c)]);
                dl.fill(cell, active ? p.accent : p.surface2, rad);
                dl.stroke(cell, active ? p.accent : p.border, 1.0f, rad);
                dl.text(cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                        active ? p.onAccent : p.text3, labels[static_cast<std::size_t>(c)]);
            }

            const RectF thruCell {kOutThruX, ry, kOutThruW, kOutRowH};
            if (outputLayer_ == 1 && rData.isThru)
            {
                dl.fill(thruCell, rData.thruBypass ? p.warn : p.surface3, rad);
                dl.stroke(thruCell, rData.thruBypass ? p.warn : p.borderStrong, 1.0f, rad);
                dl.text(thruCell.x + thruCell.w * 0.5f, thruCell.y + thruCell.h * 0.5f + 1.0f, Align::Centre,
                        TextStyleId::Caption, rData.thruBypass ? p.onAccent : p.text1,
                        rData.thruBypass ? "BYP" : "THRU");
            }
            else
            {
                dl.fill(thruCell, p.surface1, rad);
                dl.stroke(thruCell, p.border, 1.0f, rad);
                dl.text(thruCell.x + thruCell.w * 0.5f, thruCell.y + thruCell.h * 0.5f + 1.0f, Align::Centre,
                        TextStyleId::Caption, p.text3, "\xE2\x80\x94");
            }
        }

        if (maxSc > 0.5f)
        {
            Scrollbar::draw(dl, ctx, {kScrollbarX, vp.y, 4.0f, vp.h},
                            ScrollbarModel {.total = kOutScrollTotal, .visible = vp.h, .first = scroll, .hover = dragging_});
        }
    }

    void openAssignModePopup(const DeviceMatrixView* mv)
    {
        ListRequest req;
        req.title = "ASSIGN MODE";
        req.items.push_back({"MASTER + 6CH", {}, {}, 0});
        req.items.push_back({"8CH", {}, {}, 1});
        req.current = assignMode(mv);
        req.onChoose = [this](int, const ListItem& it)
        {
            if (host_ != nullptr && host_->values().spec("routing.assign") != nullptr)
                host_->values().set("routing.assign", host_->state().trackScope(), static_cast<float>(it.value));
        };
        host_->showList(std::move(req));
    }

    void openCuePopup(const DeviceMatrixView* mv)
    {
        const int mode = assignMode(mv);
        const auto list = mode == 0 ? std::span<const int>(kCueM6) : std::span<const int>(kCue8);
        const int curCue = headphoneCue(mv);
        ListRequest req;
        req.title = "HP CUE";
        req.current = 0;
        for (int i = 0; i < static_cast<int>(list.size()); ++i)
        {
            const int v = list[static_cast<std::size_t>(i)];
            req.items.push_back({kOutputEnumNames[static_cast<std::size_t>(v)], {}, {}, v});
            if (v == curCue)
                req.current = i;
        }
        req.onChoose = [this](int, const ListItem& it)
        {
            if (host_ != nullptr && host_->values().spec("routing.headphone") != nullptr)
                host_->values().set("routing.headphone", host_->state().trackScope(), static_cast<float>(it.value));
        };
        host_->showList(std::move(req));
    }

    bool handleTouch(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (! std::isfinite(x) || ! std::isfinite(y))
            return false;
        const RectF outer = activeContainer();
        const FolderTabsModel tabs = tabsModel(outer);
        const RectF body = FolderTabs::bodyRect(tabs);
        const int tab = activeTab();
        const auto* mv = matrixView();

        if (e.value == touch::kDown)
        {
            // 1. FolderTabs hit-test.
            const int hitTab = FolderTabs::hitTest(tabs, x, y);
            if (hitTab >= 0)
            {
                pressedTab_ = hitTab;
                host_->state().deviceMatrixTab = hitTab;
                dragging_ = false;
                touchDownInScrollVp_ = false;
                return true;
            }

            // 2. Right-slot Rack navigator (Tabs 0 and 3-Tracks).
            if (tab == 0 || (tab == 3 && outputLayer_ == 1))
            {
                const int r0 = effectiveRack(mv);
                if (contains(hitArea(kRackPrevBtn), x, y))
                {
                    if (r0 > 0)
                        selectRack(r0 - 1);
                    return true;
                }
                if (contains(hitArea(kRackNextBtn), x, y))
                {
                    if (r0 + 1 < kRacks)
                        selectRack(r0 + 1);
                    return true;
                }
            }

            // 3. Per-tab down handling.
            if (tab == 0)
            {
                const RectF vp = tracksViewport(body);
                if (contains(vp, x, y))
                {
                    touchDownInScrollVp_ = true;
                    dragging_ = false;
                    dragStartX_ = x;
                    dragStartY_ = y;
                    dragStartScroll_ = clampedTracksScroll(vp);
                    return true;
                }
                return false;
            }
            if (tab == 1)
                return tapRacksTab(body, mv, x, y);
            if (tab == 2)
                return tapGlobalBusesTab(mv, x, y);
            if (tab == 3)
            {
                if (contains(hitArea(kOutAssignBtn), x, y))
                {
                    openAssignModePopup(mv);
                    return true;
                }
                if (contains(hitArea(kOutCueBtn), x, y))
                {
                    openCuePopup(mv);
                    return true;
                }
                if (contains(hitArea(kOutLayerRackBtn), x, y))
                {
                    outputLayer_ = 0;
                    outputScroll_ = 0.0f;
                    return true;
                }
                if (contains(hitArea(kOutLayerTrackBtn), x, y))
                {
                    outputLayer_ = 1;
                    outputScroll_ = 0.0f;
                    return true;
                }
                const RectF vp = outputsViewport(body);
                if (contains(vp, x, y))
                {
                    touchDownInScrollVp_ = true;
                    dragging_ = false;
                    dragStartX_ = x;
                    dragStartY_ = y;
                    dragStartScroll_ = std::clamp(outputScroll_, 0.0f, maxOutputsScroll(vp));
                    return true;
                }
                return false;
            }
            return false;
        }

        if (e.value == touch::kDrag)
        {
            if (! touchDownInScrollVp_)
                return false;
            const float dy = y - dragStartY_;
            if (! dragging_ && std::fabs(dy) >= 10.0f)
                dragging_ = true;
            if (dragging_)
            {
                if (tab == 0)
                {
                    const RectF vp = tracksViewport(body);
                    setTracksScroll(dragStartScroll_ - dy, vp);
                }
                else if (tab == 3)
                {
                    const RectF vp = outputsViewport(body);
                    outputScroll_ = std::clamp(dragStartScroll_ - dy, 0.0f, maxOutputsScroll(vp));
                }
            }
            return true;
        }

        if (e.value == touch::kUp)
        {
            pressedTab_ = -1;
            const bool wasDown = touchDownInScrollVp_;
            const bool wasDrag = dragging_;
            touchDownInScrollVp_ = false;
            dragging_ = false;
            if (wasDown && ! wasDrag)
            {
                if (tab == 0)
                    return tapTracksTab(body, mv, x, y);
                if (tab == 3)
                    return tapOutputsTab(body, mv, x, y);
            }
            return wasDown;
        }
        return false;
    }

    bool tapTracksTab(const RectF& body, const DeviceMatrixView* mv, float x, float y)
    {
        const RectF vp = tracksViewport(body);
        if (! contains(vp, x, y))
            return false;
        const float scroll = clampedTracksScroll(vp);
        const int row0 = static_cast<int>(std::floor((y - vp.y + scroll) / kTrackRowPitch));
        if (row0 < 0 || row0 >= kTracks)
            return false;
        const float ry = vp.y + static_cast<float>(row0) * kTrackRowPitch - scroll;
        if (y > ry + kTrackRowH)
            return false;

        host_->selectTrack(row0 + 1);
        for (int u = 0; u < kTrackSlots; ++u)
        {
            const RectF cell {kTrackSlotX0 + kTrackSlotPitch * static_cast<float>(u), ry, kTrackSlotW, kTrackRowH};
            if (! contains(cell, x, y))
                continue;
            const bool occupied =
                mv != nullptr && mv->tracks[static_cast<std::size_t>(row0)][static_cast<std::size_t>(u)].occupied;
            const bool available =
                mv == nullptr || mv->tracks[static_cast<std::size_t>(row0)][static_cast<std::size_t>(u)].available;
            if (! available)
                return true;
            if (occupied && contains(slotBypassRect(cell, 36.0f), x, y))
                host_->command({"device.matrix.toggleBypass", static_cast<int>(DeviceScope::Track), row0, u});
            else
                host_->command({"device.matrix.open", static_cast<int>(DeviceScope::Track), row0, u});
            return true;
        }
        return true;
    }

    bool tapRacksTab(const RectF& body, const DeviceMatrixView* mv, float x, float y)
    {
        float y0 = 0.0f, rowH = 0.0f, pitch = 0.0f;
        racksRowMetrics(body, y0, rowH, pitch);
        if (y < y0)
            return false;
        const int r0 = static_cast<int>(std::floor((y - y0) / pitch));
        if (r0 < 0 || r0 >= kRacks)
            return false;
        const float ry = y0 + static_cast<float>(r0) * pitch;
        if (y > ry + rowH)
            return false;

        selectRack(r0);
        for (int u = 0; u < kRackSlots; ++u)
        {
            const RectF cell {kRackSlotX0 + kRackSlotPitch * static_cast<float>(u), ry, kRackSlotW, rowH};
            if (! contains(cell, x, y))
                continue;
            const bool occupied =
                mv != nullptr && mv->racks[static_cast<std::size_t>(r0)][static_cast<std::size_t>(u)].occupied;
            if (occupied && contains(slotBypassRect(cell, 36.0f), x, y))
                host_->command({"device.matrix.toggleBypass", static_cast<int>(DeviceScope::Scene), r0, u});
            else
                host_->command({"device.matrix.open", static_cast<int>(DeviceScope::Scene), r0, u});
            return true;
        }
        return true;
    }

    bool tapGlobalBusesTab(const DeviceMatrixView* mv, float x, float y)
    {
        const auto checkBusRow = [&](const RectF& row, DeviceScope scope, int count, float slotW, float slotPitch,
                                     std::span<const DeviceMatrixSlot> slots) -> bool
        {
            if (! contains(row, x, y))
                return false;
            for (int u = 0; u < count; ++u)
            {
                const RectF cell {kBusSlotX0 + slotPitch * static_cast<float>(u), row.y + 12.0f, slotW, row.h - 24.0f};
                if (! contains(cell, x, y))
                    continue;
                const bool occupied = u < static_cast<int>(slots.size()) && slots[static_cast<std::size_t>(u)].occupied;
                if (occupied && contains(slotBypassRect(cell, 40.0f), x, y))
                    host_->command({"device.matrix.toggleBypass", static_cast<int>(scope), 0, u});
                else
                    host_->command({"device.matrix.open", static_cast<int>(scope), 0, u});
                return true;
            }
            return true;
        };

        const std::array<DeviceMatrixSlot, kSendSlots> emptySend {};
        const std::array<DeviceMatrixSlot, kMasterSlots> emptyMaster {};
        if (checkBusRow(kSendARow, DeviceScope::SendA, kSendSlots, kSendSlotW, kSendSlotPitch,
                        mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->sendA)
                                      : std::span<const DeviceMatrixSlot>(emptySend)))
            return true;
        if (checkBusRow(kSendBRow, DeviceScope::SendB, kSendSlots, kSendSlotW, kSendSlotPitch,
                        mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->sendB)
                                      : std::span<const DeviceMatrixSlot>(emptySend)))
            return true;
        if (checkBusRow(kMasterRow, DeviceScope::Master, kMasterSlots, kMasterSlotW, kMasterSlotPitch,
                        mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->master)
                                      : std::span<const DeviceMatrixSlot>(emptyMaster)))
            return true;

        if (contains(hitArea(kAfsToggleBtn), x, y))
        {
            const bool cur = mv != nullptr ? mv->afs.active : (afsValue(host_, "afs.active") >= 0.5f);
            host_->values().set("afs.active", 0, cur ? 0.0f : 1.0f);
            return true;
        }
        if (contains(hitArea(kAfsInspectBtn), x, y) || contains(kAfsCard, x, y))
        {
            host_->open("mixer.afs");
            return true;
        }
        return false;
    }

    bool tapOutputsTab(const RectF& body, const DeviceMatrixView* mv, float x, float y)
    {
        const RectF vp = outputsViewport(body);
        if (! contains(vp, x, y))
            return false;
        const float scroll = std::clamp(outputScroll_, 0.0f, maxOutputsScroll(vp));
        const int row = static_cast<int>(std::floor((y - vp.y + scroll) / kOutRowPitch));
        if (row < 0 || row >= kTracks)
            return false;
        const float ry = vp.y + static_cast<float>(row) * kOutRowPitch - scroll;
        if (y > ry + kOutRowH)
            return false;

        if (outputLayer_ == 0)
            selectRack(row);
        else
            host_->selectTrack(row + 1);

        const int mode = assignMode(mv);
        const auto& values = mode == 0 ? kOutValuesM6 : kOutValues8Ch;
        for (int c = 0; c < kOutCols; ++c)
        {
            const RectF cell {kOutColX0 + kOutColPitch * static_cast<float>(c), ry, kOutColW, kOutRowH};
            if (! contains(cell, x, y))
                continue;
            host_->command({"device.matrix.setOutput", outputLayer_, row, values[static_cast<std::size_t>(c)]});
            return true;
        }

        const RectF thruCell {kOutThruX, ry, kOutThruW, kOutRowH};
        if (outputLayer_ == 1 && mv != nullptr && mv->trackOutputs[static_cast<std::size_t>(row)].isThru &&
            contains(thruCell, x, y))
        {
            const bool cur = mv->trackOutputs[static_cast<std::size_t>(row)].thruBypass;
            setTrackParam(*host_, "track.thruBypass", row + 1, cur ? 0.0f : 1.0f);
            return true;
        }
        return true;
    }

    ScreenHost* host_;
    RectF baseBounds_ {};
    int pressedTab_ = -1;
    int outputLayer_ = 0; // 0 = Racks, 1 = Tracks
    float outputScroll_ = 0.0f;
    bool touchDownInScrollVp_ = false;
    bool dragging_ = false;
    float dragStartX_ = 0.0f;
    float dragStartY_ = 0.0f;
    float dragStartScroll_ = 0.0f;
    mutable std::uint32_t paintedChanges_ = 0;
    mutable FixedText<32> rackTitle_ {};
    mutable FixedText<24> chainsText_ {};
    mutable FixedText<48> afsOwnerLine_ {};
    mutable FixedText<80> afsSummaryLine_ {};
    mutable FixedText<24> assignBtnText_ {};
    mutable FixedText<28> cueBtnText_ {};
};

std::unique_ptr<Widget> makeDeviceMatrix(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<DeviceMatrixBody>(a);
}
} // namespace

void registerDeviceMatrix(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("DeviceMatrix", &makeDeviceMatrix);
    screens.add(ScreenSpec {.id = "device.matrix",
                            .title = "BUSES",
                            .parent = "home",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "DeviceMatrix",
                            .strip = {"BUSES", {}}});
}
} // namespace gui::screens
