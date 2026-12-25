#include "gui/screens/lfo/LfoScreenInternal.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace gui::screens::lfo_detail
{
namespace
{
constexpr double kDoubleTapResetMs = 350.0;
} // namespace

LfoBody::~LfoBody()
{
    if (host_ != nullptr && (dragGraph_ || dragDepthSlot_ >= 0 || graphPickup_.active() || depthPickup_.active()))
        host_->clearTouchOverlay();
}

bool LfoBody::mayLeave(std::string_view)
{
    if (host_ != nullptr)
    {
        if (const auto* v = targets(); v != nullptr && v->learnActive)
        {
            const int t = host_->state().selectedTrack;
            host_->command({cmd::kLfoToggleLearn, t - 1, v->learnSlot >= 0 ? v->learnSlot : 0, 0});
        }
        if (dragGraph_ || dragDepthSlot_ >= 0 || graphPickup_.active() || depthPickup_.active())
            host_->clearTouchOverlay();
    }
    graphPickup_.cancel();
    depthPickup_.cancel();
    dragGraph_ = false;
    dragDepthSlot_ = -1;
    lastDepthTapSlot_ = -1;
    return true;
}

bool LfoBody::handle(const hal::ControlEvent& e, UiContext& ctx)
{
    if (host_ == nullptr || ! touch::isTouch(e))
        return false;
    const float x = touch::x(e);
    const float y = touch::y(e);
    const int t1 = host_->state().selectedTrack;
    const int t0 = (t1 - 1) & (base::kTracks - 1);

    if (e.value == touch::kUp)
    {
        if (dragGraph_)
        {
            dragGraph_ = false;
            graphPickup_.end();
            host_->clearTouchOverlay();
            return true;
        }
        if (dragDepthSlot_ >= 0)
        {
            const int slot = dragDepthSlot_;
            dragDepthSlot_ = -1;
            const auto res = depthPickup_.end();
            host_->clearTouchOverlay();
            if (res.wasCleanTap)
            {
                if (lastDepthTapSlot_ == slot && ctx.nowMs >= lastDepthTapMs_ &&
                    (ctx.nowMs - lastDepthTapMs_) <= kDoubleTapResetMs)
                {
                    host_->command({cmd::kLfoSetTargetDepth, t0, slot, 0});
                    char toast[48];
                    std::snprintf(toast, sizeof toast, "R%02d T%02d T%d DEPTH RESET",
                                  std::clamp(host_->state().activeScene(), 0, base::kRacks - 1) + 1, t1, slot + 1);
                    host_->showToast(toast);
                    lastDepthTapSlot_ = -1;
                    lastDepthTapMs_ = -1e9;
                }
                else
                {
                    lastDepthTapSlot_ = slot;
                    lastDepthTapMs_ = ctx.nowMs;
                }
            }
            else
            {
                lastDepthTapSlot_ = -1;
            }
            return true;
        }
        return false;
    }

    if (e.value == touch::kDrag)
    {
        if (dragGraph_)
        {
            const auto res = graphPickup_.move(x, y, host_->state().shift);
            if (res.valueChanged)
            {
                applyGraphNorm(t1, res.x01, res.y01);
                publishGraphOverlay(x, y, res.x01, res.y01, res);
            }
            else if (res.phase == touch::GesturePhase::Catching)
            {
                const float curS = std::clamp(param("lfo.speed", 21.0f) / 127.0f, 0.0f, 1.0f);
                const float curD = std::clamp(param("lfo.depth", 63.0f) / 127.0f, 0.0f, 1.0f);
                publishGraphOverlay(x, y, curS, curD, res);
            }
            return true;
        }
        if (dragDepthSlot_ >= 0)
        {
            const auto res = depthPickup_.move(x, host_->state().shift);
            if (res.valueChanged)
            {
                const int depth =
                    std::clamp(static_cast<int>(std::lround((res.value01 * 2.0f - 1.0f) * 100.0f)), -100, 100);
                host_->command({cmd::kLfoSetTargetDepth, t0, dragDepthSlot_, depth});
                publishDepthOverlay(x, y, dragDepthSlot_, depth, res);
            }
            else if (res.phase == touch::GesturePhase::Catching)
            {
                const auto* v = targets();
                const int cur = v != nullptr ? v->slots[static_cast<std::size_t>(dragDepthSlot_)].depth : 0;
                publishDepthOverlay(x, y, dragDepthSlot_, cur, res);
            }
            return true;
        }
        return false;
    }

    if (e.value != touch::kDown)
        return false;

    // 1. LFO waveform graph: TouchPickup2D (Rate in X, Depth in Y).
    if (contains(kLeftGraph, x, y))
    {
        dragGraph_ = true;
        dragDepthSlot_ = -1;
        lastDepthTapSlot_ = -1;
        const float curS = std::clamp(param("lfo.speed", 21.0f) / 127.0f, 0.0f, 1.0f);
        const float curD = std::clamp(param("lfo.depth", 63.0f) / 127.0f, 0.0f, 1.0f);
        const auto res =
            graphPickup_.begin(x, y, curS, curD, kLeftGraph, true, host_->touchPickupMode(), host_->state().shift);
        if (res.valueChanged)
        {
            applyGraphNorm(t1, res.x01, res.y01);
            publishGraphOverlay(x, y, res.x01, res.y01, res);
        }
        return true;
    }

    // 2. Touch-to-Learn button.
    if (contains(kLearnBtn, x, y))
    {
        host_->command({cmd::kLfoToggleLearn, t0, selectedSlot_, -1});
        return true;
    }

    // 3. 4 bipolar modulation target rows (T1..T4).
    const auto* v = targets();
    for (int s = 0; s < kLfoTargetSlots; ++s)
    {
        const bool active = v != nullptr && v->slots[static_cast<std::size_t>(s)].active;
        if (contains(slotBadgeRect(s), x, y))
        {
            selectedSlot_ = s;
            if (v != nullptr && v->learnActive && v->learnSlot != s)
                host_->command({cmd::kLfoToggleLearn, t0, s, 1});
            return true;
        }
        if (contains(slotDestRect(s), x, y))
        {
            selectedSlot_ = s;
            openSlotPicker(t0, s);
            return true;
        }
        if (contains(slotClearRect(s), x, y))
        {
            if (active)
                host_->command({cmd::kLfoClearTarget, t0, s, 0});
            return true;
        }
        if (contains(slotDepthBarRect(s), x, y))
        {
            selectedSlot_ = s;
            if (active)
            {
                const auto bar = slotDepthBarRect(s);
                const int cur = std::clamp(v->slots[static_cast<std::size_t>(s)].depth, -100, 100);
                const float curNorm = static_cast<float>(cur + 100) / 200.0f;
                dragDepthSlot_ = s;
                dragGraph_ = false;
                const auto res = depthPickup_.begin(x, curNorm, bar.x, bar.right(), false, host_->touchPickupMode(),
                                                    host_->state().shift);
                if (res.valueChanged)
                {
                    const int depth =
                        std::clamp(static_cast<int>(std::lround((res.value01 * 2.0f - 1.0f) * 100.0f)), -100, 100);
                    host_->command({cmd::kLfoSetTargetDepth, t0, s, depth});
                    publishDepthOverlay(x, y, s, depth, res);
                }
            }
            return true;
        }
    }
    return false;
}

bool LfoBody::railActivate(int index, const RailItemSpec&, float, float)
{
    if (host_ == nullptr)
        return false;
    switch (index)
    {
    case kRailDestination:
        host_->open("lfo.destination");
        return true;
    case kRailShape:
        host_->open("lfo.shape");
        return true;
    case kRailSetting:
        host_->open("lfo.setting");
        return true;
    default:
        return false;
    }
}

bool LfoBody::stripTurn(int column, const ColumnSpec&, int detents, bool)
{
    if (host_ == nullptr || host_->state().stepHeld > 0)
        return false;
    const int t = host_->state().selectedTrack;
    if (column == kColSpeed && sync())
    {
        const auto n = static_cast<int>(lfo::divisions(syncTable()).size());
        const int i = lfo::syncDivisionIndex(param("lfo.speed", 21), syncTable());
        setTrackParam(*host_, "lfo.speed", t, lfo::syncDivisionKnob(std::clamp(i + detents, 0, n - 1), syncTable()));
        return true;
    }
    if (column == kColDestination)
    {
        const auto* v = targets();
        if (v == nullptr || v->targets.empty())
            return true;
        const int next = std::clamp(v->current + detents, 0, static_cast<int>(v->targets.size()) - 1);
        host_->command({cmd::kLfoSetTarget, t - 1, 0, next});
        return true;
    }
    return false;
}

void LfoBody::applyGraphNorm(int track1, float speed01, float depth01)
{
    const float sp = std::clamp(speed01, 0.0f, 1.0f) * 127.0f;
    const float speedVal = sync() ? std::round(sp) : std::round(sp * 10.0f) / 10.0f;
    const float depthVal = std::round(std::clamp(depth01, 0.0f, 1.0f) * 127.0f);
    setTrackParam(*host_, "lfo.speed", track1, speedVal);
    setTrackParam(*host_, "lfo.depth", track1, depthVal);
}

void LfoBody::publishGraphOverlay(float x, float y, float speed01, float depth01,
                                  const touch::Pickup2DResult& res) const
{
    touch::TouchOverlayState ov{};
    ov.active = true;
    ov.fingerX = x;
    ov.fingerY = y;
    ov.phase = res.phase;
    ov.ghostValue01 = graphPickup_.startY01();
    const int dy = graphPickup_.catchDirY();
    ov.catchDir = dy != 0 ? dy : graphPickup_.catchDirX();
    ov.targetRect = kLeftGraph;
    ov.showCrosshair = true;
    const float speedVal = std::clamp(speed01, 0.0f, 1.0f) * 127.0f;
    const int depthVal = static_cast<int>(std::lround(std::clamp(depth01, 0.0f, 1.0f) * 127.0f));
    char val[32]{};
    if (sync())
    {
        const auto div =
            lfo::divisions(syncTable())[static_cast<std::size_t>(lfo::syncDivisionIndex(speedVal, syncTable()))];
        std::snprintf(val, sizeof val, "%.*s  D:%d", static_cast<int>(div.label.size()), div.label.data(), depthVal);
    }
    else
    {
        std::snprintf(val, sizeof val, "%.2fHz  D:%d", static_cast<double>(lfo::speedHz(speedVal)), depthVal);
    }
    char lbl[40];
    std::snprintf(lbl, sizeof lbl, "R%02d T%02d LFO", std::clamp(host_->state().activeScene(), 0, base::kRacks - 1) + 1,
                  host_->state().selectedTrack);
    ov.setText(lbl, val);
    host_->setTouchOverlay(ov);
}

void LfoBody::publishDepthOverlay(float x, float y, int slot, int depth, const touch::PickupResult& res) const
{
    touch::TouchOverlayState ov{};
    ov.active = true;
    ov.fingerX = x;
    ov.fingerY = y;
    ov.phase = res.phase;
    ov.ghostValue01 = depthPickup_.startValue01();
    ov.catchDir = depthPickup_.catchDirection();
    ov.targetRect = slotDepthBarRect(slot);
    char lbl[48]{}, val[24]{};
    const auto* v = targets();
    const int s = std::clamp(slot, 0, kLfoTargetSlots - 1);
    const std::string_view name = (v != nullptr && ! v->slots[static_cast<std::size_t>(s)].label.empty())
                                      ? v->slots[static_cast<std::size_t>(s)].label
                                      : kSlotBadges[static_cast<std::size_t>(s)];
    std::snprintf(lbl, sizeof lbl, "R%02d T%02d T%d %.*s",
                  std::clamp(host_->state().activeScene(), 0, base::kRacks - 1) + 1, host_->state().selectedTrack,
                  s + 1, static_cast<int>(name.size()), name.data());
    if (depth > 0)
        std::snprintf(val, sizeof val, "+%d%%", depth);
    else
        std::snprintf(val, sizeof val, "%d%%", depth);
    ov.setText(lbl, val);
    host_->setTouchOverlay(ov);
}

void LfoBody::openSlotPicker(int track0, int slot)
{
    const auto* v = targets();
    if (v == nullptr || v->targets.empty())
        return;
    ListRequest req;
    req.title = kSlotPopupTitles[static_cast<std::size_t>(std::clamp(slot, 0, kLfoTargetSlots - 1))];
    req.grouped = true;
    auto owned = std::make_shared<std::vector<std::pair<std::string, std::string>>>();
    owned->reserve(v->targets.size());
    req.items.reserve(v->targets.size());
    for (std::size_t i = 0; i < v->targets.size(); ++i)
    {
        const auto& tgt = v->targets[i];
        const auto& [name, group] = owned->emplace_back(tgt.name, tgt.group);
        req.items.push_back({name, group, {}, static_cast<int>(i)});
    }
    const auto& row = v->slots[static_cast<std::size_t>(slot)];
    req.current = row.active ? row.targetIndex : 0;
    ScreenHost* host = host_;
    req.onChoose = [host, track0, slot, owned](int, const ListItem& it)
    { host->command({cmd::kLfoSetTarget, track0, slot, it.value}); };
    req.onCancel = [owned]() {};
    if (host_->showPopup(std::make_unique<ListPopup>(std::move(req))) == nullptr && slot == 0)
        host_->open("lfo.destination");
}
} // namespace gui::screens::lfo_detail
