// MOTION core (PR-B1B headroom split): MotionBody's lifecycle, lane list refresh and focus movement, the STEP column
// helper and the screen registration. Rendering lives in MotionScreenRender.cpp, control routing in
// MotionScreenInput.cpp, the shared geometry and class declaration in MotionScreenInternal.h.
#include "gui/screens/motion/MotionScreenInternal.h"

namespace gui::screens
{
namespace motion_detail
{
float valueAt(const ColumnSpec& spec, float y01) noexcept
{
    const float v = spec.minValue + std::clamp(y01, 0.0f, 1.0f) * (spec.maxValue - spec.minValue);
    return spec.kind == ColumnSpec::Kind::Continuous ? spec.clamp(v) : spec.clamp(std::round(v));
}

MotionBody::MotionBody(const BodyArgs& a) noexcept : host_(a.host)
{
    if (host_ != nullptr)
        track_ = host_->state().selectedTrack;
}

RectF MotionBody::bounds() const noexcept
{
    return {16, L::contentTop, 1248, L::contentH};
}

bool MotionBody::dirty(double) const
{
    return host_ != nullptr && (host_->state().playing || host_->state().activeScene() != rack_);
}

const MotionView* MotionBody::view() const noexcept
{
    return host_ != nullptr ? host_->viewAs<MotionView>("motion") : nullptr;
}

int MotionBody::buttonItem(int i) const noexcept
{
    return laneCount_ + i;
}

int MotionBody::zoomLane() const noexcept
{
    for (int i = 0; zoomSlot_ >= 0 && i < laneCount_; ++i)
        if (lanes_[static_cast<std::size_t>(i)].slot == zoomSlot_)
            return i;
    return -1;
}

int MotionBody::selectedLane() const noexcept
{
    return focus_ >= 0 && focus_ < laneCount_ ? focus_ : (laneCount_ > 0 ? std::min(lastLane_, laneCount_ - 1) : -1);
}

const MotionBody::Lane& MotionBody::lane(int i) const noexcept
{
    return lanes_[static_cast<std::size_t>(i)];
}

void MotionBody::refresh() const
{
    auto& h = *host_;
    const int activeRack = h.state().activeScene();
    if (h.state().selectedTrack != track_ || activeRack != rack_) // another track or rack: its own lanes
    {
        track_ = h.state().selectedTrack;
        rack_ = activeRack;
        top_ = 0;
        fresh_ = true;
        zoomSlot_ = -1;
    }
    const auto* v = view();
    const int viewLayer = v != nullptr ? std::clamp(v->layer, 0, kLayerCount - 1) : 0;
    if (viewLayer != layer_)
    {
        layer_ = viewLayer;
        top_ = 0;
        fresh_ = true;
        zoomSlot_ = -1;
    }
    length_ = std::clamp(v != nullptr ? v->length : MotionView{}.length, 1, kSteps);
    cursor_ = std::clamp(cursor_, 0, length_ - 1);
    if (h.state().playing && h.state().sequenceFollow && v != nullptr && v->playStep > 0)
    {
        const int bars = std::clamp((length_ + kBarSteps - 1) / kBarSteps, 1, 4);
        h.state().shownBar = std::clamp((v->playStep - 1) / kBarSteps, 0, bars - 1);
    }
    const std::uint64_t added = v != nullptr ? v->added : 0;
    const std::uint64_t mask = v != nullptr ? (v->lanes | added) : 0;
    const std::uint64_t fresh = added & ~added_; // just added (ADD PARAMETER): the selection moves to it
    added_ = added;
    const int previous = selectedLane() >= 0 ? lane(selectedLane()).slot : -1;
    const int previousCount = laneCount_;
    laneCount_ = 0;
    for (int s = 0; s < kSlots && v != nullptr; ++s)
        if ((mask >> s & 1u) != 0)
            for (const auto& ms : v->slots)
                if (ms.slot == s)
                {
                    if (const auto* spec = h.values().spec(ms.key))
                        lanes_[static_cast<std::size_t>(laneCount_++)] = {s, ms.key, ms.label, spec, ms.lockable};
                    break;
                }
    // Keep the focus on the same lane / button when lanes come and go; on entry: the first lane (or ADD).
    if (fresh_)
    {
        fresh_ = false;
        focus_ = laneCount_ > 0 ? 0 : buttonItem(0);
        lastLane_ = 0;
    }
    else if (focus_ >= previousCount && focus_ != kRecItem)
        focus_ = std::min(laneCount_ + (focus_ - previousCount), laneCount_ + kButtons - 1);
    else if (focus_ >= 0 && focus_ < previousCount && previous >= 0)
    {
        focus_ = laneCount_ > 0 ? std::min(focus_, laneCount_ - 1) : buttonItem(0);
        for (int i = 0; i < laneCount_; ++i)
            if (lane(i).slot == previous)
                focus_ = i;
    }
    for (int i = 0; fresh != 0 && i < laneCount_; ++i)
        if ((fresh >> lane(i).slot & 1u) != 0)
            focus_ = i;
    if (const int z = zoomLane(); z >= 0)
        focus_ = z; // the zoomed lane is the selected one (the strip writes it)
    else
        zoomSlot_ = -1; // its lane went (CLEAR PARAMETER, undo)
    if (focus_ >= 0 && focus_ < laneCount_)
        lastLane_ = focus_;
    if (lastLane_ >= laneCount_)
        lastLane_ = std::max(0, laneCount_ - 1);
    const int sel = selectedLane();
    if (sel >= 0)
    {
        if (sel < top_)
            top_ = sel;
        else if (sel >= top_ + kVisibleLanes)
            top_ = sel - kVisibleLanes + 1;
    }
    top_ = std::clamp(top_, 0, std::max(0, laneCount_ - kVisibleLanes));
    bindStrip(sel >= 0 ? lane(sel).key : std::string_view{});
}

void MotionBody::bindStrip(std::string_view key) const
{
    if (key == boundKey_ && bound_)
        return;
    boundKey_ = key;
    bound_ = true;
    stripIndex_ ^= 1;
    auto& strip = strips_[static_cast<std::size_t>(stripIndex_)];
    strip = {"MOTION", {"motion.step", key, "", "", "", ""}, 0};
    host_->bindStrip(&strip);
}

bool MotionBody::focusable(int f) const noexcept
{
    if (layer_ != 0)
        return f >= 0 && f < laneCount_;
    if (f == kRecItem || (f >= 0 && f < laneCount_))
        return true;
    const int b = f - laneCount_;
    return b == 0 || (b > 0 && b < kButtons && laneCount_ > 0);
}

void MotionBody::moveFocus(int d)
{
    int f = focus_;
    for (int n = 0; n < std::abs(d); ++n)
    {
        int next = f;
        do
            next += d > 0 ? 1 : -1;
        while (next >= kRecItem && next < laneCount_ + kButtons && ! focusable(next));
        if (next < kRecItem || next >= laneCount_ + kButtons)
            break;
        f = next;
    }
    focus_ = f;
    refresh();
}
} // namespace motion_detail

std::unique_ptr<Widget> makeMotionBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<motion_detail::MotionBody>(a);
}

void registerMotion(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("MotionEditor", &makeMotionBody);
    screens.add(ScreenSpec{.id = "track.motion",
                           .title = "MOTION",
                           .parent = "track.menu",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = {},
                           .bodyComponent = "MotionEditor",
                           .strip = {"MOTION", {"motion.step", "", "", "", "", ""}}});
}
} // namespace gui::screens
