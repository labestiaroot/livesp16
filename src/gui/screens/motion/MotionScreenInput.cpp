// MOTION input (PR-B1B headroom split): MotionBody's control routing, strip columns, zoom leave guard, actions,
// value access, geometry and finger drawing. The core is in MotionScreen.cpp, rendering in MotionScreenRender.cpp,
// the shared geometry and class declaration in MotionScreenInternal.h.
#include "gui/screens/motion/MotionScreenInternal.h"

#include "gui/core/CommandIds.h"

namespace gui::screens
{
namespace motion_detail
{
bool MotionBody::handle(const hal::ControlEvent& e, UiContext&)
{
    if (host_ == nullptr)
        return false;
    refresh();
    const int zoom = zoomLane();
    if (e.kind == Kind::Press && e.control >= hal::Control::Bar1 && e.control <= hal::Control::Bar4)
    {
        const int bar0 = static_cast<int>(e.control) - static_cast<int>(hal::Control::Bar1);
        const int bars = std::clamp((length_ + kBarSteps - 1) / kBarSteps, 1, 4);
        const int clamped = std::clamp(bar0, 0, bars - 1);
        host_->state().shownBar = clamped;
        cursor_ = std::clamp(clamped * kBarSteps + (cursor_ % kBarSteps), 0, length_ - 1);
        return true;
    }
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
    {
        if (zoom >= 0)
            cursor_ = std::clamp(cursor_ + e.value, 0, length_ - 1);
        else
            moveFocus(e.value);
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        if (zoom >= 0)
            togglePoint(zoom);
        else
            activate(focus_);
        return true;
    }
    if (! touch::isTouch(e))
        return false;
    const float x = touch::x(e), y = touch::y(e);
    if (e.value == touch::kUp)
    {
        drawLane_ = -1;
        return drawing_ ? (drawing_ = false, true) : false;
    }
    if (e.value == touch::kDrag)
    {
        if (! drawing_ || drawLane_ < 0)
            return false;
        drawAt(drawLane_, x, y);
        return true;
    }
    // Down.
    for (int i = 0; i < kLayerCount; ++i)
        if (contains(layerPillRect(i), x, y))
        {
            if (layer_ != i)
            {
                top_ = 0;
                zoomSlot_ = -1;
                fresh_ = true;
                drawing_ = false;
                drawLane_ = -1;
                host_->command({cmd::kMotionSetLayer, i, 0, 0});
                refresh();
            }
            return true;
        }
    if (contains(kRecToggle, x, y))
    {
        if (layer_ != 0)
            return true;
        if (zoom < 0)
            focus_ = kRecItem;
        activate(kRecItem);
        return true;
    }
    if (laneCount_ > 1 && (contains(kLanePrev, x, y) || contains(kLaneNext, x, y)))
    {
        const int dir = contains(kLaneNext, x, y) ? 1 : -1;
        const int sel = std::max(0, selectedLane());
        const int next = (sel + dir + laneCount_) % laneCount_;
        focus_ = next;
        if (zoom >= 0)
            zoomSlot_ = lane(next).slot;
        refresh();
        return true;
    }
    for (int i = 0; i < kButtons; ++i)
        if (contains(buttonRect(i), x, y))
        {
            if (layer_ == 0)
                activate(buttonItem(i));
            return true;
        }
    if (zoom >= 0) // the zoomed lane: a touch on it draws
    {
        if (! contains(kZoomRect, x, y))
            return contains(bounds(), x, y);
        drawing_ = true;
        drawLane_ = zoom;
        lastDrawStep_ = -1;
        drawAt(zoom, x, y);
        return true;
    }
    for (int row = 0; row < kVisibleLanes && top_ + row < laneCount_; ++row)
    {
        const auto r = laneRect(row);
        if (! contains(r, x, y))
            continue;
        const int lane = top_ + row;
        focus_ = lane;
        if (x >= kPlotX)
        {
            drawing_ = true;
            drawLane_ = lane;
            lastDrawStep_ = -1;
            drawAt(lane, x, y);
        }
        return true;
    }
    return contains(bounds(), x, y);
}

const ColumnSpec* MotionBody::stripSpec(std::string_view key) const
{
    return key == "motion.step" ? &kStepColumn : nullptr;
}

void MotionBody::stripColumn(int column, ParamColumnModel& c) const
{
    if (column == 0)
    {
        stepText_.format("%d / %d", cursor_ + 1, length_);
        c.valueText = stepText_.view();
        c.value = static_cast<float>(cursor_ + 1);
        return;
    }
    if (column == 1 && selectedLane() >= 0 && c.spec != nullptr)
    {
        float v = 0;
        c.locked = lockAt(selectedLane(), cursor_, v);
        c.value = c.locked ? v : base(selectedLane());
    }
}

long long MotionBody::stripSteps(int column, const ColumnSpec&, bool) const
{
    return column == 0 ? length_ : -1; // the step cursor
}

bool MotionBody::stripTurn(int column, const ColumnSpec& spec, int detents, bool fine)
{
    refresh();
    if (column == 0)
    {
        cursor_ = std::clamp(cursor_ + detents, 0, length_ - 1);
        return true;
    }
    const int lane = selectedLane();
    if (column != 1 || lane < 0)
        return false;
    float v = 0;
    if (! lockAt(lane, cursor_, v))
        v = base(lane);
    write(lane, cursor_, spec.step(v, detents, fine));
    return true;
}

bool MotionBody::mayLeave(std::string_view target)
{
    if (! target.empty() || zoomSlot_ < 0)
        return true;
    zoomSlot_ = -1;
    drawing_ = false;
    drawLane_ = -1;
    return false;
}

void MotionBody::activate(int item)
{
    auto& h = *host_;
    if (item == kRecItem)
    {
        if (layer_ != 0)
            return;
        setTrackParam(h, "track.motionRec", track_, trackFlag(h, "track.motionRec", track_) ? 0.0f : 1.0f);
        return;
    }
    if (item >= 0 && item < laneCount_) // a push on a lane zooms it
    {
        zoomSlot_ = lane(item).slot;
        drawing_ = false;
        drawLane_ = -1;
        refresh();
        return;
    }
    if (layer_ != 0)
        return;
    const int b = item - laneCount_;
    const int sel = selectedLane();
    focus_ = item;
    switch (b)
    {
    case 0:
        addParameter();
        return;
    case 1:
        if (sel >= 0)
            h.command({"motion.clearStep", track_ - 1, lane(sel).slot, cursor_});
        return;
    case 2:
        if (sel >= 0)
        {
            h.command({"motion.clear", track_ - 1, lane(sel).slot, 0});
            h.showToast("MOTION CLEARED");
        }
        return;
    case 3:
        if (laneCount_ > 0) // the domain asks "Clear the motion of N parameter(s) on track T, this pattern?"
            h.command({"motion.confirmClearAll", track_ - 1, laneCount_, 0});
        return;
    default:
        return;
    }
}

void MotionBody::togglePoint(int i)
{
    if (! lane(i).lockable)
        return;
    float v = 0;
    if (lockAt(i, cursor_, v))
        host_->command({"motion.clearStep", track_ - 1, lane(i).slot, cursor_});
    else
        write(i, cursor_, base(i));
}

void MotionBody::addParameter()
{
    const auto* v = view();
    std::uint64_t present = 0;
    for (int i = 0; i < laneCount_; ++i)
        present |= std::uint64_t{1} << lane(i).slot;
    bool any = false;
    for (int i = 0; v != nullptr && i < static_cast<int>(v->slots.size()) && ! any; ++i)
    {
        const auto& ms = v->slots[static_cast<std::size_t>(i)];
        any = (present >> ms.slot & 1u) == 0 && host_->values().spec(ms.key) != nullptr;
    }
    if (! any)
    {
        host_->showToast("EVERY PARAMETER HAS A LANE");
        return;
    }
    host_->open("motion.addParameter"); // grouped list; the choice adds the lane (`motion.addLane`)
}

bool MotionBody::lockAt(int i, int step, float& v) const
{
    if (! lane(i).lockable)
        return false;
    return host_->values().lockOf(lane(i).key, host_->state().trackScope(), step + 1, v);
}

float MotionBody::base(int i) const
{
    return host_->values().get(lane(i).key, host_->state().trackScope());
}

void MotionBody::write(int i, int step, float value) const
{
    if (! lane(i).lockable)
    {
        host_->values().set(lane(i).key, host_->state().trackScope(), value);
        return;
    }
    host_->values().setLock(lane(i).key, host_->state().trackScope(), step + 1, value);
}

RectF MotionBody::listPlot(const RectF& r) noexcept
{
    return {kPlotX, r.y + kPlotPad, kPlotR - kPlotX, r.h - 2 * kPlotPad};
}

RectF MotionBody::zoomPlot() noexcept
{
    return {kZoomRect.x + kZoomScaleW, kZoomRect.y + 48, kZoomRect.w - kZoomScaleW - 16,
            kZoomRect.h - 48 - kZoomStepsH};
}

RectF MotionBody::plotOf(int i) const noexcept
{
    return zoomLane() == i ? zoomPlot() : listPlot(laneRect(i - top_));
}

float MotionBody::stepX(const RectF& plot, int step) const noexcept
{
    const float w = plot.w - 2 * kPlotPad;
    return plot.x + kPlotPad + w * (static_cast<float>(step) + 0.5f) / static_cast<float>(length_);
}

int MotionBody::stepAtX(const RectF& plot, float x) const noexcept
{
    const float w = plot.w - 2 * kPlotPad;
    if (w <= 0.0f || length_ <= 0 || ! std::isfinite(x))
        return 0;
    return static_cast<int>(
        std::clamp((x - plot.x - kPlotPad) / w * static_cast<float>(length_), 0.0f, static_cast<float>(length_ - 1)));
}

void MotionBody::drawAt(int i, float x, float y)
{
    if (i < 0 || i >= laneCount_ || length_ <= 0 || ! std::isfinite(x) || ! std::isfinite(y) ||
        (zoomLane() != i && (i < top_ || i >= top_ + kVisibleLanes)) || lane(i).spec == nullptr)
        return;
    const auto plot = plotOf(i);
    if (plot.h <= 0.0f)
        return;
    const float y01 = 1.0f - (y - plot.y) / plot.h;
    const int step = stepAtX(plot, x);
    const auto& spec = *lane(i).spec;
    if (! lane(i).lockable)
    {
        write(i, step, valueAt(spec, y01));
        cursor_ = lastDrawStep_ = step;
        lastDrawY_ = y01;
        return;
    }
    const bool hasPrev = lastDrawStep_ >= 0 && lastDrawStep_ < length_;
    const int from = hasPrev && lastDrawStep_ != step ? lastDrawStep_ : step;
    const int dir = step >= from ? 1 : -1;
    for (int s = from == step ? step : from + dir;; s += dir)
    {
        const float t = step == from ? 1.0f : static_cast<float>(s - from) / static_cast<float>(step - from);
        const float v = valueAt(spec, lastDrawY_ + (y01 - lastDrawY_) * (hasPrev ? t : 1.0f));
        float old = 0;
        if (! lockAt(i, s, old) || old != v) // the same value: nothing to write there
            write(i, s, v);
        if (s == step)
            break;
    }
    cursor_ = lastDrawStep_ = step;
    lastDrawY_ = y01;
}
} // namespace motion_detail
} // namespace gui::screens
