#pragma once

// Shared internals of XY FX (PR-B4A headroom split, matching MotionScreenInternal.h):
// XyFxScreen.cpp holds rendering and strip readout, XyFxScreenInput.cpp holds TouchPickup2D / input routing.
#include "gui/screens/xyfx/XyFxScreen.h"

#include "base/Limits.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/ListPopup.h"
#include "viewmodel/XyFxView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace gui::screens::xyfx
{
inline constexpr StripSpec kXyStrip{"XY FX",
                                    {"xyfx.effect", "xyfx.x", "xyfx.y", "xyfx.mix", "xyfx.hold", "xyfx.output"}};
inline constexpr StripSpec kXyAdvStrip{
    "XY FX ADV", {"xyfx.xParam", "xyfx.yParam", "xyfx.release", "xyfx.option", "xyfx.tracks", "xyfx.looperSpeed"}};

namespace detail
{
namespace tk = ::gui::tokens;
namespace L = layout;

inline constexpr RectF kBody{16.0f, L::contentTop, 1248.0f, L::contentH};
inline constexpr RectF kTargetPill{960.0f, 128.0f, 280.0f, 44.0f};
static_assert(L::onGrid(kTargetPill) && L::insideTemplate(BodyTemplate::Full, kTargetPill));
inline constexpr std::array<std::string_view, base::kRacks> kRackTargetLabels{
    "RACK 01", "RACK 02", "RACK 03", "RACK 04", "RACK 05", "RACK 06", "RACK 07", "RACK 08",
    "RACK 09", "RACK 10", "RACK 11", "RACK 12", "RACK 13", "RACK 14", "RACK 15", "RACK 16"};
inline constexpr RectF kPad{32.0f, 160.0f, 560.0f, 464.0f};
inline constexpr RectF kFxPrev{624.0f, 176.0f, 56.0f, 44.0f};
inline constexpr RectF kFxNext{1184.0f, 176.0f, 56.0f, 44.0f};
inline constexpr RectF kFxName{688.0f, 176.0f, 488.0f, 44.0f};

inline constexpr int kLooperSpeedKnob = 2; // SPEED: the third looper knob

inline constexpr RectF kHoldBtn{624.0f, 252.0f, 136.0f, 48.0f};
inline constexpr RectF kLatchBtn{772.0f, 252.0f, 136.0f, 48.0f};
inline constexpr RectF kStripBtn{920.0f, 252.0f, 136.0f, 48.0f};
inline constexpr RectF kBypassBtn{1068.0f, 252.0f, 172.0f, 48.0f};

inline constexpr RectF kMixDown{624.0f, 332.0f, 56.0f, 44.0f};
inline constexpr RectF kMixUp{1184.0f, 332.0f, 56.0f, 44.0f};
inline constexpr RectF kMixBar{688.0f, 332.0f, 488.0f, 44.0f};

inline constexpr RectF kOutDown{624.0f, 408.0f, 56.0f, 44.0f};
inline constexpr RectF kOutUp{1184.0f, 408.0f, 56.0f, 44.0f};
inline constexpr RectF kOutBox{688.0f, 408.0f, 488.0f, 44.0f};

inline constexpr RectF kHint{624.0f, 484.0f, 616.0f, 100.0f};
inline constexpr RectF kPagePerform{624.0f, 592.0f, 152.0f, 48.0f};
inline constexpr RectF kPageAdvanced{788.0f, 592.0f, 152.0f, 48.0f};

inline constexpr RectF advMinus(int row) noexcept
{
    return {624.0f, 176.0f + 52.0f * static_cast<float>(row), 56.0f, 44.0f};
}
inline constexpr RectF advValue(int row) noexcept
{
    return {688.0f, 176.0f + 52.0f * static_cast<float>(row), 488.0f, 44.0f};
}
inline constexpr RectF advPlus(int row) noexcept
{
    return {1184.0f, 176.0f + 52.0f * static_cast<float>(row), 56.0f, 44.0f};
}
inline constexpr RectF trackCell(int i) noexcept
{
    return {40.0f + static_cast<float>(i & 3) * 134.0f, 168.0f + static_cast<float>(i >> 2) * 90.0f, 130.0f, 84.0f};
}
inline constexpr RectF trackMode(int i) noexcept
{
    return {40.0f + static_cast<float>(i) * 134.0f, 544.0f, 130.0f, 44.0f};
}
inline constexpr bool inside(const RectF& r, float x, float y) noexcept
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}
inline constexpr int popcount16(int v) noexcept
{
    int n = 0;
    for (int i = 0; i < base::kTracks; ++i)
        n += (v >> i) & 1;
    return n;
}
inline constexpr int resolvedTracks(int tracks) noexcept
{
    if (tracks == -1 || tracks == -2)
        return 0xffff;
    if (tracks == -3)
        return 0;
    return std::clamp(tracks, 0, 0xffff);
}
inline constexpr bool trackOn(int tracks, int track1) noexcept
{
    return ((resolvedTracks(tracks) >> (track1 - 1)) & 1) != 0;
}

int looperSpeedPct(const viewmodel::XyFxView& m) noexcept;
std::string_view tracksName(int tracks, char* buf, std::size_t n) noexcept;
std::string_view knobName(int knob, bool looper, char* buf, std::size_t n) noexcept;

class XyFxBody final : public Widget, public StripOwner
{
public:
    explicit XyFxBody(const BodyArgs& a) noexcept : host_(a.host) {}
    ~XyFxBody() override;

    RectF bounds() const noexcept override { return kBody; }
    void build(DrawList& dl, const UiContext& ctx) const override;
    bool handle(const hal::ControlEvent& e, UiContext&) override;

    const ColumnSpec* stripSpec(std::string_view key) const override;
    void stripColumn(int column0, ParamColumnModel& c) const override;
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override;

private:
    bool advanced() const { return host_ != nullptr && host_->state().sessionMemory.xyFx.advanced; }
    int optionIndex() const { return host_ != nullptr ? host_->state().sessionMemory.xyFx.optionIndex : 0; }
    void setAdvanced(bool on);
    void buildAdvanced(DrawList& dl, const tk::Palette& p, const viewmodel::XyFxView& m) const;
    static void drawTargetPill(DrawList& dl, const tk::Palette& p, int targetRack);
    void openTargetPicker(int targetRack);
    void drawPageTabs(DrawList& dl, const tk::Palette& p) const;
    static void drawTab(DrawList& dl, const tk::Palette& p, const RectF& r, std::string_view label, bool on);
    static void drawButton(DrawList& dl, const tk::Palette& p, const RectF& r, std::string_view label);
    static void drawToggle(DrawList& dl, const tk::Palette& p, const RectF& r, std::string_view label, bool on,
                           bool warn = false);
    const char* copyText(int slot, std::string_view text) const;
    void sendPadNorm(float nx, float ny, bool touchOn);
    void publishPadOverlay(float x, float y, float nx, float ny, const touch::Pickup2DResult& res,
                           const viewmodel::XyFxView& m) const;
    bool handleTap(float x, float y, const viewmodel::XyFxView& m);
    bool handleAdvTap(float x, float y, const viewmodel::XyFxView& m);

    ScreenHost* host_ = nullptr;
    touch::TouchPickup2D padPickup_{};
    bool padActive_ = false;
    bool touchSent_ = false;
    mutable std::array<std::array<char, 32>, 6> text_{};
};
} // namespace detail
} // namespace gui::screens::xyfx
