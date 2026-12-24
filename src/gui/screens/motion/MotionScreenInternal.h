#pragma once

// Shared internals of MOTION (PR-B1B headroom split, the PR-F4 pattern of DeviceMatrixScreen / SceneManagerScreen):
// MotionScreen.cpp holds the MotionBody core, MotionScreenRender.cpp the drawing, MotionScreenInput.cpp the control
// routing. One widget, unchanged pixels and behaviour.
//
// MOTION (TRACK MENU › MOTION bar; v1 ui/screens/motion): the recorded motion of the selected track in the current
// pattern, one lane per parameter that holds motion (a lock on at least one step), drawn as the value the track plays
// on each step joined by straight lines — locked steps as dots in the track colour, unlocked steps on the track's own
// value (dim). Template full, context bar trackContext.
//   - Header: MOTION RECORD (track.motionRec, red when enabled), the scene / pattern / length.
//   - Lanes (5 visible, the list scrolls with the selection): a touch on a lane's graph selects it and draws — every
//     step the finger crosses gets the value at the finger's height (ParamSource::setLock); a touch on the name
//     selects the lane only. The rotary walks lanes and buttons; a push on a lane zooms it.
//   - Zoom (only from the rotary push; a touch never zooms): the lane fills the body under the header, with its value
//     scale and step numbers. The rotary moves the cursor step, a push adds the cursor step's point (the value the
//     track plays there) or removes it when it is there, a touch draws. BACK returns to the lanes (LeaveGuard); the
//     zoom also ends when the lane goes (CLEAR, undo) or the track changes.
//   - Knob strip: STEP moves the cursor along the pattern, the lane's parameter writes the cursor step's value.
//   - ADD PARAMETER: popup `motion.addParameter` (the lockable parameters without a lane); CLEAR STEP removes the
//     cursor step's point, CLEAR PARAMETER the lane, CLEAR ALL (asks, the domain's message) every lane. Commands in
//     motion/Commands.md; the lanes come from the "motion" view (MotionView.h).

#include "gui/screens/motion/MotionView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/Toggle.h"

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace gui::screens
{
namespace motion_detail
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kSlots = 64; // lint-ok: the lock slot bits of MotionView (std::uint64_t), not a track count
constexpr int kSteps = base::kStepsPerPattern;
constexpr int kVisibleLanes = 5;
constexpr int kBeatSteps = 4, kBarSteps = base::kStepsPerPattern / 4;
// PR-D2 D-11/D-14 + PR-B3D Two-Layer: compact 40 lpx top toolbar (y=128..168) with Badge | TRK/RCK/SND pills |
// passive BAR x/y | lane selector | ADD PARAM, CLEAR, REC; lanes fill y=176..656 (480 lpx).
constexpr float kBarY = L::contentTop; // 128
constexpr float kBarH = 40.0f;
constexpr RectF kTrackBadge{16, kBarY, 84, kBarH};
constexpr int kLayerCount = 3;
constexpr std::array<std::string_view, kLayerCount> kLayerLabels{"TRK", "RCK", "SND"};
constexpr RectF layerPillRect(int i) noexcept
{
    return {108.0f + 56.0f * static_cast<float>(std::clamp(i, 0, kLayerCount - 1)), kBarY, 52.0f, kBarH};
}
constexpr RectF kBarReadout{280, kBarY, 96, kBarH};
constexpr RectF kLanePrev{384, kBarY, 40, kBarH};
constexpr RectF kLaneInfo{428, kBarY, 116, kBarH};
constexpr RectF kLaneNext{548, kBarY, 40, kBarH};
constexpr RectF kRecToggle{1124, kBarY, 140, kBarH};
constexpr int kButtons = 4;
constexpr std::string_view kButtonLabels[kButtons] = {"ADD PARAM", "CLR STEP", "CLEAR", "CLR ALL"};
constexpr RectF kButtonRects[kButtons] = {
    {596, kBarY, 140, kBarH}, {744, kBarY, 128, kBarH}, {880, kBarY, 112, kBarH}, {1000, kBarY, 116, kBarH}};
constexpr RectF buttonRect(int i) noexcept
{
    return kButtonRects[std::clamp(i, 0, kButtons - 1)];
}
constexpr float kLaneY = 176.0f, kLaneGap = 0.0f, kLaneH = 96.0f;
constexpr float kNameX = 32, kPlotX = 264, kPlotR = 1248, kPlotPad = 8;
constexpr RectF laneRect(int row) noexcept
{
    return {16, kLaneY + (kLaneH + kLaneGap) * static_cast<float>(row), 1248, kLaneH - 4};
}
constexpr RectF kZoomRect{16, kLaneY, 1248, L::contentBottom - kLaneY};
constexpr float kZoomScaleW = 120, kZoomStepsH = 32;
static_assert(L::onGrid(kTrackBadge) && L::onGrid(layerPillRect(0)) && L::onGrid(layerPillRect(2)) &&
              L::onGrid(kBarReadout) && L::onGrid(kLanePrev) && L::onGrid(kLaneInfo) && L::onGrid(kLaneNext) &&
              L::onGrid(kRecToggle));
static_assert(L::onGrid(buttonRect(0)) && L::onGrid(buttonRect(3)) && L::onGrid(laneRect(0)) &&
              L::onGrid(laneRect(kVisibleLanes - 1)) && L::onGrid(kZoomRect));
static_assert(L::insideTemplate(BodyTemplate::Full, kZoomRect) && L::insideTemplate(BodyTemplate::Full, kRecToggle) &&
              L::insideTemplate(BodyTemplate::Full, layerPillRect(0)) &&
              L::insideTemplate(BodyTemplate::Full, layerPillRect(2)));

// The STEP column (v1's UI-only motion.step: never saved, never sent; the page handles its turns).
inline const ColumnSpec kStepColumn = []
{
    ColumnSpec c;
    c.label = "STEP";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = 1;
    c.maxValue = base::kStepsPerPattern;
    return c;
}();

// The value `spec` takes at height `y01` (0 = bottom, 1 = top) of a lane: clamped, integral for integer and enum kinds
// (v1 motion::valueAt).
float valueAt(const ColumnSpec& spec, float y01) noexcept;

class MotionBody final : public Widget, public StripOwner, public LeaveGuard
{
public:
    explicit MotionBody(const BodyArgs& a) noexcept;
    RectF bounds() const noexcept override;
    void build(DrawList& dl, const UiContext& ctx) const override;
    bool dirty(double) const override;
    bool handle(const hal::ControlEvent& e, UiContext&) override;

    // ---- knob strip: STEP | the selected lane's parameter ----
    const ColumnSpec* stripSpec(std::string_view key) const override;
    void stripColumn(int column, ParamColumnModel& c) const override;
    long long stripSteps(int column, const ColumnSpec&, bool) const override;
    bool stripTurn(int column, const ColumnSpec& spec, int detents, bool fine) override;

    // ---- LeaveGuard: BACK on the zoomed lane returns to the lanes (HOME and the other screens leave) ----
    bool mayLeave(std::string_view target) override;

private:
    struct Lane
    {
        int slot = 0;
        std::string_view key{};
        std::string_view label{};
        const ColumnSpec* spec = nullptr;
        bool lockable = true;
    };
    static constexpr int kRecItem = -1;

    const MotionView* view() const noexcept;
    int buttonItem(int i) const noexcept;
    // The zoomed lane (its index now), -1 on the lanes.
    int zoomLane() const noexcept;
    int selectedLane() const noexcept;
    const Lane& lane(int i) const noexcept;

    // Lanes (recorded slots + added ones), the pattern length, the strip binding; also keeps the focus valid.
    void refresh() const;
    void bindStrip(std::string_view key) const;

    // MOTION RECORD, the lanes, then the buttons (only ADD PARAMETER while there is no lane).
    bool focusable(int f) const noexcept;
    void moveFocus(int d);
    void activate(int item);
    // The cursor step's point on / off (a push on the zoomed lane).
    void togglePoint(int i);
    void addParameter();

    // ---- values ----
    bool lockAt(int i, int step, float& v) const;
    float base(int i) const;
    void write(int i, int step, float value) const;

    // ---- geometry ----
    // A lane's plot in the list (right of its name), the zoomed lane's plot (between the value scale and the step
    // numbers), and the plot the finger draws on.
    static RectF listPlot(const RectF& r) noexcept;
    static RectF zoomPlot() noexcept;
    RectF plotOf(int i) const noexcept;
    float stepX(const RectF& plot, int step) const noexcept;
    int stepAtX(const RectF& plot, float x) const noexcept;

    // ---- drawing (finger) ----
    // The finger at (x, y) on a lane: that step gets the value at the finger's height, and the steps a fast swipe
    // jumped over since the last point get the values on the straight line between the two.
    void drawAt(int i, float x, float y);
    float stepNorm(int i, int step) const;
    void beginLaneTouch(int i, float x, float y);
    void publishMotionOverlay(int i, int step, float x, float y, float val, const touch::PickupResult& res) const;

    void drawLane(DrawList& dl, const UiContext& ctx, int row, int i, std::uint32_t colour) const;
    // The zoomed lane: name and cursor value above, the value scale left, the step numbers below the plot.
    void drawZoom(DrawList& dl, const UiContext& ctx, int i, std::uint32_t colour) const;
    // "n: value" (zoomed: "STEP n: value") of the cursor step: its point's value, else the track's own (returns whether
    // the step has a point).
    bool cursorText(int i, FixedText<40>& text, bool zoomed) const;
    // A lane's plot: bar lines (zoomed: beat lines and a value grid too), the cursor column, the track's own value
    // and the motion.
    void drawPlot(DrawList& dl, const UiContext& ctx, const RectF& plot, int i, std::uint32_t colour, bool cursor,
                  bool zoom) const;
    // The playhead over `plot`'s steps, from y0 down h (the list: across the visible lanes).
    void drawPlayhead(DrawList& dl, const UiContext& ctx, const RectF& plot, float y0, float h) const;
    // A straight line from (xa, ya) to (xb, yb), t lpx thick: one fill when flat, else one column per 2 lpx of rise
    // (bounded by the width), so a slope costs a few fills, not one per pixel.
    static void segment(DrawList& dl, float xa, float ya, float xb, float yb, std::uint32_t c, float t);

    ScreenHost* host_;
    mutable int rack_ = -1;
    mutable int track_ = 1, layer_ = 0, length_ = MotionView{}.length, cursor_ = 0, focus_ = 0, lastLane_ = 0, top_ = 0;
    mutable int laneCount_ = 0, stripIndex_ = 0, zoomSlot_ = -1; // zoomSlot_: zoomed lane's lock slot, -1 on the lanes
    mutable bool fresh_ = true, bound_ = false;
    mutable std::array<Lane, kSlots> lanes_{};
    mutable std::uint64_t added_ = 0; // the view's added lanes seen last
    mutable std::string_view boundKey_{};
    mutable std::array<StripSpec, 2> strips_{};
    touch::TouchPickup1D lanePickup_{};
    RectF drawPlot_{};
    bool drawing_ = false;
    int drawLane_ = -1, drawStep_ = -1, lastDrawStep_ = -1;
    float lastDrawY_ = 0;
    mutable FixedText<24> header_{}, scroll_{}, stepText_{};
    mutable FixedText<64> info_{};
    mutable std::array<FixedText<40>, kVisibleLanes> valueText_{};
    mutable std::array<FixedText<24>, 3> scaleText_{};
    mutable std::array<FixedText<4>, kSteps> stepNumbers_{};
};
} // namespace motion_detail
} // namespace gui::screens
