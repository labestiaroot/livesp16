// Layout constants of 07-ui-design/03-layout-grid.md (UID-100…125) on the 1280 × 768 lpx canvas: the four fixed
// regions, the context-bar slots, the body templates, rails, the knob strip and the popup catalogue
// (screens/popups-and-feedback.md). Region heights and the rail width come from the size tokens; paddings from the
// spacing scale (UID-050). Every rect is a multiple of 4 lpx (UID-103; tests/unit/ui/test_layout.cpp checks it).
// Screen packages check their own rects with insideTemplate() in their tests.
#pragma once

#include "gui/core/ScreenSpec.h"
#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"

#include <array>
#include <cstddef>

namespace gui::layout
{
namespace tk = ::gui::tokens;

inline constexpr float canvasW = tk::canvasWidth, canvasH = tk::canvasHeight;
constexpr float floor4(float v) noexcept
{
    return static_cast<float>(static_cast<int>(v / 4) * 4);
}
inline constexpr float pad = tk::space[4]; // 16: region padding, gaps between tiles and rail items
inline constexpr float gap = tk::space[2]; // 8: gaps between context-bar slots and menu buttons

// The four regions (UID-001, UID-110, PR-D2 D-01 / D-02): compact 208 lpx chrome (32 + 80 + 96), collapsible strip.
inline constexpr float statusY = 0, statusH = tk::sizeStatusRow;                         // 0–32 (h=32)
inline constexpr float contextY = statusH, contextH = tk::sizeContextBar;                // 32–112 (h=80)
inline constexpr float stripH = tk::sizeKnobStrip, stripY = canvasH - stripH;            // 672–768 (h=96)
inline constexpr float bodyY = contextY + contextH, bodyH = stripY - bodyY;              // 112–672 (h=560)
inline constexpr float bodyHCollapsed = canvasH - bodyY;                                 // 112–768 (h=656)
inline constexpr float contentTop = bodyY + pad, contentBottom = stripY - pad;           // 128–656
inline constexpr float contentBottomCollapsed = canvasH - pad;                           // 752
inline constexpr RectF statusRow{0, statusY, canvasW, statusH};
inline constexpr RectF contextBar{0, contextY, canvasW, contextH};
inline constexpr RectF body{0, bodyY, canvasW, bodyH};
inline constexpr RectF bodyCollapsed{0, bodyY, canvasW, bodyHCollapsed};
inline constexpr RectF knobStrip{0, stripY, canvasW, stripH};
inline constexpr RectF canvas{0, 0, canvasW, canvasH};

// Status row (frame.md StatusRow, PR-D2 D-01): breadcrumb at x 16 (max 560 wide), notification slot x 320–880.
inline constexpr float breadcrumbX = pad, breadcrumbMaxW = 560, statusCentreY = statusH / 2;
inline constexpr float notifyX0 = 320, notifyX1 = 880;
inline constexpr float indicatorsRight = canvasW - pad, indicatorPitch = 48;

// Context bar (PR-D2 D-01 / D-03): controls y 40–104 (h=64, 8 lpx top/bottom pad), strict 4 lpx grid.
inline constexpr float ctlY = contextY + tk::space[2], ctlH = 64;
inline constexpr RectF slotA{16, ctlY, 80, ctlH};         // [PROJECT / ↩]
inline constexpr RectF slotB{104, ctlY, 136, ctlH};       // [BPM] only (QUANTIZE removed per D-03)
inline constexpr RectF slotD{248, ctlY, 208, ctlH};       // [BAR:BEAT:STEP] only (SCOPE & SCN·PAT removed per D-03)
inline constexpr RectF slotE{464, ctlY, 800, ctlH};       // Right cluster: Menu / TrackContext / TrackTypeBypass / Preset
inline constexpr RectF mixerBtn{464, ctlY, 144, ctlH};    // [MIXER]
inline constexpr RectF busesBtn{616, ctlY, 160, ctlH};    // [BUSES (N)]
inline constexpr RectF xyFxReserved{784, ctlY, 160, ctlH}; // Reserved slot for PR-D3c [XY FX] (non-interactive)
inline constexpr RectF songBtn{952, ctlY, 144, ctlH};     // [SONG]
inline constexpr RectF utilityBtn{1104, ctlY, 160, ctlH}; // [UTILITY]
// Deprecated compile-compatibility aliases (removed from active ContextBar rendering/hit-testing per D-03).
inline constexpr RectF devicesBtn = busesBtn;
inline constexpr RectF scopePill{0, 0, 0, 0};
inline constexpr float pairW = (slotE.w - gap) / 2; // 396 lpx each (TRACK TYPE + BYPASS)
inline constexpr RectF trackTypeBox{slotE.x, ctlY, pairW, ctlH};
inline constexpr RectF bypassBox{slotE.x + pairW + gap, ctlY, pairW, ctlH};
inline constexpr float readoutX = slotD.x + 12, captionY = ctlY + 16, valueY = ctlY + 44;

// Body templates (03-layout-grid.md "Body layouts", PR-D2 D-02 / D-09): railW = 160 lpx, optional collapsed strip.
struct BodyRects
{
    RectF rail{}, content{}, meter{}, meter2{};
};
inline constexpr float contentH = contentBottom - contentTop;                   // 528 (+48 lpx vs baseline)
inline constexpr float contentHCollapsed = contentBottomCollapsed - contentTop; // 624 (+144 lpx vs baseline)
inline constexpr float railW = tk::sizeRail;                                    // 160 lpx (D-09)
inline constexpr float railNarrowW = 144; // legacy narrow rail (kept until Mixer migrates to BodyTemplate::Full)
constexpr BodyRects bodyRects(BodyTemplate t, bool stripCollapsed = false) noexcept
{
    const float ch = stripCollapsed ? contentHCollapsed : contentH;
    const RectF rail{16, contentTop, railW, ch};
    const RectF meterR{1176, contentTop, 88, ch};
    switch (t)
    {
    case BodyTemplate::Full:
        return {{}, {16, contentTop, 1248, ch}, {}, {}};
    case BodyTemplate::ContentMeter:
        return {{}, {16, contentTop, 1144, ch}, meterR, {}};
    case BodyTemplate::RailContent:
        return {rail, {192, contentTop, 1072, ch}, {}, {}};
    case BodyTemplate::RailContentMeter:
        return {rail, {192, contentTop, 968, ch}, meterR, {}};
    case BodyTemplate::RailContentMeters2:
        return {{16, contentTop, railNarrowW, ch}, {168, contentTop, 992, ch}, {1168, contentTop, 48, ch},
                {1216, contentTop, 48, ch}};
    case BodyTemplate::RailMeterContent:
        return {rail, {296, contentTop, 968, ch}, {192, contentTop, 88, ch}, {}};
    case BodyTemplate::Grid:
        return {{}, {16, contentTop, 1248, ch}, {}, {}};
    }
    return {};
}
// Editor + overview bodies (PLAYBACK, SET SLICE, SAMPLING EDIT, LIVE SAMPLING; PR-D2 Lote 4+): compact 44 lpx overview.
inline constexpr float overviewH = 44, overviewY = contentBottom - pad - overviewH;
inline constexpr float editorY = contentTop, editorH = overviewY - pad - editorY;
constexpr bool hasRail(BodyTemplate t) noexcept
{
    return bodyRects(t).rail.w > 0;
}

// True when r lies inside the template's content box, rail or meter column (screen packages test their rects).
constexpr bool inside(const RectF& outer, const RectF& r) noexcept
{
    return outer.w > 0 && r.x >= outer.x && r.y >= outer.y && r.x + r.w <= outer.x + outer.w &&
           r.y + r.h <= outer.y + outer.h;
}
constexpr bool insideTemplate(BodyTemplate t, const RectF& r, bool stripCollapsed = false) noexcept
{
    const auto b = bodyRects(t, stripCollapsed);
    return inside(b.content, r) || inside(b.rail, r) || inside(b.meter, r) || inside(b.meter2, r);
}
constexpr bool onGrid(float v) noexcept
{
    return static_cast<float>(static_cast<int>(v / 4)) * 4 == v;
}
constexpr bool onGrid(const RectF& r) noexcept
{
    return onGrid(r.x) && onGrid(r.y) && onGrid(r.w) && onGrid(r.h);
}

// Rail (PR-D2 D-09: w = 160): four 160 × 120 items, five compact 160 × 96 items, six dense 160 × 80 items.
inline constexpr std::size_t railMax = 4, railCompactMax = 5, railDenseMax = 6;
inline constexpr float railItemH = floor4((contentH - 3 * pad) / 4),
                       railCompactH = floor4((contentH - 4 * tk::space[3]) / 5),
                       railDenseH = floor4((contentH - 5 * tk::space[2]) / 6);
constexpr RectF railItem(int i, bool compact = false, float w = railW) noexcept
{
    return compact ? RectF{16, contentTop + (railCompactH + tk::space[3]) * static_cast<float>(i), w, railCompactH}
                   : RectF{16, contentTop + (railItemH + pad) * static_cast<float>(i), w, railItemH};
}
// Item i of a rail of `count` items: the normal, compact or dense rail.
constexpr RectF railItemOf(int i, std::size_t count, float w = railW) noexcept
{
    if (count > railCompactMax)
        return {16, contentTop + (railDenseH + tk::space[2]) * static_cast<float>(i), w, railDenseH};
    return railItem(i, count > railMax, w);
}

// Knob strip (UID-120, PR-D2 D-01/D-02/D-13): y 672–768 (96 lpx), rigid owner bar y 672–692 (20 lpx), columns y 692–768 (76 lpx).
inline constexpr float tabW = 248, tabTopW = 224, tabH = 20;
inline constexpr float columnX0 = pad, columnW = 208;
inline constexpr float columnTop = stripY + tabH, columnH = stripH - tabH;
inline constexpr float columnCaptionY = columnTop + 12, columnValueY = columnTop + 36, columnTrackY = columnTop + 56,
                       columnSubY = columnTop + 66;
inline constexpr float columnUnderlineY = columnValueY + 14, separatorY0 = columnTop + 4, separatorY1 = canvasH - 4;
inline constexpr float columnLockY = columnTop + 2, columnLockH = columnH - 4; // the locked column's outline
static_assert(columnSubY + tk::caption.line / 2 <= canvasH, "the sub-readout line fits in the strip");
static_assert(columnH >= tk::sizeHitMin, "the columns stay comfortable touch targets");
constexpr float columnX(int n0) noexcept
{
    return columnX0 + columnW * static_cast<float>(n0);
}
constexpr RectF column(int n0) noexcept
{
    return {columnX(n0), columnTop, columnW, columnH};
}

// Track tile grid (TRACK SETTING): 278 × 108 in pad order (UID-005, UID-500), four rows filling contentH.
inline constexpr float tileW = 278, tileH = (contentH - 3 * pad) / 4;
constexpr RectF trackTile(int track1Based) noexcept
{
    const int row = 3 - (track1Based - 1) / 4, col = (track1Based - 1) % 4;
    return {16.0f + (tileW + pad) * static_cast<float>(col), contentTop + (tileH + pad) * static_cast<float>(row),
            tileW, tileH};
}

// SceneView v2 (PR-TWL-03D): Left 4x4 Track Grid (16..744, 152..544), Central Fixed Vertical EDIT Rail
// (756..844, 152..544), Right Device Inspector Panel (856..1264, 152..544), Bottom 1x16 Scenes Strip (16..1264,
// 556..632).
inline constexpr float sceneV2TrackW = 176, sceneV2TrackH = 92, sceneV2Gap = 8;
constexpr RectF sceneV2TrackRect(int t1) noexcept
{
    const int row = 3 - (t1 - 1) / 4, col = (t1 - 1) % 4;
    return {16.0f + 184.0f * static_cast<float>(col), 152.0f + 100.0f * static_cast<float>(row),
            sceneV2TrackW, sceneV2TrackH};
}
inline constexpr RectF sceneV2EditHeaderRect {756, 152, 88, 32};
constexpr RectF sceneV2EditBtnRect(int i) noexcept
{
    return {756.0f, 188.0f + 60.0f * static_cast<float>(i), 88.0f, 56.0f}; // i = 0..5 -> ends y=544
}
constexpr RectF sceneV2DeviceTabRect(int tab) noexcept
{
    return {856.0f + 112.0f * static_cast<float>(tab), 152.0f, 108.0f, 48.0f}; // tab = 0..2 ([MST],[SCN],[TRK])
}
inline constexpr RectF sceneV2DevicePageRect {1192, 152, 72, 48};
constexpr RectF sceneV2DeviceSlotRect(int slot) noexcept
{
    return {856.0f, 212.0f + 56.0f * static_cast<float>(slot), 408.0f, 52.0f}; // slot = 0..5 -> ends y=544
}
constexpr RectF sceneV2DeviceBypassRect(int slot) noexcept
{
    return {856.0f + 328.0f, 212.0f + 56.0f * static_cast<float>(slot) + 8.0f, 72.0f, 36.0f};
}
constexpr RectF sceneV2SceneRect(int s1) noexcept
{
    const int idx = s1 - 1;
    const int grp = idx / 4, inGrp = idx % 4;
    return {16.0f + 316.0f * static_cast<float>(grp) + 76.0f * static_cast<float>(inGrp),
            556.0f, 72.0f, 76.0f};
}

// DeviceView (PR-TWL-04D): 4 lpx-aligned geometry inside BodyTemplate::Full (x 16..1264, y 152..632), zero overlap with
// fxvis::kKnobY / kKnobTop.
constexpr RectF deviceScopeBtnRect(int i) noexcept
{
    return {24.0f + 128.0f * static_cast<float>(i), 156.0f, 120.0f, 44.0f};
}
inline constexpr RectF deviceMoveLeftRect{668, 156, 56, 44};
inline constexpr RectF deviceMoveRightRect{732, 156, 56, 44};
inline constexpr RectF deviceAddRect{796, 156, 108, 44};
inline constexpr RectF deviceDelRect{912, 156, 80, 44};
inline constexpr RectF deviceScRect{1000, 156, 140, 44};
inline constexpr RectF deviceAfsRect{1148, 156, 108, 44};
constexpr RectF deviceCardRect(int capacity, int slot) noexcept
{
    if (capacity <= 4)
        return {24.0f + 312.0f * static_cast<float>(slot), 208.0f, 300.0f, 52.0f};
    return {24.0f + 208.0f * static_cast<float>(slot), 208.0f, 196.0f, 52.0f};
}
constexpr RectF deviceCardBypassRect(int capacity, int slot) noexcept
{
    const auto card = deviceCardRect(capacity, slot);
    return {card.x + card.w - 48.0f, 212.0f, 44.0f, 44.0f};
}
constexpr RectF deviceOptionCellRect(int col, int span = 1) noexcept
{
    return {24.0f + 208.0f * static_cast<float>(col), 268.0f, 192.0f + 208.0f * static_cast<float>(span - 1), 64.0f};
}
inline constexpr RectF deviceVisualZone{32, 340, 1216, 152};

// Popups (03-layout-grid.md "Popups and modals", popups-and-feedback.md "Catalogue").
inline constexpr float popupW = 640, popupTitleH = 48, rowH = tk::sizeHitMin, groupRowH = 36;
inline constexpr int listVisibleRows = 8;
inline constexpr float popupMinY = 72;
// Centred kinds (UID-901): x = (1280 − w) / 2, y = max(72, (768 − h) / 2), both rounded down to 4 lpx.
constexpr RectF centred(float w, float h) noexcept
{
    const float y = floor4((canvasH - h) / 2);
    return {floor4((canvasW - w) / 2), y < popupMinY ? popupMinY : y, w, h};
}
inline constexpr RectF gridPopup{48, 48, 1184, 672};
inline constexpr float gridTitleH = 56, gridCellW = 208, gridCellH = 152, gridCellGap = 24;
inline constexpr RectF modalPanel{88, 64, 1104, 640};
inline constexpr float modalTitleH = 56;
inline constexpr RectF dialog{208, 48, 864, 336};
inline constexpr float dialogTitleH = 52; // screens/project.md "SAVE AS" / Rename dialog (PR-D2 D-17)
inline constexpr RectF textField{256, 140, 768, 52};
inline constexpr RectF dialogHint{256, 200, 768, 20};
inline constexpr float dialogQuickChipY = 236, dialogQuickChipW = 88, dialogQuickChipH = 44, dialogQuickChipPitch = 96;
constexpr RectF dialogQuickChip(int i) noexcept
{
    return {260.0f + dialogQuickChipPitch * static_cast<float>(i), dialogQuickChipY, dialogQuickChipW,
            dialogQuickChipH};
}
inline constexpr float dialogButtonY = 304, dialogButtonW = 240, dialogButtonH = 48;
constexpr RectF dialogButton(int i) noexcept
{
    return {256 + 264.0f * static_cast<float>(i), dialogButtonY, dialogButtonW, dialogButtonH};
}
inline constexpr RectF keyboard{0, 512, canvasW, 256};
inline constexpr float keyH = 52, keyGap = 8, keyRowPitch = 60, keyRow0 = 528;
inline constexpr float messageMinButtonW = 144, buttonH = 48;
inline constexpr float toastX = notifyX0, toastY = 2, toastH = 28, toastMaxW = 480, toastMinPad = gap;
inline constexpr float chipH = 24, chipY = 4;
inline constexpr float nestedOffset = tk::space[5]; // 24: a nested ListPopup sits 24 lpx lower and right
inline constexpr float popupRise = tk::space[2];    // 8: popup open "fade + 8 lpx rise"
inline constexpr float screenSlide = tk::space[4];  // 16: screen push/pop slide

// Compile-time PR-D2 4 lpx grid & compact chrome guarantees (ADR-TWL-06, INV-D2-01, INV-D2-02).
static_assert(statusH == 32 && contextH == 80 && stripH == 96, "PR-D2 D-01 compact 208 lpx chrome");
static_assert(bodyH == 560 && bodyHCollapsed == 656 && contentH == 528 && contentHCollapsed == 624,
              "PR-D2 D-01/D-02 body heights");
static_assert(railW == 160 && overviewH == 44, "PR-D2 D-09 railW=160 and Lote 4+ overviewH=44");
static_assert(onGrid(statusRow) && onGrid(contextBar) && onGrid(body) && onGrid(bodyCollapsed) && onGrid(knobStrip) &&
                  onGrid(canvas),
              "global regions on 4 lpx grid");
static_assert(onGrid(slotA) && onGrid(slotB) && onGrid(slotD) && onGrid(slotE) && onGrid(mixerBtn) &&
                  onGrid(busesBtn) && onGrid(xyFxReserved) && onGrid(songBtn) && onGrid(utilityBtn) &&
                  onGrid(trackTypeBox) && onGrid(bypassBox),
              "ContextBar slots on 4 lpx grid");
static_assert(onGrid(bodyRects(BodyTemplate::Full).content) && onGrid(bodyRects(BodyTemplate::RailContent).rail) &&
                  onGrid(bodyRects(BodyTemplate::RailContent).content) &&
                  onGrid(bodyRects(BodyTemplate::RailContentMeter).content) &&
                  onGrid(bodyRects(BodyTemplate::RailMeterContent).content) &&
                  onGrid(bodyRects(BodyTemplate::Full, true).content),
              "BodyTemplate rects on 4 lpx grid");
static_assert(onGrid(railItem(0, false)) && onGrid(railItem(0, true)) && onGrid(railItemOf(0, 6)),
              "rail items on 4 lpx grid");
static_assert(onGrid(modalPanel) && onGrid(dialog) && onGrid(textField) && onGrid(dialogQuickChip(0)) &&
                  onGrid(dialogQuickChip(7)) && onGrid(dialogButton(0)) && onGrid(keyboard),
              "modal and dialog geometry on 4 lpx grid");
} // namespace gui::layout
