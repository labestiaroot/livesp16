#pragma once

// Shared internals of LFO (PR-B4A headroom split, matching MotionScreenInternal.h):
// LfoScreen.cpp holds rendering, rail draw and strip readout; LfoScreenInput.cpp holds TouchPickup2D/1D input routing.
#include "gui/screens/lfo/LfoView.h"

#include "gui/core/CommandIds.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/LfoGraph.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/Toggle.h"

#include "params/Display.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace gui::screens::lfo_detail
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace lfo = ::params::display::lfo;

inline constexpr int kRailDestination = 0, kRailShape = 1, kRailSetting = 2;
inline constexpr int kColSpeed = 0, kColDestination = 3;
inline constexpr int kModeFree = 0, kModeOneShot = 2;

// PR-D2 D-12/D-13 + PR-B3D 2-panel modal geometry (strict 4 lpx grid, tap targets >= 44 lpx).
inline constexpr RectF kModalInner{104, 188, 1072, 464};
inline constexpr RectF kLeftGraph{280, 188, 432, 344};
inline constexpr RectF kLeftSummary{280, 540, 432, 112};
inline constexpr RectF kRightHeader{724, 188, 452, 48};
inline constexpr RectF kLearnBtn{1028, 188, 148, 44};

inline constexpr RectF modalRailItem(int index) noexcept
{
    return {104.0f, 188.0f + 120.0f * static_cast<float>(index), 160.0f, 104.0f};
}
inline constexpr RectF slotRowRect(int slot) noexcept
{
    return {724.0f, 244.0f + 104.0f * static_cast<float>(slot), 452.0f, 96.0f};
}
inline constexpr RectF slotBadgeRect(int slot) noexcept
{
    return {724.0f, 244.0f + 104.0f * static_cast<float>(slot), 44.0f, 44.0f};
}
inline constexpr RectF slotDestRect(int slot) noexcept
{
    return {772.0f, 244.0f + 104.0f * static_cast<float>(slot), 356.0f, 44.0f};
}
inline constexpr RectF slotClearRect(int slot) noexcept
{
    return {1132.0f, 244.0f + 104.0f * static_cast<float>(slot), 44.0f, 44.0f};
}
inline constexpr RectF slotDepthBarRect(int slot) noexcept
{
    return {724.0f, 292.0f + 104.0f * static_cast<float>(slot), 376.0f, 44.0f};
}
inline constexpr RectF slotDepthValRect(int slot) noexcept
{
    return {1104.0f, 292.0f + 104.0f * static_cast<float>(slot), 72.0f, 44.0f};
}

static_assert(L::onGrid(kModalInner) && L::onGrid(kLeftGraph) && L::onGrid(kLeftSummary) && L::onGrid(kRightHeader) &&
              L::onGrid(kLearnBtn) && L::onGrid(modalRailItem(0)) && L::onGrid(modalRailItem(3)));
static_assert(L::onGrid(slotRowRect(0)) && L::onGrid(slotRowRect(3)) && L::onGrid(slotBadgeRect(0)) &&
              L::onGrid(slotDestRect(0)) && L::onGrid(slotClearRect(0)) && L::onGrid(slotDepthBarRect(0)) &&
              L::onGrid(slotDepthValRect(0)));
static_assert(L::inside(kModalInner, slotRowRect(3)) && L::inside(kModalInner, slotClearRect(0)) &&
              L::inside(kModalInner, slotDepthValRect(0)));

inline constexpr std::array<std::string_view, kLfoTargetSlots> kSlotBadges{"T1", "T2", "T3", "T4"};
inline constexpr std::array<std::string_view, kLfoTargetSlots> kSlotPopupTitles{"LFO T1 TARGET", "LFO T2 TARGET",
                                                                                "LFO T3 TARGET", "LFO T4 TARGET"};
inline constexpr std::array<std::string_view, 8> kShapeLabels{"SINE",   "TRIANGLE", "SAW UP",    "SAW",
                                                              "SQUARE", "RANDOM",   "PULSE 25%", "PULSE 12%"};
inline constexpr std::array<std::string_view, 3> kModeLabels{"FREE", "TRIGGER", "ONE SHOT"};

inline int formatDestination(const void*, float v, char* buf, int n) noexcept
{
    if (v < 0.0f)
        return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "NONE");
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%d", static_cast<int>(v + 0.5f));
}

inline const ColumnSpec kDestinationColumn = []
{
    ColumnSpec c;
    c.label = "DESTINATION";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1;
    c.maxValue = 2047;
    c.format = &formatDestination;
    return c;
}();

class LfoBody final : public Widget, public RailOwner, public StripOwner, public LeaveGuard
{
public:
    explicit LfoBody(const BodyArgs& a) noexcept : host_(a.host) { graph_.setBounds(kLeftGraph); }
    ~LfoBody() override;
    RectF bounds() const noexcept override { return kModalInner; }

    void build(DrawList& dl, const UiContext& ctx) const override;
    bool dirty(double) const override
    {
        return graph_.liveOn() || (host_ != nullptr && static_cast<int>(host_->state().trackScope()) != lastScope_);
    }
    bool mayLeave(std::string_view) override;
    bool handle(const hal::ControlEvent& e, UiContext& ctx) override;

    void railState(int index, const RailItemSpec&, RailItemState& st) const override;
    bool railRect(int index, const RailItemSpec&, RectF& rect) const override;
    bool railDraw(int index, const RailItemSpec& item, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override;
    bool railActivate(int index, const RailItemSpec&, float, float) override;

    const ColumnSpec* stripSpec(std::string_view key) const override;
    void stripColumn(int column, ParamColumnModel& c) const override;
    bool stripTurn(int column, const ColumnSpec&, int detents, bool) override;

private:
    const LfoTargetsView* targets() const { return host_->viewAs<LfoTargetsView>("lfo.targets"); }
    float param(std::string_view key, float fallback) const
    {
        return trackParam(*host_, key, host_->state().selectedTrack, fallback);
    }
    bool sync() const { return param("lfo.sync", 0) >= 0.5f; }
    lfo::SyncTable syncTable() const
    {
        return param("lfo.syncTable", 0) >= 0.5f ? lfo::SyncTable::Musical : lfo::SyncTable::Steps;
    }
    bool hasAnyDestination() const;
    std::string_view destinationName() const;
    bool stale() const;
    double bpm() const { return std::max(20.0, std::strtod(host_->state().bpm.text, nullptr)); }

    void applyGraphNorm(int track1, float speed01, float depth01);
    void publishGraphOverlay(float x, float y, float speed01, float depth01, const touch::Pickup2DResult& res) const;
    void publishDepthOverlay(float x, float y, int slot, int depth, const touch::PickupResult& res) const;
    void openSlotPicker(int track0, int slot);
    void drawSummary(DrawList& dl, const UiContext& ctx) const;
    void drawMatrix(DrawList& dl, const UiContext& ctx) const;
    static LfoView viewOf(float speed, float depth, float phase, int shape, bool syncOn, int randomStart, int mode,
                          lfo::SyncTable table);
    void update(double nowMs) const;
    void live(double nowMs, const LfoView& v, bool syncOn, float speed, int mode) const;

    ScreenHost* host_;
    mutable LfoGraph graph_{};
    mutable bool focusSet_ = false, wasPlaying_ = false;
    mutable double anchorMs_ = 0, lastHit_ = -1e9;
    mutable int lastScope_ = -1;
    touch::TouchPickup2D graphPickup_{};
    touch::TouchPickup1D depthPickup_{};
    bool dragGraph_ = false;
    int selectedSlot_ = 0;
    int dragDepthSlot_ = -1;
    int lastDepthTapSlot_ = -1;
    double lastDepthTapMs_ = -1e9;
};
} // namespace gui::screens::lfo_detail
