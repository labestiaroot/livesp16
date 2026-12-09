// SAMPLING/EDIT against v1's frame (tests/snapshot/v1/sampling_edit.dl): no sampler (no "sampling" view), no sample
// on track 1 (the empty editor's prompt), the INPUT meter at rest, SCENE | PATTERN greyed and the strip with v1's
// session defaults (LINE IN, OFF, OFF, OFF · AT ONCE, 0, —).
// [!mayfail]: v2 adds the SOURCE chip at the editor's top right (`LINE IN · L/R STEREO`, it opens SAMPLING SOURCE) and
// the SOURCE column's device (`INTERNAL`) under its value; v1 had neither. The chip is checked in test_source_popup.cpp.
#include "snapshot/Screens.h"

#include "gui/core/Touch.h"
#include "gui/screens/sampling/SamplingView.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

TEST_CASE("snapshot.sampling_edit: SAMPLING/EDIT is v1's frame pixel for pixel", "[snapshot][!mayfail]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "sampling.edit", "sampling_edit");
}

namespace
{
struct SamplingEditUiFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::SamplingView sampling;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    SamplingEditUiFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        views["sampling"] = &sampling;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c) {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~SamplingEditUiFixture() { shell.reset(); }
    SamplingEditUiFixture(const SamplingEditUiFixture&) = delete;
    SamplingEditUiFixture& operator= (const SamplingEditUiFixture&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void tap(float x, float y)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown, 0, 0, lx, ly},
                        ++now);
        shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kUp, 0, 0, lx, ly}, ++now);
        settle();
    }
    bool drewText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
    bool hasCmd(std::string_view s) const { return std::find(sent.begin(), sent.end(), s) != sent.end(); }
};
} // namespace

TEST_CASE("sampling.edit: AUTO TRIM, NORMALIZE, Z-CROSS, and TAKE pills render and route commands",
          "[gui][sampling][c31]")
{
    SamplingEditUiFixture fx;
    fx.sampling.canAutoProcess = true;
    fx.sampling.takeCount = 2;
    fx.sampling.activeTake = 0;

    REQUIRE(fx.shell->open("sampling.edit"));
    fx.settle();

    CHECK(fx.drewText("TAKE 1/2"));
    CHECK(fx.drewText("Z-CROSS"));
    CHECK(fx.drewText("NORMALIZE"));
    CHECK(fx.drewText("AUTO TRIM"));

    // Pill layout (PR-D2 kEditor right=1212, right=1188, y=184..208 -> cy=196):
    // TAKE 1/2 [1100..1188], Z-CROSS [1008..1092], NORMALIZE [904..1000], AUTO TRIM [800..896].
    fx.tap(1144, 196);
    CHECK(fx.hasCmd("sampling.selectTake 1 0 0"));

    fx.tap(1050, 196);
    CHECK(fx.hasCmd("sampling.zeroCross 0 0 0"));

    fx.tap(952, 196);
    CHECK(fx.hasCmd("sampling.autoNormalize 0 0 0"));

    fx.tap(848, 196);
    CHECK(fx.hasCmd("sampling.autoTrim 0 0 0"));
}
