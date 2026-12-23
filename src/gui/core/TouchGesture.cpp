#include "gui/core/TouchGesture.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gui::touch
{
namespace
{
constexpr float kCatchTolerance1D = 0.02f;
constexpr float kCatchTolerance2D = 0.04f;
constexpr float kSlowDeltaLpx = 2.5f;
constexpr float kSlowScale = 0.5f;
constexpr float kShiftFineScale = 0.2f;
constexpr float kShiftScrollScale = 4.0f;
constexpr float kMinSpan = 1.0f;
constexpr float kEps = 1e-4f;

constexpr std::string_view kArrowUp = "\xE2\x96\xB2";   // ▲
constexpr std::string_view kArrowDown = "\xE2\x96\xBC"; // ▼

float safeFloat(float v, float fallback = 0.0f) noexcept
{
    return std::isfinite(v) ? v : fallback;
}

bool crossedTarget(float prev, float curr, float target) noexcept
{
    const float a = prev - target;
    const float b = curr - target;
    return (a <= 0.0f && b >= 0.0f) || (a >= 0.0f && b <= 0.0f);
}

void copyTruncated(char* dst, std::size_t cap, std::string_view src) noexcept
{
    if (cap == 0)
        return;
    const std::size_t n = std::min(src.size(), cap - 1);
    if (n > 0)
        std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string_view cstrView(const char* buf, std::size_t cap) noexcept
{
    const void* nul = std::memchr(buf, '\0', cap);
    const std::size_t len = nul != nullptr ? static_cast<std::size_t>(static_cast<const char*>(nul) - buf) : cap;
    return {buf, len};
}
} // namespace

// --- TouchPickup1D ---------------------------------------------------------------------------------------------------

float TouchPickup1D::posTo01(float pos) const noexcept
{
    const float span = trackMax_ - trackMin_;
    if (std::fabs(span) < kEps)
        return currentValue01_;
    float t = (pos - trackMin_) / span;
    if (inverted_)
        t = 1.0f - t;
    return std::clamp(t, 0.0f, 1.0f);
}

float TouchPickup1D::dirSign() const noexcept
{
    const float trackSign = trackMax_ >= trackMin_ ? 1.0f : -1.0f;
    return inverted_ ? -trackSign : trackSign;
}

float TouchPickup1D::absSpan() const noexcept
{
    return std::max(kMinSpan, std::fabs(trackMax_ - trackMin_));
}

PickupResult TouchPickup1D::begin(float fingerPos, float currentValue01, float trackMinPos, float trackMaxPos,
                                  bool inverted, PickupMode mode, bool shiftHeld) noexcept
{
    const float fp = safeFloat(fingerPos);
    const float cur = std::clamp(safeFloat(currentValue01), 0.0f, 1.0f);
    trackMin_ = safeFloat(trackMinPos);
    trackMax_ = safeFloat(trackMaxPos, trackMin_ + 1.0f);
    inverted_ = inverted;
    mode_ = mode;
    startPos_ = fp;
    lastFingerPos_ = fp;
    startValue01_ = cur;
    currentValue01_ = cur;
    startPos01_ = posTo01(fp);
    lastPos01_ = startPos01_;

    if (shiftHeld)
    {
        phase_ = GesturePhase::DirectSet;
        currentValue01_ = startPos01_;
        return {phase_, true, false, false, currentValue01_};
    }

    phase_ = GesturePhase::Armed;
    return {phase_, false, false, false, currentValue01_};
}

PickupResult TouchPickup1D::move(float fingerPos, bool shiftHeld) noexcept
{
    if (phase_ == GesturePhase::Idle)
        return {GesturePhase::Idle, false, false, false, currentValue01_};

    const float fp = safeFloat(fingerPos, lastFingerPos_);
    const float pos01 = posTo01(fp);

    if (phase_ == GesturePhase::DirectSet)
    {
        lastFingerPos_ = fp;
        lastPos01_ = pos01;
        currentValue01_ = pos01;
        return {phase_, true, false, false, currentValue01_};
    }

    if (phase_ == GesturePhase::Armed)
    {
        if (std::fabs(fp - startPos_) < kDragThresholdLpx)
        {
            lastFingerPos_ = fp;
            lastPos01_ = pos01;
            return {GesturePhase::Armed, false, false, false, startValue01_};
        }

        if (shiftHeld)
        {
            phase_ = GesturePhase::DirectSet;
            lastFingerPos_ = fp;
            lastPos01_ = pos01;
            currentValue01_ = pos01;
            return {phase_, true, false, false, currentValue01_};
        }

        if (mode_ == PickupMode::Relative)
        {
            phase_ = GesturePhase::Dragging;
            const float dPos = fp - lastFingerPos_;
            const float scale = std::fabs(dPos) < kSlowDeltaLpx ? kSlowScale : 1.0f;
            const float prev = currentValue01_;
            currentValue01_ = std::clamp(startValue01_ + (dPos * dirSign() / absSpan()) * scale, 0.0f, 1.0f);
            lastFingerPos_ = fp;
            lastPos01_ = pos01;
            return {phase_, currentValue01_ != prev, false, false, currentValue01_};
        }

        phase_ = GesturePhase::Catching;
        const bool caught = std::fabs(pos01 - startValue01_) <= kCatchTolerance1D ||
                            crossedTarget(lastPos01_, pos01, startValue01_) ||
                            crossedTarget(startPos01_, pos01, startValue01_);
        lastFingerPos_ = fp;
        lastPos01_ = pos01;
        if (caught)
        {
            phase_ = GesturePhase::Dragging;
            currentValue01_ = pos01;
            return {phase_, true, true, false, currentValue01_};
        }
        return {GesturePhase::Catching, false, false, false, startValue01_};
    }

    if (phase_ == GesturePhase::Catching)
    {
        const bool caught =
            std::fabs(pos01 - startValue01_) <= kCatchTolerance1D || crossedTarget(lastPos01_, pos01, startValue01_);
        lastFingerPos_ = fp;
        lastPos01_ = pos01;
        if (caught)
        {
            phase_ = GesturePhase::Dragging;
            currentValue01_ = pos01;
            return {phase_, true, true, false, currentValue01_};
        }
        return {GesturePhase::Catching, false, false, false, startValue01_};
    }

    // GesturePhase::Dragging
    if (mode_ == PickupMode::Relative)
    {
        const float dPos = fp - lastFingerPos_;
        const float scale = shiftHeld ? kShiftFineScale : (std::fabs(dPos) < kSlowDeltaLpx ? kSlowScale : 1.0f);
        const float prev = currentValue01_;
        currentValue01_ = std::clamp(currentValue01_ + (dPos * dirSign() / absSpan()) * scale, 0.0f, 1.0f);
        lastFingerPos_ = fp;
        lastPos01_ = pos01;
        return {phase_, currentValue01_ != prev, false, false, currentValue01_};
    }

    const float prev = currentValue01_;
    currentValue01_ = pos01;
    lastFingerPos_ = fp;
    lastPos01_ = pos01;
    return {phase_, currentValue01_ != prev, false, false, currentValue01_};
}

PickupResult TouchPickup1D::end() noexcept
{
    const bool cleanTap = phase_ == GesturePhase::Armed;
    const float v = currentValue01_;
    phase_ = GesturePhase::Idle;
    return {GesturePhase::Idle, false, false, cleanTap, v};
}

void TouchPickup1D::cancel() noexcept
{
    phase_ = GesturePhase::Idle;
}

int TouchPickup1D::catchDirection() const noexcept
{
    if (phase_ != GesturePhase::Catching)
        return 0;
    if (startValue01_ > lastPos01_ + kEps)
        return 1;
    if (startValue01_ < lastPos01_ - kEps)
        return -1;
    return 0;
}

// --- TouchPickup2D ---------------------------------------------------------------------------------------------------

float TouchPickup2D::xTo01(float fx) const noexcept
{
    if (trackRect_.w < kEps)
        return curX01_;
    return std::clamp((fx - trackRect_.x) / trackRect_.w, 0.0f, 1.0f);
}

float TouchPickup2D::yTo01(float fy) const noexcept
{
    if (trackRect_.h < kEps)
        return curY01_;
    float t = (fy - trackRect_.y) / trackRect_.h;
    if (invertY_)
        t = 1.0f - t;
    return std::clamp(t, 0.0f, 1.0f);
}

Pickup2DResult TouchPickup2D::begin(float fx, float fy, float curX01, float curY01, RectF trackRect, bool invertY,
                                    PickupMode mode, bool shiftHeld) noexcept
{
    const float x = safeFloat(fx);
    const float y = safeFloat(fy);
    trackRect_ = trackRect;
    invertY_ = invertY;
    mode_ = mode;
    startFx_ = x;
    startFy_ = y;
    lastFx_ = x;
    lastFy_ = y;
    startX01_ = std::clamp(safeFloat(curX01), 0.0f, 1.0f);
    startY01_ = std::clamp(safeFloat(curY01), 0.0f, 1.0f);
    curX01_ = startX01_;
    curY01_ = startY01_;
    startPosX01_ = xTo01(x);
    startPosY01_ = yTo01(y);
    lastX01_ = startPosX01_;
    lastY01_ = startPosY01_;
    crossedX_ = false;
    crossedY_ = false;

    if (shiftHeld)
    {
        phase_ = GesturePhase::DirectSet;
        curX01_ = startPosX01_;
        curY01_ = startPosY01_;
        return {phase_, true, false, false, curX01_, curY01_};
    }

    phase_ = GesturePhase::Armed;
    return {phase_, false, false, false, curX01_, curY01_};
}

Pickup2DResult TouchPickup2D::move(float fx, float fy, bool shiftHeld) noexcept
{
    if (phase_ == GesturePhase::Idle)
        return {GesturePhase::Idle, false, false, false, curX01_, curY01_};

    const float x = safeFloat(fx, lastFx_);
    const float y = safeFloat(fy, lastFy_);
    const float x01 = xTo01(x);
    const float y01 = yTo01(y);

    if (phase_ == GesturePhase::DirectSet)
    {
        lastFx_ = x;
        lastFy_ = y;
        lastX01_ = x01;
        lastY01_ = y01;
        curX01_ = x01;
        curY01_ = y01;
        return {phase_, true, false, false, curX01_, curY01_};
    }

    if (phase_ == GesturePhase::Armed)
    {
        if (std::hypot(x - startFx_, y - startFy_) < kDragThresholdLpx)
        {
            lastFx_ = x;
            lastFy_ = y;
            lastX01_ = x01;
            lastY01_ = y01;
            return {GesturePhase::Armed, false, false, false, startX01_, startY01_};
        }

        if (shiftHeld)
        {
            phase_ = GesturePhase::DirectSet;
            lastFx_ = x;
            lastFy_ = y;
            lastX01_ = x01;
            lastY01_ = y01;
            curX01_ = x01;
            curY01_ = y01;
            return {phase_, true, false, false, curX01_, curY01_};
        }

        if (mode_ == PickupMode::Relative)
        {
            phase_ = GesturePhase::Dragging;
            const float dx = x - lastFx_;
            const float dy = y - lastFy_;
            const float scale = std::hypot(dx, dy) < kSlowDeltaLpx ? kSlowScale : 1.0f;
            const float prevX = curX01_;
            const float prevY = curY01_;
            const float spanX = std::max(kMinSpan, trackRect_.w);
            const float spanY = std::max(kMinSpan, trackRect_.h);
            curX01_ = std::clamp(startX01_ + (dx / spanX) * scale, 0.0f, 1.0f);
            curY01_ = std::clamp(startY01_ + ((invertY_ ? -dy : dy) / spanY) * scale, 0.0f, 1.0f);
            lastFx_ = x;
            lastFy_ = y;
            lastX01_ = x01;
            lastY01_ = y01;
            return {phase_, curX01_ != prevX || curY01_ != prevY, false, false, curX01_, curY01_};
        }

        phase_ = GesturePhase::Catching;
        crossedX_ = crossedTarget(lastX01_, x01, startX01_) || crossedTarget(startPosX01_, x01, startX01_);
        crossedY_ = crossedTarget(lastY01_, y01, startY01_) || crossedTarget(startPosY01_, y01, startY01_);
        const bool okX = crossedX_ || std::fabs(x01 - startX01_) <= kCatchTolerance2D;
        const bool okY = crossedY_ || std::fabs(y01 - startY01_) <= kCatchTolerance2D;
        lastFx_ = x;
        lastFy_ = y;
        lastX01_ = x01;
        lastY01_ = y01;
        if (okX && okY)
        {
            phase_ = GesturePhase::Dragging;
            curX01_ = x01;
            curY01_ = y01;
            return {phase_, true, true, false, curX01_, curY01_};
        }
        return {GesturePhase::Catching, false, false, false, startX01_, startY01_};
    }

    if (phase_ == GesturePhase::Catching)
    {
        crossedX_ = crossedX_ || crossedTarget(lastX01_, x01, startX01_);
        crossedY_ = crossedY_ || crossedTarget(lastY01_, y01, startY01_);
        const bool okX = crossedX_ || std::fabs(x01 - startX01_) <= kCatchTolerance2D;
        const bool okY = crossedY_ || std::fabs(y01 - startY01_) <= kCatchTolerance2D;
        lastFx_ = x;
        lastFy_ = y;
        lastX01_ = x01;
        lastY01_ = y01;
        if (okX && okY)
        {
            phase_ = GesturePhase::Dragging;
            curX01_ = x01;
            curY01_ = y01;
            return {phase_, true, true, false, curX01_, curY01_};
        }
        return {GesturePhase::Catching, false, false, false, startX01_, startY01_};
    }

    // GesturePhase::Dragging
    if (mode_ == PickupMode::Relative)
    {
        const float dx = x - lastFx_;
        const float dy = y - lastFy_;
        const float scale = shiftHeld ? kShiftFineScale : (std::hypot(dx, dy) < kSlowDeltaLpx ? kSlowScale : 1.0f);
        const float prevX = curX01_;
        const float prevY = curY01_;
        const float spanX = std::max(kMinSpan, trackRect_.w);
        const float spanY = std::max(kMinSpan, trackRect_.h);
        curX01_ = std::clamp(curX01_ + (dx / spanX) * scale, 0.0f, 1.0f);
        curY01_ = std::clamp(curY01_ + ((invertY_ ? -dy : dy) / spanY) * scale, 0.0f, 1.0f);
        lastFx_ = x;
        lastFy_ = y;
        lastX01_ = x01;
        lastY01_ = y01;
        return {phase_, curX01_ != prevX || curY01_ != prevY, false, false, curX01_, curY01_};
    }

    const float prevX = curX01_;
    const float prevY = curY01_;
    curX01_ = x01;
    curY01_ = y01;
    lastFx_ = x;
    lastFy_ = y;
    lastX01_ = x01;
    lastY01_ = y01;
    return {phase_, curX01_ != prevX || curY01_ != prevY, false, false, curX01_, curY01_};
}

Pickup2DResult TouchPickup2D::end() noexcept
{
    const bool cleanTap = phase_ == GesturePhase::Armed;
    const float x = curX01_;
    const float y = curY01_;
    phase_ = GesturePhase::Idle;
    return {GesturePhase::Idle, false, false, cleanTap, x, y};
}

void TouchPickup2D::cancel() noexcept
{
    phase_ = GesturePhase::Idle;
}

int TouchPickup2D::catchDirX() const noexcept
{
    if (phase_ != GesturePhase::Catching)
        return 0;
    if (startX01_ > lastX01_ + kEps)
        return 1;
    if (startX01_ < lastX01_ - kEps)
        return -1;
    return 0;
}

int TouchPickup2D::catchDirY() const noexcept
{
    if (phase_ != GesturePhase::Catching)
        return 0;
    if (startY01_ > lastY01_ + kEps)
        return 1;
    if (startY01_ < lastY01_ - kEps)
        return -1;
    return 0;
}

// --- TouchScroll -----------------------------------------------------------------------------------------------------

void TouchScroll::begin(float fingerY, float rowHeightLpx) noexcept
{
    active_ = true;
    dragging_ = false;
    startY_ = safeFloat(fingerY);
    lastY_ = startY_;
    accumPx_ = 0.0f;
    rowH_ = std::max(kMinSpan, safeFloat(rowHeightLpx, kMinHitTargetLpx));
}

TouchScroll::ScrollResult TouchScroll::move(float fingerY, bool shiftHeld) noexcept
{
    if (! active_)
        return {false, 0, false};

    const float fy = safeFloat(fingerY, lastY_);
    const float mult = shiftHeld ? kShiftScrollScale : 1.0f;
    if (! dragging_)
    {
        if (std::fabs(fy - startY_) < kScrollThresholdLpx)
            return {false, 0, false};
        dragging_ = true;
        accumPx_ += (startY_ - fy) * mult;
        lastY_ = fy;
    }
    else
    {
        accumPx_ += (lastY_ - fy) * mult;
        lastY_ = fy;
    }

    const int deltaRows = static_cast<int>(accumPx_ / rowH_);
    if (deltaRows != 0)
        accumPx_ -= static_cast<float>(deltaRows) * rowH_;
    return {true, deltaRows, false};
}

TouchScroll::ScrollResult TouchScroll::end() noexcept
{
    const bool cleanTap = active_ && ! dragging_;
    cancel();
    return {false, 0, cleanTap};
}

void TouchScroll::cancel() noexcept
{
    active_ = false;
    dragging_ = false;
    accumPx_ = 0.0f;
}

// --- TouchReorder ----------------------------------------------------------------------------------------------------

void TouchReorder::begin(float fingerX, int slotIndex, float slotPitchLpx, int slotCount) noexcept
{
    const bool valid = slotCount > 0 && slotIndex >= 0 && slotIndex < slotCount;
    active_ = valid;
    dragging_ = false;
    startX_ = safeFloat(fingerX);
    slotPitch_ = std::max(kMinSpan, safeFloat(slotPitchLpx, 1.0f));
    slotCount_ = std::max(0, slotCount);
    sourceSlot_ = valid ? slotIndex : -1;
    targetSlot_ = sourceSlot_;
}

TouchReorder::ReorderResult TouchReorder::move(float fingerX) noexcept
{
    if (! active_)
        return {false, -1, -1, false, false};

    const float dx = safeFloat(fingerX, startX_) - startX_;
    if (! dragging_)
    {
        if (std::fabs(dx) < kScrollThresholdLpx)
            return {false, sourceSlot_, targetSlot_, false, false};
        dragging_ = true;
    }

    const int delta = static_cast<int>(std::lround(dx / slotPitch_));
    targetSlot_ = std::clamp(sourceSlot_ + delta, 0, slotCount_ - 1);
    return {true, sourceSlot_, targetSlot_, false, false};
}

TouchReorder::ReorderResult TouchReorder::end() noexcept
{
    const bool wasActive = active_;
    const bool wasDrag = dragging_;
    const int src = sourceSlot_;
    const int dst = targetSlot_;
    cancel();
    return {false, src, dst, wasDrag && src >= 0 && dst >= 0 && src != dst, wasActive && ! wasDrag};
}

void TouchReorder::cancel() noexcept
{
    active_ = false;
    dragging_ = false;
    sourceSlot_ = -1;
    targetSlot_ = -1;
}

// --- TouchOverlayState & buildTouchOverlay ---------------------------------------------------------------------------

void TouchOverlayState::setText(std::string_view lbl, std::string_view val) noexcept
{
    copyTruncated(label, sizeof label, lbl);
    copyTruncated(valueText, sizeof valueText, val);
}

void buildTouchOverlay(DrawList& out, const tokens::Palette& pal, const TouchOverlayState& state,
                       const TextMeasure& measure) noexcept
{
    if (! state.active)
        return;

    const float fx = std::clamp(safeFloat(state.fingerX), 0.0f, layout::canvasW);
    const float fy = std::clamp(safeFloat(state.fingerY), 0.0f, layout::canvasH);

    // Optional crosshair clamped strictly inside targetRect.
    if (state.showCrosshair && state.targetRect.w > 0.0f && state.targetRect.h > 0.0f)
    {
        const RectF& tr = state.targetRect;
        const float cx = std::clamp(fx, tr.x, tr.right());
        const float cy = std::clamp(fy, tr.y, tr.bottom());
        const std::uint32_t guide = theme::withOpacity(pal.accent, 0.55f);
        out.fill({tr.x, cy - 0.5f, tr.w, 1.0f}, guide, 0.0f);
        out.fill({cx - 0.5f, tr.y, 1.0f, tr.h}, guide, 0.0f);
    }

    // Optional Catching ghost bar indicating the real parameter position inside targetRect.
    const bool catching = state.phase == GesturePhase::Catching;
    if (catching && state.targetRect.w > 0.0f && state.targetRect.h > 0.0f)
    {
        const RectF& tr = state.targetRect;
        const float g01 = std::clamp(safeFloat(state.ghostValue01), 0.0f, 1.0f);
        const std::uint32_t ghostCol = theme::withOpacity(pal.warn, 0.85f);
        if (tr.h >= tr.w)
        {
            const float gy = std::clamp(tr.bottom() - g01 * tr.h, tr.y + 1.5f, tr.bottom() - 1.5f);
            out.fill({tr.x, gy - 1.5f, tr.w, 3.0f}, ghostCol, 0.0f);
        }
        else
        {
            const float gx = std::clamp(tr.x + g01 * tr.w, tr.x + 1.5f, tr.right() - 1.5f);
            out.fill({gx - 1.5f, tr.y, 3.0f, tr.h}, ghostCol, 0.0f);
        }
    }

    const std::string_view lbl = cstrView(state.label, sizeof state.label);
    const std::string_view val = cstrView(state.valueText, sizeof state.valueText);
    const bool showArrow = catching && state.catchDir != 0;
    const std::string_view arrow = state.catchDir > 0 ? kArrowUp : kArrowDown;

    if (lbl.empty() && val.empty() && ! showArrow)
        return;

    const auto widthOf = [&measure](TextStyleId style, std::string_view s, float fallbackCharW) noexcept -> float
    {
        if (s.empty())
            return 0.0f;
        return measure ? measure(style, s) : fallbackCharW * static_cast<float>(s.size());
    };

    const bool twoLines = ! lbl.empty() && ! val.empty();
    const float padX = 12.0f;
    const float arrowGap = showArrow ? 6.0f : 0.0f;
    const float arrowW = showArrow ? widthOf(TextStyleId::Label, arrow, 12.0f) : 0.0f;
    const float lblW = widthOf(TextStyleId::Caption, lbl, 7.0f);
    const float valW = widthOf(TextStyleId::Label, val, 8.5f);
    const float contentW =
        twoLines ? std::max(lblW, valW + arrowGap + arrowW) : (val.empty() ? lblW : valW) + arrowGap + arrowW;
    const float pillW = std::clamp(contentW + 2.0f * padX, 64.0f, 280.0f);
    const float pillH = twoLines ? 44.0f : 32.0f;

    constexpr float kMargin = 4.0f;
    float pillX = fx - pillW * 0.5f;
    float pillY = fy - kTooltipOffsetYLpx - pillH * 0.5f;
    if (pillY < kMargin)
        pillY = fy + kTooltipOffsetYLpx - pillH * 0.5f;
    pillX = std::clamp(pillX, 0.0f, layout::canvasW - pillW);
    pillY = std::clamp(pillY, 0.0f, layout::canvasH - pillH);

    const RectF pill{pillX, pillY, pillW, pillH};
    const float rad = static_cast<float>(tokens::radiusM);
    const std::uint32_t borderCol = catching ? pal.warn : pal.accent;
    out.fill(pill, pal.surface3, rad);
    out.stroke(pill, borderCol, 1.5f, rad);

    const float cx = pill.x + pill.w * 0.5f;
    if (twoLines)
    {
        out.text(cx, pill.y + 13.0f, Align::Centre, TextStyleId::Caption, pal.text2, lbl);
        if (showArrow)
        {
            const float rowW = valW + arrowGap + arrowW;
            const float rowX = cx - rowW * 0.5f;
            out.text(rowX, pill.y + 31.0f, Align::Left, TextStyleId::Label, pal.text1, val);
            out.text(rowX + valW + arrowGap, pill.y + 31.0f, Align::Left, TextStyleId::Label, pal.warn, arrow);
        }
        else
        {
            out.text(cx, pill.y + 31.0f, Align::Centre, TextStyleId::Label, pal.text1, val);
        }
    }
    else
    {
        const std::string_view single = val.empty() ? lbl : val;
        const float singleW = val.empty() ? lblW : valW;
        const float cy = pill.y + pill.h * 0.5f;
        if (showArrow && ! single.empty())
        {
            const float rowW = singleW + arrowGap + arrowW;
            const float rowX = cx - rowW * 0.5f;
            out.text(rowX, cy, Align::Left, TextStyleId::Label, pal.text1, single);
            out.text(rowX + singleW + arrowGap, cy, Align::Left, TextStyleId::Label, pal.warn, arrow);
        }
        else if (showArrow)
        {
            out.text(cx, cy, Align::Centre, TextStyleId::Label, pal.warn, arrow);
        }
        else
        {
            out.text(cx, cy, Align::Centre, TextStyleId::Label, pal.text1, single);
        }
    }
}
} // namespace gui::touch
