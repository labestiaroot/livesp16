// TouchStripScreen extra paths: PLUGIN/CLAP Track, CLAP FX and MIDI CC render as
// "MODULE › NAME" and empty places show the assign hint. Runtime pixels only.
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

TEST_CASE("TouchStripScreen.extra: PLUGIN/FX/MIDI paths display", "[gui][touchstrip][extra]")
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
    REQUIRE(shell->open("utility.touchStrip.user1"));

    // PLUGIN track, FX and MIDI CC paths.
    view.user[0][0].target = "clap.track.42";
    view.user[0][0].path = "PLUGIN \xE2\x80\xBA Gain";
    view.user[0][0].kind = 1;
    view.user[0][0].clapId = 42;
    view.user[0][1].target = "clap.fx.100.7";
    view.user[0][1].path = "FX \xE2\x80\xBA Cutoff";
    view.user[0][1].kind = 2;
    view.user[0][1].scope = 100;
    view.user[0][1].clapId = 7;
    view.user[0][2].target = "midi.cc.74";
    view.user[0][2].path = "MIDI \xE2\x80\xBA CC 74";
    view.user[0][2].kind = 3;
    view.user[0][2].ccNo = 74;

    gui::DrawList dl;
    shell->frame(dl, 1000.0);
    CHECK(drawListHasText(dl, "PLUGIN"));
    CHECK(drawListHasText(dl, "Gain"));
    CHECK(drawListHasText(dl, "FX"));
    CHECK(drawListHasText(dl, "Cutoff"));
    CHECK(drawListHasText(dl, "MIDI"));
    CHECK(drawListHasText(dl, "CC 74"));

    // Empty place shows the assign hint.
    view.user[0][3] = {};
    dl.clear();
    shell->frame(dl, 1050.0);
    CHECK(drawListHasText(dl, "empty"));

    shell.reset();
}
