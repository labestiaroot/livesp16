// TOUCH PANEL CALIBRATION (gui/screens/touchcal): three touches on the body record a point per cross, then the
// screen sends touch.calibrationPoint × 3 and touch.calibrate; a refused calibration asks for another round.
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/touchcal/TouchCalibrationView.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <vector>

namespace
{
class Values final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0; }
    void set(std::string_view, std::uint16_t, float) override {}
};

struct Rig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    Values values;
    std::vector<gui::UiCommand> commands;
    std::vector<std::string> ids;
    bool accept = true;
    std::unique_ptr<gui::Shell> shell;
    double now = 1000;

    Rig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.commands = [this](const gui::UiCommand& c) {
            commands.push_back(c);
            ids.emplace_back(c.id);
            return c.id != "touch.calibrate" || accept;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~Rig() { shell.reset(); }
    void tap(int x, int y)
    {
        hal::ControlEvent e {hal::ControlEvent::Kind::Touch, hal::Control::Screen};
        e.value = gui::touch::kDown;
        e.x = static_cast<std::int16_t>(x);
        e.y = static_cast<std::int16_t>(y);
        shell->dispatch(e, now += 50);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now += 50);
    }
};
} // namespace

TEST_CASE("touch calibration: three touches send the points, then touch.calibrate", "[gui][touch]")
{
    using gui::screens::touchcal::kTargets;
    Rig r;
    REQUIRE(r.shell->open("utility.touchCalibration"));
    r.tap(kTargets[0].x + 3, kTargets[0].y - 2);
    r.tap(kTargets[1].x - 4, kTargets[1].y + 1);
    CHECK(r.ids.empty()); // nothing before the third
    r.tap(kTargets[2].x, kTargets[2].y + 5);
    REQUIRE(r.ids.size() == 4);
    for (int i = 0; i < 3; ++i)
    {
        CHECK(r.ids[static_cast<std::size_t>(i)] == "touch.calibrationPoint");
        CHECK(r.commands[static_cast<std::size_t>(i)].a == i);
    }
    CHECK(r.commands[0].b == kTargets[0].x + 3);
    CHECK(r.commands[0].c == kTargets[0].y - 2);
    CHECK(r.commands[2].c == kTargets[2].y + 5);
    CHECK(r.ids[3] == "touch.calibrate");

    // Refused: the next touch starts another round, three more send again.
    r.accept = false;
    r.tap(400, 240); // leaves the "saved" page
    for (const auto& t : kTargets)
        r.tap(t.x, t.y);
    REQUIRE(r.ids.size() == 8);
    CHECK(r.ids[7] == "touch.calibrate");
    r.tap(400, 240); // leaves the "not calibrated" page: no command
    CHECK(r.ids.size() == 8);
}
