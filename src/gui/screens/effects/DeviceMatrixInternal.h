#pragma once

// BUSES / DEVICE MATRIX (PR-D2 D-06 / D-18 / O1, ADR-TWL-06): Full-width 4-tab container matrix ("device.matrix")
// consuming the zero-allocation POD view "device.matrix" (DeviceMatrixView).
//   Tab 0 [TRACKS]       : 16 Tracks x 3 FX slots with vertical touch-drag scroll + Scrollbar (zero T1-8/T9-16 buttons)
//                          and Selector / Pad 1..16 row jump.
//   Tab 1 [RACKS 1-16]   : Dense 16 x 3 industrial matrix with zero scroll.
//   Tab 2 [GLOBAL BUSES] : SEND A (2) + SEND B (2) + MASTER (3) with live stereo meters + dedicated PROPHET-6 AFS card.
//   Tab 3 [OUTPUTS] (O1) : Rigid sub-bar (ASSIGN MODE, HP CUE, LAYER: RACKS / TRACKS / BUSES) + analog-only 4-col
//                          ([MST/RACK] [3-4] [5-6] [7-8]) with live row meters (USB columns only when hasUsbOutputs).
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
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
namespace device_matrix_detail
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kTracks = base::kTracks;
constexpr int kRacks = base::kRacks;
constexpr int kTrackSlots = base::kTrackChainMax;   // 3
constexpr int kRackSlots = base::kRackChainMax;     // 3
constexpr int kSendSlots = base::kSendChainMax;     // 2
constexpr int kMasterSlots = base::kMasterChainMax; // 3

constexpr float kTabH = 44.0f;
constexpr float kTabW = 176.0f;
constexpr float kTabGap = 4.0f;
constexpr float kTabStripW = kTabW * 4.0f + kTabGap * 3.0f; // 716 lpx

// Right-slot controls inside y = 128..168 (h = 40, 4 lpx aligned).
constexpr float kRightY = L::contentTop;
constexpr float kRightH = 40.0f;
constexpr RectF kRackPrevBtn{748.0f, kRightY, 44.0f, kRightH};
constexpr RectF kRackNameBox{796.0f, kRightY, 224.0f, kRightH};
constexpr RectF kRackNextBtn{1024.0f, kRightY, 44.0f, kRightH};
constexpr RectF kChainsBadge{1084.0f, kRightY, 180.0f, kRightH};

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
constexpr RectF kSendARow{24.0f, 184.0f, 1232.0f, 104.0f};
constexpr RectF kSendBRow{24.0f, 296.0f, 1232.0f, 104.0f};
constexpr RectF kMasterRow{24.0f, 408.0f, 1232.0f, 104.0f};
constexpr RectF kAfsCard{24.0f, 520.0f, 1232.0f, 124.0f};
constexpr float kBusBadgeW = 196.0f;
constexpr float kBusSlotX0 = 228.0f;
constexpr float kSendSlotW = 248.0f;
constexpr float kSendSlotPitch = 256.0f;
constexpr float kMasterSlotW = 164.0f;
constexpr float kMasterSlotPitch = 172.0f;
constexpr RectF kAfsToggleBtn{892.0f, 556.0f, 152.0f, 52.0f};
constexpr RectF kAfsInspectBtn{1056.0f, 556.0f, 184.0f, 52.0f};

// Tab 3 [OUTPUTS] (O1 / PR-B3B) geometry (strict 4 lpx grid).
constexpr float kOutSubY = L::contentTop + kTabH + 8.0f; // 180
constexpr float kOutSubH = 44.0f;
constexpr RectF kOutAssignBtn{24.0f, kOutSubY, 200.0f, kOutSubH};
constexpr RectF kOutCueBtn{232.0f, kOutSubY, 224.0f, kOutSubH};
constexpr RectF kOutLayerRackBtn{472.0f, kOutSubY, 116.0f, kOutSubH};
constexpr RectF kOutLayerTrackBtn{592.0f, kOutSubY, 116.0f, kOutSubH};
constexpr RectF kOutLayerBusBtn{712.0f, kOutSubY, 116.0f, kOutSubH};
constexpr float kOutHeaderY = kOutSubY + kOutSubH + 8.0f; // 232
constexpr float kOutHeaderH = 24.0f;
constexpr float kOutVpY = kOutHeaderY + kOutHeaderH + 4.0f; // 260
constexpr float kOutLabelX = 24.0f;
constexpr float kOutLabelW = 200.0f;
constexpr float kOutMeterX = 232.0f;
constexpr float kOutMeterW = 180.0f;
constexpr float kOutAnalogX0 = 424.0f;
constexpr float kOutAnalogRackW = 200.0f;
constexpr float kOutAnalogRackPitch = 208.0f;
constexpr float kOutAnalogTrackW = 180.0f;
constexpr float kOutAnalogTrackPitch = 188.0f;
constexpr int kOutAnalogCols = 4;
// Optional USB-extended column layout (rendered ONLY when mv->hasUsbOutputs == true).
constexpr float kOutUsbLabelW = 152.0f;
constexpr float kOutUsbMeterX = 180.0f;
constexpr float kOutUsbMeterW = 68.0f;
constexpr float kOutUsbColX0 = 256.0f;
constexpr float kOutUsbColW = 72.0f;
constexpr float kOutUsbColPitch = 76.0f;
constexpr int kOutUsbTotalCols = 12; // 4 analog + 8 USB pairs
constexpr float kOutThruX = 1184.0f;
constexpr float kOutThruW = 68.0f;
constexpr float kOutRowH = 24.0f;
constexpr float kOutRowPitch = 28.0f;
constexpr float kOutScrollTotal = kOutRowPitch * static_cast<float>(kTracks); // 448 lpx
// OUTPUTS -> BUSES sub-tab (4 dedicated cards: SEND A, SEND B, MASTER, AFS).
constexpr float kOutBusRowX = 24.0f;
constexpr float kOutBusRowW = 1232.0f;
constexpr float kOutBusRowY0 = 236.0f;
constexpr float kOutBusRowH = 88.0f;
constexpr float kOutBusRowPitch = 96.0f;

constexpr std::array<FolderTabItem, 4> kMatrixTabs{{
    {"TRACKS"},
    {"RACKS 1-16"},
    {"GLOBAL BUSES"},
    {"OUTPUTS"},
}};

constexpr std::array<int, kOutAnalogCols> kOutAnalogValues{{0, 2, 3, 4}};
constexpr std::array<std::string_view, kOutAnalogCols> kOutRackLabels{{"MST", "3-4", "5-6", "7-8"}};
constexpr std::array<std::string_view, kOutAnalogCols> kOutTrackLabels{{"RACK", "3-4", "5-6", "7-8"}};
constexpr std::array<int, kOutUsbTotalCols> kOutUsbValues{{0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}};
constexpr std::array<std::string_view, kOutUsbTotalCols> kOutUsbRackLabels{
    {"MST", "3-4", "5-6", "7-8", "U1-2", "U3-4", "U5-6", "U7-8", "U9-10", "U11-12", "U13-14", "U15-16"}};
constexpr std::array<std::string_view, kOutUsbTotalCols> kOutUsbTrackLabels{
    {"RACK", "3-4", "5-6", "7-8", "U1-2", "U3-4", "U5-6", "U7-8", "U9-10", "U11-12", "U13-14", "U15-16"}};

constexpr int kCueM6[] = {0, 2, 3, 4, 7, 8, 9, 10, 11, 12};
constexpr int kCue8[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
constexpr std::array<std::string_view, 13> kOutputEnumNames{{"MASTER", "OUT 1-2", "OUT 3-4", "OUT 5-6", "OUT 7-8",
                                                             "MONO 1", "MONO 2", "MONO 3", "MONO 4", "MONO 5", "MONO 6",
                                                             "MONO 7", "MONO 8"}};

constexpr bool checkDeviceMatrixLayout() noexcept
{
    const RectF collapsed{16.0f, L::contentTop, 1248.0f, L::contentHCollapsed};
    const RectF normal{16.0f, L::contentTop, 1248.0f, L::contentH};
    const RectF lastTrackSlot{kTrackSlotX0 + kTrackSlotPitch * static_cast<float>(kTrackSlots - 1), kTracksVpY,
                              kTrackSlotW, kTrackRowH};
    const RectF lastRackSlot{kRackSlotX0 + kRackSlotPitch * static_cast<float>(kRackSlots - 1), 200.0f, kRackSlotW,
                             28.0f};
    const RectF lastSendSlot{kBusSlotX0 + kSendSlotPitch * static_cast<float>(kSendSlots - 1), 196.0f, kSendSlotW,
                             80.0f};
    const RectF lastMasterSlot{kBusSlotX0 + kMasterSlotPitch * static_cast<float>(kMasterSlots - 1), 420.0f,
                               kMasterSlotW, 80.0f};
    const RectF lastAnalogRack{kOutAnalogX0 + kOutAnalogRackPitch * static_cast<float>(kOutAnalogCols - 1), kOutVpY,
                               kOutAnalogRackW, kOutRowH};
    const RectF lastAnalogTrack{kOutAnalogX0 + kOutAnalogTrackPitch * static_cast<float>(kOutAnalogCols - 1), kOutVpY,
                                kOutAnalogTrackW, kOutRowH};
    const RectF lastUsbCol{kOutUsbColX0 + kOutUsbColPitch * static_cast<float>(kOutUsbTotalCols - 1), kOutVpY,
                           kOutUsbColW, kOutRowH};
    const RectF lastBusRow{kOutBusRowX, kOutBusRowY0 + kOutBusRowPitch * 3.0f, kOutBusRowW, kOutBusRowH};
    const RectF thruCol{kOutThruX, kOutVpY, kOutThruW, kOutRowH};
    return L::onGrid(collapsed) && L::onGrid(normal) && L::onGrid(kRackPrevBtn) && L::onGrid(kRackNameBox) &&
           L::onGrid(kRackNextBtn) && L::onGrid(kChainsBadge) && L::onGrid(lastTrackSlot) && L::onGrid(lastRackSlot) &&
           L::onGrid(kSendARow) && L::onGrid(kSendBRow) && L::onGrid(kMasterRow) && L::onGrid(kAfsCard) &&
           L::onGrid(kAfsToggleBtn) && L::onGrid(kAfsInspectBtn) && L::onGrid(lastSendSlot) &&
           L::onGrid(lastMasterSlot) && L::onGrid(kOutAssignBtn) && L::onGrid(kOutCueBtn) &&
           L::onGrid(kOutLayerRackBtn) && L::onGrid(kOutLayerTrackBtn) && L::onGrid(kOutLayerBusBtn) &&
           L::onGrid(lastAnalogRack) && L::onGrid(lastAnalogTrack) && L::onGrid(lastUsbCol) && L::onGrid(lastBusRow) &&
           L::onGrid(thruCol) && L::insideTemplate(BodyTemplate::Full, kAfsCard, false) &&
           L::insideTemplate(BodyTemplate::Full, kChainsBadge, false) &&
           (lastTrackSlot.x + lastTrackSlot.w) <= kTracksVpX + kTracksVpW &&
           (lastRackSlot.x + lastRackSlot.w) <= (collapsed.x + collapsed.w) - 8.0f &&
           (lastMasterSlot.x + lastMasterSlot.w) <= (kMasterRow.x + kMasterRow.w) - 4.0f &&
           (lastAnalogRack.x + lastAnalogRack.w) <= (collapsed.x + collapsed.w) - 8.0f &&
           (lastAnalogTrack.x + lastAnalogTrack.w) < thruCol.x && (lastUsbCol.x + lastUsbCol.w) < thruCol.x &&
           (lastBusRow.y + lastBusRow.h) <= (normal.y + normal.h) &&
           (thruCol.x + thruCol.w) <= (collapsed.x + collapsed.w) - 8.0f;
}
static_assert(checkDeviceMatrixLayout(), "PR-D2 D-06 BUSES DeviceMatrix layout must lie on 4 lpx grid");

inline float rigidRadius(const UiContext& ctx) noexcept
{
    return std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
}

inline RectF slotBypassRect(const RectF& cell, float badgeW) noexcept
{
    const float h = std::max(16.0f, cell.h - 12.0f);
    const float y = cell.y + (cell.h - h) * 0.5f;
    return {cell.right() - badgeW - 4.0f, y, badgeW, h};
}

class DeviceMatrixBody final : public Widget
{
public:
public:
    explicit DeviceMatrixBody(const BodyArgs& a) noexcept;
    RectF bounds() const noexcept override;
    void build(DrawList& dl, const UiContext& ctx) const override;
    bool dirty(double) const override;
    bool handle(const hal::ControlEvent& e, UiContext&) override;

private:
    const DeviceMatrixView* matrixView() const noexcept;
    int activeTab() const noexcept;
    int effectiveRack(const DeviceMatrixView* mv) const noexcept;
    RectF activeContainer() const noexcept;
    FolderTabsModel tabsModel(const RectF& outer) const noexcept;
    RectF tracksViewport(const RectF& body) const noexcept;
    float maxTracksScroll(const RectF& vp) const noexcept;
    float clampedTracksScroll(const RectF& vp) const noexcept;
    void setTracksScroll(float v, const RectF& vp) noexcept;
    void ensureTrackRowVisible(int row0) noexcept;
    RectF outputsViewport(const RectF& body) const noexcept;
    float maxOutputsScroll(const RectF& vp) const noexcept;
    void ensureOutputRowVisible(int row0) noexcept;
    void selectRack(int rack0);
    void drawSlotCell(DrawList& dl, const UiContext& ctx, const RectF& cell, const DeviceMatrixSlot& slot,
                      bool targeted, float badgeW, bool compact) const;
    void drawRightSlot(DrawList& dl, const UiContext& ctx, const DeviceMatrixView* mv) const;
    void drawTracksTab(DrawList& dl, const UiContext& ctx, const RectF& body, const DeviceMatrixView* mv) const;
    void racksRowMetrics(const RectF& body, float& y0, float& rowH, float& pitch) const noexcept;
    void drawRacksTab(DrawList& dl, const UiContext& ctx, const RectF& body, const DeviceMatrixView* mv) const;
    void drawBusMeterBlock(DrawList& dl, const UiContext& ctx, const RectF& row, std::string_view title,
                           const EngineFeeds::Level& lvl, float peakHoldDb) const;
    void drawGlobalBusesTab(DrawList& dl, const UiContext& ctx, const RectF&, const DeviceMatrixView* mv) const;
    int assignMode(const DeviceMatrixView* mv) const noexcept;
    int headphoneCue(const DeviceMatrixView* mv) const noexcept;
    int sendBusOutput(const DeviceMatrixView* mv, int sendIdx) const noexcept;
    bool outputMetersActive() const noexcept;
    void drawRowStereoMeter(DrawList& dl, const UiContext& ctx, const RectF& area, float dbL, float dbR,
                            bool muted) const;
    void drawOutputsBusesSubTab(DrawList& dl, const UiContext& ctx, const DeviceMatrixView* mv) const;
    void drawOutputsTab(DrawList& dl, const UiContext& ctx, const RectF& body, const DeviceMatrixView* mv) const;
    void openAssignModePopup(const DeviceMatrixView* mv);
    void openCuePopup(const DeviceMatrixView* mv);
    bool handleTouch(const hal::ControlEvent& e);
    bool tapTracksTab(const RectF& body, const DeviceMatrixView* mv, float x, float y);
    bool tapRacksTab(const RectF& body, const DeviceMatrixView* mv, float x, float y);
    bool tapGlobalBusesTab(const DeviceMatrixView* mv, float x, float y);
    bool tapOutputsBusesSubTab(const DeviceMatrixView* mv, float x, float y);
    bool tapOutputsTab(const RectF& body, const DeviceMatrixView* mv, float x, float y);
    ScreenHost* host_;
    RectF baseBounds_{};
    int pressedTab_ = -1;
    int outputLayer_ = 0; // 0 = RACKS, 1 = TRACKS, 2 = BUSES
    float outputScroll_ = 0.0f;
    bool dragging_ = false;
    touch::TouchScroll touchScroll_{};
    mutable std::uint32_t paintedChanges_ = 0;
    mutable bool hadOutputMeterActivity_ = false;
    mutable UiState::PadMuteView drawnPadMuteView_ = UiState::PadMuteView::None;
    mutable FixedText<32> rackTitle_{};
    mutable FixedText<24> chainsText_{};
    mutable FixedText<48> afsOwnerLine_{};
    mutable FixedText<80> afsSummaryLine_{};
    mutable FixedText<24> assignBtnText_{};
    mutable FixedText<28> cueBtnText_{};
    mutable FixedText<36> outAfsOwner_{};
};
} // namespace device_matrix_detail
} // namespace gui::screens
