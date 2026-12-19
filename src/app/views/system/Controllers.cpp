// UTILITY › CONTROLLERS and KEYBOARD MAP (app/views/Areas.h, the System area): the view "utility.controllers" from
// app/ControllerHost and the controllers.* commands (a = the port index into the view's ports), the view
// "utility.keyboardMap" from the platform's hal::KeyBindings and the keyboard.* commands (a = the row)
// (gui/screens/controllers/Commands.md).
#include "app/ControllerHost.h"
#include "app/UiRouter.h"
#include "app/views/system/SystemViews.h"
#include "gui/screens/controllers/ControllersView.h"
#include "hal/Input.h"

#include <algorithm>
#include <memory>

namespace app
{
namespace
{
namespace cv = gui::screens::controllers;

std::vector<std::string_view> logicalControls()
{
    std::vector<std::string_view> out;
    for (std::size_t i = 0; i < hal::kControlCount; ++i)
    {
        const auto& info = hal::kControls[i];
        if (info.kind != hal::ControlKind::LampOnly && info.kind != hal::ControlKind::Screen)
            out.push_back(info.name);
    }
    return out;
}

class ControllersArea
{
public:
    explicit ControllersArea(AppContext& c) : ctx_(c), logical_(logicalControls())
    {
        for (const auto& p : controllers::builtinProfiles())
            view_.profiles.emplace_back(p.name);
        view_.logicalControls = logical_;
    }

    const cv::ControllersView* view()
    {
        auto& v = view_;
        v.ports.clear();
        v.connected = 0;
        v.learn = cv::ControllersView::Learn::Idle;
        v.learnPort.clear();
        v.learnedText.clear();
        auto* host = ctx_.controllers;
        if (host == nullptr)
            return &v;
        for (const auto& p : host->ports())
        {
            cv::ControllerPort out;
            out.name = p.name;
            out.connected = p.connected();
            out.controller = p.controller;
            out.role = static_cast<cv::ControllerPort::Role>(p.role);
            out.profileName = std::string(host->profileOf(p).name) + (p.learned.empty() ? "" : " + LEARNED");
            out.profileAuto = p.profile.empty();
            out.curve = p.response.curve;
            out.threshold = p.response.threshold;
            out.sensitivity = p.response.sensitivity;
            out.fixedVelocity = p.response.fixedVelocity;
            out.trim = p.trim;
            out.lastVelocity = p.lastVelocity;
            v.ports.push_back(std::move(out));
        }
        v.connected = host->connectedCount();
        v.learn = static_cast<cv::ControllersView::Learn>(host->learnState());
        v.learnPort = host->learnPort();
        v.learnedText = host->learnedText();
        return &v;
    }

    bool command(const gui::UiCommand& c)
    {
        auto* host = ctx_.controllers;
        if (host == nullptr)
            return false;
        if (c.id == "controllers.cancelLearn")
        {
            host->cancelLearn();
            return true;
        }
        if (c.id == "controllers.assignLearned")
        {
            if (c.a < 0 || c.a >= static_cast<int>(logical_.size()))
                return false;
            const auto control = hal::controlFromName(logical_[static_cast<std::size_t>(c.a)]);
            return control.has_value() && host->assignLearned(*control);
        }
        const auto ports = host->ports();
        if (c.a < 0 || c.a >= static_cast<int>(ports.size()))
            return false;
        const auto& p = ports[static_cast<std::size_t>(c.a)];
        auto r = p.response;
        if (c.id == "controllers.selectPort")
            view_.selectedPort = c.a;
        else if (c.id == "controllers.setRole")
            host->setRole(p.name, static_cast<ControllerHost::Role>(std::clamp(c.b, 0, 2)));
        else if (c.id == "controllers.setProfile")
        {
            const auto profiles = controllers::builtinProfiles();
            if (c.b < 0 || c.b > static_cast<int>(profiles.size()))
                return false;
            host->setProfile(p.name,
                             c.b == 0 ? std::string {} : std::string(profiles[static_cast<std::size_t>(c.b - 1)].id));
        }
        else if (c.id == "controllers.setCurve")
            r.curve = c.b;
        else if (c.id == "controllers.setThreshold")
            r.threshold = c.b;
        else if (c.id == "controllers.setSensitivity")
            r.sensitivity = c.b;
        else if (c.id == "controllers.setFixedVelocity")
            r.fixedVelocity = c.b;
        else if (c.id == "controllers.setTrim")
            host->setTrim(p.name, c.b, c.c);
        else if (c.id == "controllers.startLearn")
            return host->startLearn(p.name);
        else
            return false;
        if (r.curve != p.response.curve || r.threshold != p.response.threshold ||
            r.sensitivity != p.response.sensitivity || r.fixedVelocity != p.response.fixedVelocity)
            host->setResponse(p.name, r);
        return true;
    }

private:
    AppContext& ctx_;
    std::vector<std::string_view> logical_;
    cv::ControllersView view_;
};
class KeyboardMapArea
{
public:
    explicit KeyboardMapArea(AppContext& c) : ctx_(c) {}

    const cv::KeyboardMapView* view()
    {
        auto& v = view_;
        v.rows.clear();
        v.changed = 0;
        v.capturing = -1;
        rows_.clear();
        if (ctx_.keys == nullptr)
            return &v;
        rows_ = ctx_.keys->rows();
        const auto capturing = ctx_.keys->capturing();
        for (const auto& r : rows_)
        {
            if (r.control == capturing)
                v.capturing = static_cast<int>(v.rows.size());
            v.rows.push_back({hal::nameOf(r.control), r.key});
            v.changed += r.changed ? 1 : 0;
        }
        return &v;
    }

    bool command(const gui::UiCommand& c)
    {
        auto* keys = ctx_.keys;
        if (keys == nullptr)
            return false;
        if (c.id == "keyboard.cancel")
        {
            keys->cancelCapture();
            return true;
        }
        const auto rows = keys->rows();
        if (c.a < 0 || c.a >= static_cast<int>(rows.size()))
            return false;
        const auto control = rows[static_cast<std::size_t>(c.a)].control;
        if (c.id == "keyboard.capture")
            return keys->capture(control);
        if (c.id == "keyboard.reset")
        {
            keys->reset(control);
            return true;
        }
        return false;
    }

private:
    AppContext& ctx_;
    std::vector<hal::KeyBindings::Row> rows_;
    cv::KeyboardMapView view_;
};
} // namespace

int controllerCount(const AppContext& context)
{
    return context.controllers != nullptr ? context.controllers->connectedCount() : -1;
}

void registerControllerPages(UiRouter& router, AppContext& context)
{
    auto area = std::make_shared<ControllersArea>(context);
    router.addView(params::RouteId::UtilityControllers, [area] { return static_cast<const void*>(area->view()); });
    router.addCommand("controllers.", [area](const gui::UiCommand& c) { return area->command(c); });
    auto keys = std::make_shared<KeyboardMapArea>(context);
    router.addView(params::RouteId::UtilityKeyboardMap, [keys] { return static_cast<const void*>(keys->view()); });
    router.addCommand("keyboard.", [keys](const gui::UiCommand& c) { return keys->command(c); });
}
} // namespace app
