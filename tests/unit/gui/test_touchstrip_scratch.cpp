// C28 (GUI): TouchStripScreen renders "SCRATCH" badge when TouchStripView::scratchMode == true, while default view
// leaves no SCRATCH badge (preserving utility_touchStrip_user1/2 snapshots).
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/screens/touchstrip/TouchStripView.h"

#include <catch_amalgamated.hpp>

#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace
{
class EmptyValues final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0.0f; }
    void set(std::string_view, std::uint16_t, float) override {}
};

bool drawListHasText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(needle) != std::string_view::npos)
            return true;
    return false;
}
} // namespace

TEST_CASE("TouchStripScreen: renders SCRATCH badge only when TouchStripView::scratchMode is true", "[gui][touchstrip]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    EmptyValues values;
    gui::screens::touchstrip::TouchStripView view;
    std::map<std::string, const void*, std::less<>> views {
        {std::string(gui::screens::touchstrip::kTouchStripView), &view},
    };

    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.views = [&](std::string_view n) -> const void* {
        const auto it = views.find(n);
        return it == views.end() ? nullptr : it->second;
    };
    auto shell = std::make_unique<gui::Shell>(std::move(cfg));

    gui::DrawList dl;
    double now = 1000.0;

    for (const char* screenId : {"utility.touchStrip.user1", "utility.touchStrip.user2"})
    {
        INFO(screenId);
        REQUIRE(shell->open(screenId));

        view.scratchMode = false;
        view.scrubDirect = false;
        dl.clear();
        shell->frame(dl, now += 50.0);
        CHECK_FALSE(drawListHasText(dl, "SCRATCH"));

        view.scratchMode = true;
        view.scrubDirect = false;
        dl.clear();
        shell->frame(dl, now += 50.0);
        CHECK(drawListHasText(dl, "SCRATCH"));
        CHECK(drawListHasText(dl, "VELOCITY"));

        view.scrubDirect = true;
        dl.clear();
        shell->frame(dl, now += 50.0);
        CHECK(drawListHasText(dl, "SCRATCH"));
        CHECK(drawListHasText(dl, "DIRECT"));
    }

    shell.reset();
}
