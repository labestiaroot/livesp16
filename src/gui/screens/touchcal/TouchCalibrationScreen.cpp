// TOUCH PANEL CALIBRATION (the stock UTILITY row; v1 dropped it, so there is no v1 screen to follow: a plain page in
// the v2 frame). Template Full, context bar menu, breadcrumb HOME › UTILITY › TOUCH PANEL CALIBRATION. The body shows
// one cross at a time (TouchCalibrationView.h kTargets) and "Touch the centre of the cross (n of 3)"; each touch on
// the body records the point for the cross shown. After the third the screen sends the points and touch.calibrate
// (Commands.md) and says whether the new calibration is in; a touch after that starts another round.
#include "gui/screens/touchcal/TouchCalibrationView.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"

#include <cstdio>

namespace gui::screens
{
namespace touchcal
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;

constexpr float kArm = 28; // half a cross, lpx

class TouchCalibrationBody final : public Widget
{
public:
    explicit TouchCalibrationBody(const BodyArgs& a) noexcept : host_(a.host) {}
    RectF bounds() const noexcept override { return L::body; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        dl.fill(L::body, p.bg);
        const float cx = L::canvasW / 2, ty = L::bodyY + 172;
        if (result_ == Result::Pending)
        {
            const auto& t = kTargets[static_cast<std::size_t>(step_)];
            const float x = static_cast<float>(t.x) * touch::kToCanvas, y = static_cast<float>(t.y) * touch::kToCanvas;
            draw::hline(dl, x - kArm, x + kArm, y, p.accent);
            draw::vline(dl, x, y - kArm, y + kArm, p.accent);
            dl.stroke({x - 10, y - 10, 20, 20}, p.accent, 2, 10);
            char buf[64];
            std::snprintf(buf, sizeof buf, "Touch the centre of the cross (%d of 3)", step_ + 1);
            dl.text(cx, ty, Align::Centre, TextStyleId::Title, p.text1, buf);
            dl.text(cx, ty + 40, Align::Centre, TextStyleId::Body, p.text2,
                    "Use a fingertip or a stylus, and touch each cross once.");
            return;
        }
        const bool ok = result_ == Result::Done;
        dl.text(cx, ty, Align::Centre, TextStyleId::Title, ok ? p.text1 : p.warn,
                ok ? "Calibration saved" : "Not calibrated");
        dl.text(cx, ty + 40, Align::Centre, TextStyleId::Body, p.text2,
                ok ? "Touch the screen to calibrate again, or go back."
                   : "The touches were too far from the crosses. Touch the screen to try again.");
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (x < L::body.x || x >= L::body.right() || y < L::body.y || y >= L::body.bottom())
            return false;
        if (result_ != Result::Pending)
        {
            result_ = Result::Pending; // another round
            step_ = 0;
            return true;
        }
        touched_[static_cast<std::size_t>(step_)] = {e.x, e.y};
        if (++step_ < 3)
            return true;
        bool ok = host_ != nullptr;
        for (int i = 0; ok && i < 3; ++i)
            ok = host_->command({"touch.calibrationPoint", i, touched_[static_cast<std::size_t>(i)].x,
                                 touched_[static_cast<std::size_t>(i)].y});
        ok = ok && host_->command({"touch.calibrate"});
        result_ = ok ? Result::Done : Result::Failed;
        step_ = 0;
        return true;
    }

private:
    enum class Result
    {
        Pending,
        Done,
        Failed,
    };
    ScreenHost* host_;
    int step_ = 0;
    std::array<Target, 3> touched_ {};
    Result result_ = Result::Pending;
};

std::unique_ptr<Widget> makeTouchCalibration(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<TouchCalibrationBody>(a);
}
} // namespace
} // namespace touchcal

void registerTouchCalibration(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TouchCalibration", &touchcal::makeTouchCalibration);
    screens.add(ScreenSpec {.id = "utility.touchCalibration",
                            .title = "TOUCH PANEL CALIBRATION",
                            .parent = "utility.display",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "TouchCalibration",
                            .strip = {"CALIBRATION", {}}});
}
} // namespace gui::screens
