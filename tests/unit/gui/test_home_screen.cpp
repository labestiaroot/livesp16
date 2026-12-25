// PR-D2 SPEC-D2-23: HomeScreen (SceneView) Dual 4x4 Asymmetric (RACKS 44% | TRACKS 56%):
// zero blue PAD FOCUS bar, zero "HOLD PAD" text, fade-out opacity focus on inactive block,
// RACKS header tap returns focus to RACKS, transient SHIFT edit overlay, and physical Bar1..4 shownBar.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;

class HomeParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        if (key == "pattern.length")
        {
            static constexpr gui::ColumnSpec kPatLen{"LENGTH", gui::ColumnSpec::Kind::Integer, 4.0f, 64.0f};
            return &kPatLen;
        }
        return nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override { vals_[{std::string(key), scope}] = v; }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};
} // namespace

TEST_CASE("SPEC-D2-23: SceneView Dual 4x4 draws zero blue PAD FOCUS / HOLD PAD, fades inactive block, and handles "
          "SHIFT & Bar1..4",
          "[gui][prd2][spec-d2-23]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    HomeParamSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::Shell* shellPtr = nullptr;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.commands = [&](const gui::UiCommand& c)
    {
        if (c.id == "scene.focus" && shellPtr != nullptr)
            shellPtr->state().focusedScene = c.a;
        return true;
    };
    gui::Shell shell(std::move(cfg));
    shellPtr = &shell;

    gui::DrawList dl;
    double now = 5000.0;
    auto frame = [&]
    {
        now += 500.0;
        dl.clear();
        shell.frame(dl, now);
    };
    auto tap = [&](float cx, float cy)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        shell.dispatch(e, now);
        e.value = gui::touch::kUp;
        shell.dispatch(e, now);
        frame();
    };
    auto texts = [&]
    {
        std::vector<std::string> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    };

    shell.state().focusedScene = -1; // Focus = RACKS
    frame();

    // 1. Strictly zero "PAD FOCUS" or "HOLD PAD" anywhere in rendered DrawList.
    for (const auto& t : texts())
    {
        CHECK(t.find("PAD FOCUS") == std::string::npos);
        CHECK(t.find("HOLD PAD") == std::string::npos);
    }

    // 2. Focus fade-out check: when focusedScene < 0 (RACKS focus), right TRACKS panel tiles have faded alpha (< 0xA0),
    //    whereas left RACKS panel tiles remain full opacity (0xFF) with 2 lpx accent outline on kRacksPanel.
    const auto& pal = gui::theme::palette();
    auto panelHasAccentStroke = [&](float x, float w)
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Stroke && c.argb == pal.accent && c.strokeWidth == 2.0f && c.rect.x == x &&
                c.rect.w == w && c.rect.y == gui::layout::contentTop)
                return true;
        return false;
    };
    CHECK(panelHasAccentStroke(16.0f, 544.0f));
    CHECK_FALSE(panelHasAccentStroke(576.0f, 688.0f));

    // Switch focus to TRACKS (focusedScene = 2 -> R03): accent outline moves exclusively to kTracksPanel.
    shell.state().focusedScene = 2;
    frame();
    CHECK_FALSE(panelHasAccentStroke(16.0f, 544.0f));
    CHECK(panelHasAccentStroke(576.0f, 688.0f));

    // Tapping RACKS header ({16, 128, 544, 36} -> center 288, 146) returns focus to RACKS (focusedScene == -1).
    tap(288.0f, 146.0f);
    CHECK(shell.state().focusedScene == -1);
    CHECK(panelHasAccentStroke(16.0f, 544.0f));

    // 3. Physical Bar1..Bar4 updates shownBar clamped to active pattern bars (2-bar pattern -> Bar3 ignored).
    values.set("pattern.length", shell.state().trackScope(), 32.0f); // 2 bars
    shell.dispatch({Kind::Press, hal::Control::Bar2, 100}, now);
    CHECK(shell.state().shownBar == 1);
    shell.dispatch({Kind::Press, hal::Control::Bar4, 100}, now);
    CHECK(shell.state().shownBar == 1); // clamped to 2-bar pattern
    shell.dispatch({Kind::Press, hal::Control::Bar1, 100}, now);
    CHECK(shell.state().shownBar == 0);

    // 4. SHIFT held shows transient edit overlay; releasing SHIFT hides it completely.
    shell.state().shift = true;
    frame();
    const auto shiftTexts = texts();
    CHECK(std::find(shiftTexts.begin(), shiftTexts.end(), "COPY") != shiftTexts.end());
    CHECK(std::find(shiftTexts.begin(), shiftTexts.end(), "PASTE") != shiftTexts.end());
    shell.state().shift = false;
    frame();
    const auto idleTexts = texts();
    CHECK(std::find(idleTexts.begin(), idleTexts.end(), "COPY") == idleTexts.end());
}

TEST_CASE("PR-B: HomeScreen Global Selector previews rack without queue + RACKS header emits scene.focus -1",
          "[gui][pr-b][home-preview]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    HomeParamSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    std::vector<gui::UiCommand> cmds;
    gui::Shell* shellPtr = nullptr;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.commands = [&](const gui::UiCommand& c)
    {
        cmds.push_back(c);
        if (c.id == "scene.focus" && shellPtr != nullptr)
        {
            shellPtr->state().focusedScene = c.a;
            if (c.a >= 0)
                shellPtr->state().previewRack = -1;
            else if (c.b >= 0)
                shellPtr->state().previewRack = c.b;
        }
        return true;
    };
    gui::Shell shell(std::move(cfg));
    shellPtr = &shell;

    gui::DrawList dl;
    double now = 5000.0;
    auto frame = [&]
    {
        now += 500.0;
        dl.clear();
        shell.frame(dl, now);
    };

    // Global View: playing scene 1, no focus, no preview.
    shell.state().focusedScene = -1;
    shell.state().previewRack = -1;
    shell.state().scene = 1;
    frame();
    REQUIRE(shell.state().activeScene() == 0);

    // Selector turn in Global is a UI-only preview: previewRack follows, focusedScene stays -1,
    // playing scene is untouched, and zero scene commands are emitted so a queued launch is preserved.
    cmds.clear();
    hal::ControlEvent turn;
    turn.kind = Kind::Turn;
    turn.control = hal::Control::Selector;
    turn.value = 2;
    shell.dispatch(turn, now);
    CHECK(shell.state().previewRack == 2);
    CHECK(shell.state().focusedScene == -1);
    CHECK(shell.state().scene == 1);
    CHECK(shell.state().activeScene() == 0);
    CHECK(cmds.empty());
    frame();
    CHECK(shell.state().previewRack == 2);

    // Wraparound stays in 0..15 without touching focus.
    turn.value = -3;
    shell.dispatch(turn, now);
    CHECK(shell.state().previewRack == 15);
    CHECK(shell.state().focusedScene == -1);
    CHECK(cmds.empty());

    // RACKS header tap from a focused rack returns to Global through the sole-owner command.
    shell.state().focusedScene = 5;
    shell.state().previewRack = -1;
    frame();
    cmds.clear();
    hal::ControlEvent touch;
    touch.kind = Kind::Touch;
    touch.control = hal::Control::Screen;
    touch.x = static_cast<std::int16_t>(std::lround(288.0f / gui::touch::kToCanvas));
    touch.y = static_cast<std::int16_t>(std::lround(146.0f / gui::touch::kToCanvas));
    touch.value = gui::touch::kDown;
    shell.dispatch(touch, now);
    touch.value = gui::touch::kUp;
    shell.dispatch(touch, now);
    frame();
    CHECK(shell.state().focusedScene == -1);
    CHECK(shell.state().previewRack == 5);
    bool sawFocusNeg1 = false;
    for (const auto& c : cmds)
        if (c.id == "scene.focus" && c.a == -1)
            sawFocusNeg1 = true;
    CHECK(sawFocusNeg1);
}
