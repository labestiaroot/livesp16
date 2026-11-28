#include "ui/widgets/MagneticDragLock.h"

#include "ui/theme/Draw.h"

#include <algorithm>
#include <cmath>

namespace ui
{
namespace
{
namespace tk = ::theme::tokens;
} // namespace

RectF MagneticDragLock::expandedHitRect(RectF visual, float minSizeLpx) noexcept
{
    const float w = std::max(visual.w, minSizeLpx);
    const float h = std::max(visual.h, minSizeLpx);
    const float dx = (w - visual.w) * 0.5f;
    const float dy = (h - visual.h) * 0.5f;
    return {visual.x - dx, visual.y - dy, w, h};
}

void MagneticDragLock::reset() noexcept
{
    locked_ = false;
    lockedId_ = -1;
    axis_ = DragAxis::Vertical;
    anchorX_ = 0.0f;
    anchorY_ = 0.0f;
    lastX_ = 0.0f;
    lastY_ = 0.0f;
    spanLpx_ = 200.0f;
    valueX_ = 0.0f;
    valueY_ = 0.0f;
    lateralDriftLpx_ = 0.0f;
    fineScrub_ = false;
    releaseStreak_ = 0;
}

bool MagneticDragLock::begin(int targetId, DragAxis axis, float xLpx, float yLpx, float initialValue01, float spanLpx,
                             float initialY01) noexcept
{
    locked_ = true;
    lockedId_ = targetId;
    axis_ = axis;
    anchorX_ = xLpx;
    anchorY_ = yLpx;
    lastX_ = xLpx;
    lastY_ = yLpx;
    spanLpx_ = std::max(kMinHitLpx, spanLpx);
    valueX_ = std::clamp(initialValue01, 0.0f, 1.0f);
    valueY_ = std::clamp(initialY01, 0.0f, 1.0f);
    lateralDriftLpx_ = 0.0f;
    fineScrub_ = false;
    releaseStreak_ = 0;
    return true;
}

bool MagneticDragLock::drag(float xLpx, float yLpx, bool shiftHeld, float fineThresholdLpx) noexcept
{
    if (! locked_)
        return false;

    releaseStreak_ = 0;
    const float threshold = std::max(1.0f, fineThresholdLpx);
    const float absDx = std::fabs(xLpx - anchorX_);
    const float absDy = std::fabs(yLpx - anchorY_);

    switch (axis_)
    {
    case DragAxis::Vertical:
        lateralDriftLpx_ = absDx;
        fineScrub_ = shiftHeld || absDx > threshold;
        break;
    case DragAxis::Horizontal:
        lateralDriftLpx_ = absDy;
        fineScrub_ = shiftHeld || absDy > threshold;
        break;
    case DragAxis::XY2D:
        lateralDriftLpx_ = std::hypot(absDx, absDy);
        fineScrub_ = shiftHeld || lateralDriftLpx_ > threshold;
        break;
    }

    const float mult = fineScrub_ ? kFineScrubMultiplier : 1.0f;
    const float scale = mult / spanLpx_;

    if (axis_ == DragAxis::Vertical)
    {
        const float dy = lastY_ - yLpx;
        valueX_ = std::clamp(valueX_ + dy * scale, 0.0f, 1.0f);
    }
    else if (axis_ == DragAxis::Horizontal)
    {
        const float dx = xLpx - lastX_;
        valueX_ = std::clamp(valueX_ + dx * scale, 0.0f, 1.0f);
    }
    else
    {
        const float dx = xLpx - lastX_;
        const float dy = lastY_ - yLpx;
        valueX_ = std::clamp(valueX_ + dx * scale, 0.0f, 1.0f);
        valueY_ = std::clamp(valueY_ + dy * scale, 0.0f, 1.0f);
    }

    lastX_ = xLpx;
    lastY_ = yLpx;
    return true;
}

bool MagneticDragLock::end(float xLpx, float yLpx) noexcept
{
    if (! locked_)
        return false;
    const float delta = std::hypot(xLpx - lastX_, yLpx - lastY_);
    if (delta <= kReleaseDeadbandLpx)
    {
        // Absorbs 1 px finger lift micro-jitter on release.
        lastX_ = anchorX_;
        lastY_ = anchorY_;
    }
    locked_ = false;
    lockedId_ = -1;
    fineScrub_ = false;
    releaseStreak_ = 0;
    return true;
}

bool MagneticDragLock::sampleContact(bool contactPresent) noexcept
{
    if (! locked_)
        return false;
    if (contactPresent)
    {
        releaseStreak_ = 0;
        return false;
    }
    if (++releaseStreak_ >= kAntiBounceFrames)
    {
        locked_ = false;
        lockedId_ = -1;
        fineScrub_ = false;
        releaseStreak_ = 0;
        return true;
    }
    return false;
}

void MagneticDragLock::drawLockOverlay(DrawList& dl, const UiContext& ctx, RectF laneRect, std::uint32_t colour,
                                       bool fineScrub)
{
    const auto& p = ctx.palette;
    const std::uint32_t ring = fineScrub ? p.warn : (colour != 0 ? colour : p.accent);
    dl.stroke({laneRect.x + 1.0f, laneRect.y + 1.0f, laneRect.w - 2.0f, laneRect.h - 2.0f}, ring, 2.0f, tk::radiusS);
}

void MagneticDragLock::drawHeaderBadge(DrawList& dl, const UiContext& ctx, RectF badgeRect, std::uint32_t colour,
                                       std::string_view label, std::string_view readout, bool fineScrub)
{
    const auto& p = ctx.palette;
    const std::uint32_t accent = fineScrub ? p.warn : (colour != 0 ? colour : p.accent);
    dl.fill(badgeRect, p.surface2, tk::radiusS);
    dl.stroke(badgeRect, accent, 1.5f, tk::radiusS);
    dl.text(badgeRect.x + 12.0f, badgeRect.y + badgeRect.h * 0.5f, Align::Left, TextStyleId::Caption, accent,
            fineScrub ? std::string_view("FINE 0.25x") : std::string_view("MAG LOCK"));
    if (! label.empty())
        dl.text(badgeRect.x + badgeRect.w * 0.5f, badgeRect.y + badgeRect.h * 0.5f, Align::Centre,
                TextStyleId::BodyStrong, p.text1, label);
    if (! readout.empty())
        dl.text(badgeRect.right() - 12.0f, badgeRect.y + badgeRect.h * 0.5f, Align::Right, TextStyleId::ValueS, p.text1,
                readout);
}
} // namespace ui
