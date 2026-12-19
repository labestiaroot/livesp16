// PR-C0a / PR-C0b SSOT-W1 (P1-001): Shell opens the scene.bpmPrompt popup when UiState::sceneBpmPrompt.pending;
// BACK and the popup buttons dispatch scene.bpmPrompt.*, but the GUI layer NEVER mutates UiState::sceneBpmPrompt
// itself (app/views/FrameArea is the sole writer and clears pending when its handler answers). With no handler
// answering, the popup still closes cleanly and the unchanged pending prompt does not re-open.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
namespace L = gui::layout;
using Kind = hal::ControlEvent::Kind;

class SimpleParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key)) return c;
        if (const auto* s = gui::screens::utility::findSetting(key)) return &s->column;
        return nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end()) return it->second;
        if (const auto* p = params::find(key)) return static_cast<float>(p->defaultValue);
        if (const auto* s = gui::screens::utility::findSetting(key)) return s->defaultAt(scope);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override { vals_[{std::string(key), scope}] = v; }
private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct ShellRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;
    std::vector<std::string> commands;
    bool commandAnswers = false;

    explicit ShellRig(bool withPopupRegistry, bool commandsAnswer)
        : commandAnswers(commandsAnswer)
    {
        gui::screens::registerAll(screens, bodies);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        if (withPopupRegistry)
        {
            popups = std::make_unique<gui::PopupRegistry>();
            gui::screens::registerPopups(*popups);
            cfg.popups = popups.get();
        }
        cfg.values = &values;
        cfg.commands = [this](const gui::UiCommand& c) {
            commands.emplace_back(c.id);
            return commandAnswers;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    void frame()
    {
        now += 500.0;
        dl.clear();
        shell->frame(dl, now);
    }

    void setPending(int scene, int pattern, float bpm)
    {
        shell->state().sceneBpmPrompt.pending = true;
        shell->state().sceneBpmPrompt.scene = static_cast<std::int8_t>(scene);
        shell->state().sceneBpmPrompt.pattern = static_cast<std::int8_t>(pattern);
        shell->state().sceneBpmPrompt.bpm = bpm;
    }

    SimpleParamSource values;
    std::unique_ptr<gui::PopupRegistry> popups;
};

bool sawCommand(const std::vector<std::string>& commands, std::string_view id)
{
    for (const auto& c : commands)
        if (c == id)
            return true;
    return false;
}
} // namespace

TEST_CASE("PR-C0a: Shell opens and closes the registered scene.bpmPrompt popup with pending",
          "[gui][pr-c0a][scene-bpm]")
{
    ShellRig rig(true, false);
    REQUIRE(rig.shell->open("home"));
    rig.frame();
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);

    // Set pending prompt.
    rig.setPending(1, 0, 90.0f);
    rig.frame();
    rig.frame();
    CHECK(rig.shell->popupDepth() == 1);

    // Clear pending -> popup closes.
    rig.shell->state().sceneBpmPrompt = {};
    rig.frame();
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);
}

TEST_CASE("PR-C0a: Shell falls back to its own Message popup without a PopupRegistry",
          "[gui][pr-c0a][scene-bpm][fallback]")
{
    ShellRig rig(false, false); // no registry: syncSceneBpmPrompt's fallback showMessage path
    REQUIRE(rig.shell->open("home"));
    rig.frame();
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);

    rig.setPending(3, 2, 130.5f);
    rig.frame();
    rig.frame();
    CHECK(rig.shell->popupDepth() == 1);

    rig.shell->state().sceneBpmPrompt = {};
    rig.frame();
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);
}

TEST_CASE("PR-C0a: BACK on the scene.bpmPrompt popup dispatches scene.bpmPrompt.cancel",
          "[gui][pr-c0a][scene-bpm][back]")
{
    // With a domain that answers (the real app's FrameArea): BACK press routes to the popup's cancel button, which
    // dispatches scene.bpmPrompt.cancel; the app clears pending (single writer), the popup closes and stays closed.
    {
        ShellRig rig(true, true);
        REQUIRE(rig.shell->open("home"));
        rig.frame();
        rig.frame();

        rig.setPending(2, 1, 100.0f);
        rig.frame();
        rig.frame();
        REQUIRE(rig.shell->popupDepth() == 1);

        rig.commands.clear();
        rig.shell->dispatch({Kind::Press, hal::Control::Back, 1}, rig.now);
        CHECK(sawCommand(rig.commands, "scene.bpmPrompt.cancel"));
        rig.frame();
        CHECK(rig.shell->popupDepth() == 0);
        // The app layer still owns pending (it answered true): the popup must not re-open by itself.
        rig.frame();
        CHECK(rig.shell->popupDepth() == 0);
        // Once the app clears pending, everything is back to the clean state.
        rig.shell->state().sceneBpmPrompt = {};
        rig.frame();
        CHECK(rig.shell->popupDepth() == 0);
    }
    // Without a domain (tests, no command handler answering): BACK's cancel command goes unanswered, but by
    // SSOT-W1 the GUI does not clear pending itself (FrameArea is the sole writer). The popup closes cleanly, the
    // pending value is left untouched, and the unchanged prompt does not re-open on the next frames.
    {
        ShellRig rig(true, false);
        REQUIRE(rig.shell->open("home"));
        rig.frame();
        rig.frame();

        rig.setPending(2, 1, 100.0f);
        rig.frame();
        rig.frame();
        REQUIRE(rig.shell->popupDepth() == 1);

        rig.commands.clear();
        rig.shell->dispatch({Kind::Press, hal::Control::Back, 1}, rig.now);
        CHECK(sawCommand(rig.commands, "scene.bpmPrompt.cancel"));
        // SSOT-W1: the GUI dispatched the command but did not mutate the prompt (FrameArea is the sole writer).
        CHECK(rig.shell->state().sceneBpmPrompt.pending);
        CHECK(rig.shell->state().sceneBpmPrompt.scene == 2);
        CHECK(rig.shell->state().sceneBpmPrompt.pattern == 1);
        CHECK(rig.shell->state().sceneBpmPrompt.bpm == 100.0f);
        rig.frame();
        rig.frame();
        CHECK(rig.shell->popupDepth() == 0); // the popup closed cleanly even though no handler cleared pending
        CHECK(rig.shell->state().sceneBpmPrompt.pending);
        rig.frame();
        CHECK(rig.shell->popupDepth() == 0); // the unchanged prompt does not re-open
    }
}

TEST_CASE("PR-C0a: the popup's APPLY and IGNORE buttons dispatch scene.bpmPrompt.apply / ignore",
          "[gui][pr-c0a][scene-bpm][buttons]")
{
    // The Message popup starts focused on its default button (APPLY, index 2 of CANCEL/IGNORE/APPLY); Selector
    // turns walk the focus left, SelectorPush presses it.
    const struct
    {
        int button;
        std::string_view command;
    } kButtons[] = {
        {2, "scene.bpmPrompt.apply"},
        {1, "scene.bpmPrompt.ignore"},
    };
    for (const auto& b : kButtons)
    {
        CAPTURE(b.command);
        ShellRig rig(true, false);
        REQUIRE(rig.shell->open("home"));
        rig.frame();
        rig.frame();

        rig.setPending(5, 3, 96.0f);
        rig.frame();
        rig.frame();
        REQUIRE(rig.shell->popupDepth() == 1);

        rig.commands.clear();
        for (int i = 2; i > b.button; --i)
            rig.shell->dispatch({Kind::Turn, hal::Control::Selector, -1}, rig.now += 50);
        rig.shell->dispatch({Kind::Press, hal::Control::SelectorPush, 1}, rig.now += 50);
        CHECK(sawCommand(rig.commands, b.command));
        // SSOT-W1: no domain answered, and the GUI still never mutates UiState::sceneBpmPrompt (sole writer:
        // FrameArea). The button dispatched its command and left pending exactly as it was.
        CHECK(rig.shell->state().sceneBpmPrompt.pending);
        CHECK(rig.shell->state().sceneBpmPrompt.scene == 5);
        CHECK(rig.shell->state().sceneBpmPrompt.pattern == 3);
        CHECK(rig.shell->state().sceneBpmPrompt.bpm == 96.0f);
        rig.frame();
        rig.frame();
        CHECK(rig.shell->popupDepth() == 0); // closed cleanly after dispatch, without any handler clearing pending
        rig.frame();
        CHECK(rig.shell->popupDepth() == 0); // the unchanged prompt does not re-open
    }
}
