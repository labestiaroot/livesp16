#pragma once

#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/FolderTabs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace gui::screens::effects_detail
{
namespace tk = ::gui::tokens;
inline constexpr int kKnobs = base::kKnobs;
inline constexpr int kMaxSegments = 8; // a Segmented option shows at most this many items

inline constexpr RectF kPanel{16, layout::contentTop, 1248, layout::contentH};
inline constexpr RectF kBanner{24, 240, 1216, 80};
inline constexpr RectF kBannerButton{1032, 252, 192, 56};
inline constexpr RectF kDeviceBanner{24, 240, 1232, 64};
inline constexpr RectF kDeviceBannerButton{1048, 248, 192, 48};
inline constexpr RectF kSelectFx{1056, 160, 192, 56};
inline constexpr RectF kBypass{896, 160, 144, 56};
inline constexpr RectF kBusPage{640, 160, 240, 56};
inline constexpr RectF kMixHint{400, 172, 224, 32};
inline constexpr RectF kPresets{312, 160, 144, 56};
inline constexpr RectF kEditorMode{470, 160, 152, 56};    // PLUGIN
inline constexpr RectF kEditor{16, 236, 1248, 372};       // the plug-in's screen's zone
inline constexpr RectF kDeviceEditor{16, 336, 1248, 312}; // DeviceView plug-in screen zone (D-05)

// PR-D2 D-05 / D-18 DeviceView geometry: FolderTabs scope header + rigid action bar + expanded 308 lpx visual zone
// (zero redundant circular digital knobs above KnobStrip; strict 4 lpx grid inside BodyTemplate::Full).
inline constexpr float kDevTabH = 40.0f;
inline constexpr float kDevTabW = 108.0f;
inline constexpr float kDevTabGap = 4.0f;
inline constexpr float kDevTabStripW = kDevTabW * 5.0f + kDevTabGap * 4.0f; // 556 lpx
inline constexpr float kDevActionY = layout::contentTop;
inline constexpr float kDevActionH = 36.0f;
inline constexpr RectF kDevMoveLeft{584.0f, kDevActionY, 44.0f, kDevActionH};
inline constexpr RectF kDevMoveRight{632.0f, kDevActionY, 44.0f, kDevActionH};
inline constexpr RectF kDevAdd{684.0f, kDevActionY, 88.0f, kDevActionH};
inline constexpr RectF kDevDel{780.0f, kDevActionY, 64.0f, kDevActionH};
inline constexpr RectF kDevSc{852.0f, kDevActionY, 212.0f, kDevActionH};
inline constexpr RectF kDevScTap{1068.0f, kDevActionY, 84.0f, kDevActionH};
inline constexpr RectF kDevAfs{1160.0f, kDevActionY, 104.0f, kDevActionH};
inline constexpr RectF kDevVisualZone{32.0f, 340.0f, 1216.0f,
                                      308.0f}; // 308 lpx height (within 296..320 lpx D-05 target)
inline constexpr float kDevDividerY = 232.0f;

constexpr RectF devCardRect(int capacity, int slot) noexcept
{
    if (capacity <= 4)
        return {24.0f + 312.0f * static_cast<float>(slot), 176.0f, 296.0f, 52.0f};
    return {24.0f + 208.0f * static_cast<float>(slot), 176.0f, 192.0f, 52.0f};
}

constexpr RectF devCardBypassRect(int capacity, int slot) noexcept
{
    const auto card = devCardRect(capacity, slot);
    return {card.x + card.w - 48.0f, 180.0f, 44.0f, 44.0f};
}

constexpr RectF devOptionCellRect(int col, int span = 1) noexcept
{
    return {24.0f + 208.0f * static_cast<float>(col), 240.0f, 192.0f + 208.0f * static_cast<float>(span - 1), 60.0f};
}

inline constexpr std::array<FolderTabItem, 5> kDevFolderTabs{{
    {"TRK"},
    {"RCK"},
    {"SND A"},
    {"SND B"},
    {"MST"},
}};

constexpr bool checkDeviceViewD2Layout() noexcept
{
    return layout::onGrid(kPanel) && layout::onGrid(kDevMoveLeft) && layout::onGrid(kDevMoveRight) &&
           layout::onGrid(kDevAdd) && layout::onGrid(kDevDel) && layout::onGrid(kDevSc) && layout::onGrid(kDevScTap) &&
           layout::onGrid(kDevAfs) && layout::onGrid(devCardRect(4, 3)) && layout::onGrid(devCardRect(6, 5)) &&
           layout::onGrid(devCardBypassRect(6, 5)) && layout::onGrid(devOptionCellRect(0)) &&
           layout::onGrid(devOptionCellRect(5)) && layout::onGrid(kDevVisualZone) && layout::onGrid(kDeviceEditor) &&
           layout::onGrid(kDeviceBanner) && layout::onGrid(kDeviceBannerButton) &&
           layout::insideTemplate(BodyTemplate::Full, kDevVisualZone) &&
           layout::insideTemplate(BodyTemplate::Full, kDevAfs) && kDevVisualZone.h >= 296.0f &&
           kDevVisualZone.h <= 320.0f && (kPanel.x + kDevTabStripW) < kDevMoveLeft.x &&
           (kDevSc.x + kDevSc.w) < kDevScTap.x && (kDevScTap.x + kDevScTap.w) < kDevAfs.x;
}
static_assert(checkDeviceViewD2Layout(),
              "PR-D2 D-05 DeviceView geometry must lie on 4 lpx grid with 296-320 lpx visual");

// The plug-in's w x h screen in `zone`: at its own aspect ratio, as large as it fits, centred (the rectangle drawn and
// the one touches are mapped from).
inline RectF editorRectIn(RectF zone, int w, int h) noexcept
{
    if (w <= 0 || h <= 0)
        return zone;
    const float s = std::min(zone.w / static_cast<float>(w), zone.h / static_cast<float>(h));
    const float dw = s * static_cast<float>(w), dh = s * static_cast<float>(h);
    return {zone.x + (zone.w - dw) / 2, zone.y + (zone.h - dh) / 2, dw, dh};
}

inline constexpr float kOptionY = 240, kOptionH = 80, kKnobY = fxvis::kKnobY, kKnobR = fxvis::kKnobR;
inline constexpr std::string_view kBusItems[] = {"MASTER", "SEND"};
inline constexpr std::string_view kBusItemsSendB[] = {"MASTER", "SEND B"};

struct DeviceScopeTab
{
    std::string_view label;
    DeviceScope scope;
};
inline constexpr std::array<DeviceScopeTab, 5> kDeviceScopeTabs{{
    {"TRK", DeviceScope::Track},
    {"RCK", DeviceScope::Scene},
    {"SND A", DeviceScope::SendA},
    {"SND B", DeviceScope::SendB},
    {"MST", DeviceScope::Master},
}};
inline constexpr int kDeviceScopeCount = static_cast<int>(kDeviceScopeTabs.size());
inline constexpr int kDeviceActionCount = 7;
inline constexpr int kDeviceHeaderFixed = kDeviceScopeCount + kDeviceActionCount;

constexpr std::string_view sidechainTapLabel(std::uint8_t tap) noexcept
{
    switch (tap)
    {
    case 1:
        return "PRE";
    case 2:
        return "POST-FX";
    default:
        return "POST";
    }
}

constexpr int packSidechainPayload(int kind, int index, int tap, int rackPlusOne) noexcept
{
    return (kind & 0x7) + ((index & (base::kTracks - 1)) * 16) + ((tap & 0x3) * 256) + ((rackPlusOne & 0x1F) * 4096);
}
inline constexpr int kSendBSlotBase =
    base::kTracks * base::kTrackChainMax + base::kRackBuses * base::kRackChainMax + base::kSendChainMax;

constexpr bool sameRect(const RectF& a, const RectF& b) noexcept
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

inline const DeviceChainScopeView* chainScopeFor(const DeviceChainView* chain, int scope) noexcept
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
inline constexpr float kArcR = 33, kArcW = 4, kBodyR = 26, kStart = 135, kSweep = 270;
inline constexpr int kArcSteps = 78; // ≈ 2 lpx per dot along the arc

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

inline const ArcTable& arcTable()
{
    static const ArcTable t; // rt-ok: message-thread constant table, built at first use
    return t;
}

inline void knobGlyph(DrawList& dl, const tk::Palette& p, float cx, float cy, float pos, bool bipolar,
                      std::uint32_t arc)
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

} // namespace gui::screens::effects_detail
