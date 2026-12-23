#include "gui/screens/xyfx/XyFxScreenInternal.h"

namespace gui::screens::xyfx::detail
{
XyFxBody::~XyFxBody()
{
    if (host_ != nullptr && (padActive_ || padPickup_.active()))
        host_->clearTouchOverlay();
}

void XyFxBody::setAdvanced(bool on)
{
    if (host_ == nullptr)
        return;
    host_->state().sessionMemory.xyFx.advanced = on;
    host_->bindStrip(on ? &kXyAdvStrip : &kXyStrip);
}

bool XyFxBody::handle(const hal::ControlEvent& e, UiContext&)
{
    if (host_ == nullptr)
        return false;
    const auto* v = host_->viewAs<viewmodel::XyFxView>("xyfx");
    viewmodel::XyFxView empty{};
    const auto& m = v != nullptr ? *v : empty;

    if (! touch::isTouch(e))
        return false;
    const float x = touch::x(e);
    const float y = touch::y(e);
    if (e.value == touch::kDown)
    {
        if (! advanced() && inside(kPad, x, y))
        {
            padActive_ = true;
            const bool holdMode = m.hold || m.latch;
            const bool directJump = host_->state().shift || ! holdMode;
            const auto res = padPickup_.begin(x, y, std::clamp(m.x, 0.0f, 1.0f), std::clamp(m.y, 0.0f, 1.0f), kPad,
                                              true, host_->touchPickupMode(), directJump);
            if (res.valueChanged)
            {
                sendPadNorm(res.x01, res.y01, true);
                publishPadOverlay(x, y, res.x01, res.y01, res, m);
            }
            return true;
        }
        return false;
    }
    if (e.value == touch::kDrag)
    {
        if (! advanced() && padActive_)
        {
            const auto res = padPickup_.move(x, y, host_->state().shift);
            if (res.valueChanged)
            {
                sendPadNorm(res.x01, res.y01, true);
                publishPadOverlay(x, y, res.x01, res.y01, res, m);
            }
            else if (res.phase == touch::GesturePhase::Catching)
            {
                publishPadOverlay(x, y, m.x, m.y, res, m);
            }
            return true;
        }
        return false;
    }
    if (e.value == touch::kUp)
    {
        if (padActive_)
        {
            padActive_ = false;
            padPickup_.end();
            host_->clearTouchOverlay();
            if (touchSent_)
            {
                touchSent_ = false;
                host_->command({"xyfx.touch", 0});
            }
            return true;
        }
        if (! inside(kBody, x, y))
            return false;
        return handleTap(x, y, m);
    }
    return false;
}

bool XyFxBody::stripTurn(int column0, const ColumnSpec&, int detents, bool)
{
    if (host_ == nullptr || detents == 0)
        return false;
    const auto* v = host_->viewAs<viewmodel::XyFxView>("xyfx");
    viewmodel::XyFxView empty{};
    const auto& m = v != nullptr ? *v : empty;
    if (! advanced())
    {
        switch (column0)
        {
        case 0:
        {
            const int count = std::max(1, m.effectCount);
            const int next = ((m.effect + detents) % count + count) % count;
            host_->command({"xyfx.effect", next});
            return true;
        }
        case 1:
            host_->command({"xyfx.x", std::clamp(static_cast<int>(std::lround(m.x * 100.0f)) + detents, 0, 100)});
            return true;
        case 2:
            host_->command({"xyfx.y", std::clamp(static_cast<int>(std::lround(m.y * 100.0f)) + detents, 0, 100)});
            return true;
        case 3:
            host_->command({"xyfx.mix", std::clamp(static_cast<int>(std::lround(m.mix * 100.0f)) + detents, 0, 100)});
            return true;
        case 4:
            host_->command({"xyfx.hold", m.hold ? 0 : 1});
            return true;
        case 5:
            host_->command({"xyfx.output", std::clamp(m.output + detents, 0, 15)});
            return true;
        default:
            return false;
        }
    }
    switch (column0)
    {
    case 0:
        host_->command({"xyfx.xParam", std::clamp(m.xParam + detents, m.axisOff, m.knobCount - 1)});
        return true;
    case 1:
        host_->command({"xyfx.yParam", std::clamp(m.yParam + detents, m.axisOff, m.knobCount - 1)});
        return true;
    case 2:
        host_->command({"xyfx.release", std::clamp(static_cast<int>(std::lround(m.release)) + detents * 10, 0,
                                                   static_cast<int>(m.releaseMax))});
        return true;
    case 3:
        host_->command({"xyfx.option", std::clamp(m.option + detents, 0, 127), optionIndex()});
        return true;
    case 4:
        host_->command({"xyfx.tracks", std::clamp(resolvedTracks(m.tracks) + detents, 0, 0xffff)});
        return true;
    case 5:
        host_->command({"xyfx.looperSpeed", std::clamp(looperSpeedPct(m) + detents, 0, 100)});
        return true;
    default:
        return false;
    }
}

void XyFxBody::openTargetPicker(int targetRack)
{
    ListRequest req;
    req.title = "XY FX TARGET";
    req.items.reserve(static_cast<std::size_t>(base::kRacks + 1));
    req.items.push_back({"MASTER", {}, {}, -1});
    for (int r = 0; r < base::kRacks; ++r)
        req.items.push_back({kRackTargetLabels[static_cast<std::size_t>(r)], {}, {}, r});
    req.current = std::clamp(targetRack + 1, 0, base::kRacks);
    ScreenHost* host = host_;
    req.onChoose = [host](int, const ListItem& it) { host->command({cmd::kXyFxSetTargetRack, it.value, 0, 0}); };
    host_->showPopup(std::make_unique<ListPopup>(std::move(req)));
}

void XyFxBody::sendPadNorm(float nx, float ny, bool touchOn)
{
    const int xi = static_cast<int>(std::lround(std::clamp(nx, 0.0f, 1.0f) * 100.0f));
    const int yi = static_cast<int>(std::lround(std::clamp(ny, 0.0f, 1.0f) * 100.0f));
    host_->command({"xyfx.x", xi});
    host_->command({"xyfx.y", yi});
    if (touchOn && ! touchSent_)
    {
        host_->command({"xyfx.touch", 1});
        touchSent_ = true;
    }
}

void XyFxBody::publishPadOverlay(float x, float y, float nx, float ny, const touch::Pickup2DResult& res,
                                 const viewmodel::XyFxView& m) const
{
    touch::TouchOverlayState ov{};
    ov.active = true;
    ov.fingerX = x;
    ov.fingerY = y;
    ov.phase = res.phase;
    ov.ghostValue01 = padPickup_.startY01();
    const int dy = padPickup_.catchDirY();
    ov.catchDir = dy != 0 ? dy : padPickup_.catchDirX();
    ov.targetRect = kPad;
    ov.showCrosshair = true;
    char val[32]{};
    std::snprintf(val, sizeof val, "X:%d%%  Y:%d%%", static_cast<int>(std::lround(std::clamp(nx, 0.0f, 1.0f) * 100.0f)),
                  static_cast<int>(std::lround(std::clamp(ny, 0.0f, 1.0f) * 100.0f)));
    ov.setText(m.effectName.empty() ? std::string_view("XY FX") : m.effectName, val);
    host_->setTouchOverlay(ov);
}

bool XyFxBody::handleTap(float x, float y, const viewmodel::XyFxView& m)
{
    if (inside(kTargetPill, x, y))
    {
        openTargetPicker(m.targetRack);
        return true;
    }
    if (inside(kPagePerform, x, y) || inside(kPageAdvanced, x, y))
    {
        setAdvanced(inside(kPageAdvanced, x, y));
        return true;
    }
    if (advanced())
        return handleAdvTap(x, y, m);
    if (inside(kFxPrev, x, y) || inside(kFxNext, x, y))
    {
        const int count = std::max(1, m.effectCount);
        const int delta = inside(kFxNext, x, y) ? 1 : -1;
        host_->command({"xyfx.effect", (m.effect + delta + count) % count});
        return true;
    }
    struct ToggleHit
    {
        RectF rect;
        std::string_view id;
        bool cur;
    };
    const std::array<ToggleHit, 4> toggles{{
        {kHoldBtn, "xyfx.hold", m.hold},
        {kLatchBtn, "xyfx.latch", m.latch},
        {kStripBtn, "xyfx.strip", m.strip},
        {kBypassBtn, "xyfx.bypass", m.bypass},
    }};
    for (const auto& t : toggles)
        if (inside(t.rect, x, y))
        {
            host_->command({t.id, t.cur ? 0 : 1});
            return true;
        }
    if (inside(kMixDown, x, y) || inside(kMixUp, x, y))
    {
        const int delta = inside(kMixUp, x, y) ? 5 : -5;
        host_->command({"xyfx.mix", std::clamp(static_cast<int>(std::lround(m.mix * 100.0f)) + delta, 0, 100)});
        return true;
    }
    if (inside(kOutDown, x, y) || inside(kOutUp, x, y))
    {
        host_->command({"xyfx.output", std::clamp(m.output + (inside(kOutUp, x, y) ? 1 : -1), 0, 15)});
        return true;
    }
    if (inside(kPad, x, y))
    {
        if (! m.hold && ! m.latch)
        {
            const float nx = std::clamp((x - kPad.x) / kPad.w, 0.0f, 1.0f);
            const float ny = std::clamp(1.0f - (y - kPad.y) / kPad.h, 0.0f, 1.0f);
            sendPadNorm(nx, ny, true);
            host_->command({"xyfx.touch", 0});
            touchSent_ = false;
        }
        return true;
    }
    return false;
}

bool XyFxBody::handleAdvTap(float x, float y, const viewmodel::XyFxView& m)
{
    for (int t = 0; t < base::kTracks; ++t)
        if (inside(trackCell(t), x, y))
        {
            host_->command({"xyfx.tracks", resolvedTracks(m.tracks) ^ (1 << t)});
            return true;
        }
    static constexpr std::array<int, 4> kModeValues{-1, 0xffff, -2, -3};
    for (int i = 0; i < 4; ++i)
        if (inside(trackMode(i), x, y))
        {
            host_->command({"xyfx.tracks", kModeValues[static_cast<std::size_t>(i)]});
            return true;
        }
    for (int row = 0; row < 8; ++row)
    {
        const bool minus = inside(advMinus(row), x, y);
        const bool plus = inside(advPlus(row), x, y);
        const bool value = inside(advValue(row), x, y);
        if (! minus && ! plus && ! value)
            continue;
        const int step = minus ? -1 : 1;
        switch (row)
        {
        case 0:
            host_->command({"xyfx.xParam", std::clamp(m.xParam + step, m.axisOff, m.knobCount - 1)});
            break;
        case 1:
            host_->command({"xyfx.yParam", std::clamp(m.yParam + step, m.axisOff, m.knobCount - 1)});
            break;
        case 2:
            host_->command({"xyfx.release", std::clamp(static_cast<int>(std::lround(m.release)) + step * 10, 0,
                                                       static_cast<int>(m.releaseMax))});
            break;
        case 3:
            if (value && m.optionCount > 1)
            {
                const int next = (m.optionIndex + 1) % m.optionCount;
                host_->state().sessionMemory.xyFx.optionIndex = next;
                host_->command({"xyfx.option", m.optionValues[static_cast<std::size_t>(next)], next});
            }
            else
                host_->command({"xyfx.option", std::clamp(m.option + step, 0, 127), m.optionIndex});
            break;
        case 4:
            host_->command({"xyfx.reverse", m.reverse ? 0 : 1});
            break;
        case 5:
            host_->command({"xyfx.limiter", m.limiter ? 0 : 1});
            break;
        case 6:
            host_->command({"xyfx.tracks", std::clamp(resolvedTracks(m.tracks) + step, 0, 0xffff)});
            break;
        case 7:
            host_->command({"xyfx.looperSpeed", std::clamp(looperSpeedPct(m) + step, 0, 100)});
            break;
        default:
            break;
        }
        return true;
    }
    return false;
}
} // namespace gui::screens::xyfx::detail
