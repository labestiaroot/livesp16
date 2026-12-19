// PR-C0a: scene.bpmPolicy ASK activates UiState::sceneBpmPrompt and apply/ignore/cancel clear it.
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "gui/core/Feeds.h"
#include "gui/core/UiState.h"
#include "gui/core/ScreenHost.h"
#include "model/Project.h"
#include "edit/CommandBus.h"

#include <catch_amalgamated.hpp>

#include <memory>

namespace
{
struct RecordingHost final : public gui::ScreenHost
{
    explicit RecordingHost(gui::ParamSource& s) : source_(s) {}
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    void showToast(std::string_view) override {}
    gui::Toast* showToast(gui::ToastRequest) override { return nullptr; }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return source_; }
    const gui::ScreenSpec& current() const override { return page_; }

    gui::UiState ui {};
    gui::EngineFeeds feeds_;
    gui::ScreenSpec page_ {};
private:
    gui::ParamSource& source_;
};

struct Rig
{
    edit::CommandBus bus;
    app::SettingsValues settings {};
    app::AppContext context;
    app::UiRouter router;
    std::unique_ptr<RecordingHost> host;
    Rig()
    {
        settings.attachProject(&bus);
        // ASK policy.
        settings.set("scene.bpmPolicy", 0, 1.0f);
        context.bus = &bus;
        context.settings = &settings;
        host = std::make_unique<RecordingHost>(router.values());
        context.host = host.get();
        app::registerFrameArea(router, context);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0) { return router.command({id, a, b, 0}); }
    const model::Project& p() const { return bus.project(); }
};
} // namespace

TEST_CASE("PR-C0a: APPLY and IGNORE switch at once without a prompt; ASK's 0.05 BPM tolerance",
          "[app][frame][pr-c0a][scene-bpm-policy]")
{
    // APPLY (0): no prompt, the selection moves at once (the engine's FollowSceneBpm owns the tempo).
    {
        Rig r;
        r.settings.set("scene.bpmPolicy", 0, 0.0f);
        auto proj = model::newProject();
        proj->scenes[0].bpm = 120.0;
        proj->scenes[1].bpm = 90.0;
        r.bus.replaceProject(std::move(proj));
        REQUIRE(r.cmd("scene.queue", 1, 0));
        CHECK_FALSE(r.host->ui.sceneBpmPrompt.pending);
        CHECK(r.p().settings.currentScene == 1);
    }
    // IGNORE (2): no prompt either, and the project tempo stays untouched.
    {
        Rig r;
        r.settings.set("scene.bpmPolicy", 0, 2.0f);
        auto proj = model::newProject();
        proj->scenes[0].bpm = 120.0;
        proj->scenes[1].bpm = 90.0;
        r.bus.replaceProject(std::move(proj));
        REQUIRE(r.cmd("scene.queue", 1, 0));
        CHECK_FALSE(r.host->ui.sceneBpmPrompt.pending);
        CHECK(r.p().settings.currentScene == 1);
        CHECK(r.p().settings.tempo == 120.0);
    }
    // ASK tolerance: a target within 0.05 BPM of the current tempo switches at once, no prompt.
    {
        Rig r;
        auto proj = model::newProject();
        proj->scenes[1].bpm = 120.04; // |120.04 - 120| < 0.05
        r.bus.replaceProject(std::move(proj));
        REQUIRE(r.cmd("scene.queue", 1, 0));
        CHECK_FALSE(r.host->ui.sceneBpmPrompt.pending);
        CHECK(r.p().settings.currentScene == 1);
    }
    // ASK to the current scene never prompts even with a distinct BPM.
    {
        Rig r;
        const_cast<model::Project&>(r.bus.project()).scenes[0].bpm = 96.0;
        REQUIRE(r.cmd("scene.queue", 0, 0));
        CHECK_FALSE(r.host->ui.sceneBpmPrompt.pending);
        CHECK(r.p().settings.currentScene == 0);
    }
}

TEST_CASE("PR-C0a: ASK sets sceneBpmPrompt.pending on distinct BPM and apply/ignore/cancel clear it",
          "[app][frame][pr-c0a][scene-bpm]")
{
    Rig r;
    auto proj = model::newProject();
    proj->scenes[0].bpm = 120.0;
    proj->scenes[1].bpm = 90.0;
    r.bus.replaceProject(std::move(proj));

    // Distinct BPM >= 0.05 -> pending, no immediate switch.
    REQUIRE(r.cmd("scene.queue", 1, 0));
    CHECK(r.host->ui.sceneBpmPrompt.pending);
    CHECK(r.host->ui.sceneBpmPrompt.scene == 1);
    CHECK(r.host->ui.sceneBpmPrompt.pattern == 0);
    CHECK(r.host->ui.sceneBpmPrompt.bpm == 90.0f);
    CHECK(r.p().settings.currentScene == 0); // not switched yet

    // Apply: switches and applies BPM.
    REQUIRE(r.cmd("scene.bpmPrompt.apply", 0, 0));
    CHECK_FALSE(r.host->ui.sceneBpmPrompt.pending);
    CHECK(r.p().settings.currentScene == 1);
    CHECK(r.p().settings.currentPattern == 0);
    CHECK(r.p().settings.tempo == 90.0);

    // Set up another pending prompt for ignore.
    // Make scene 2 distinct.
    const_cast<model::Project&>(r.bus.project()).scenes[2].bpm = 110.0;
    // current tempo already 90 after apply above
    REQUIRE(r.cmd("scene.queue", 2, 0));
    CHECK(r.host->ui.sceneBpmPrompt.pending);
    REQUIRE(r.cmd("scene.bpmPrompt.ignore", 0, 0));
    CHECK_FALSE(r.host->ui.sceneBpmPrompt.pending);
    CHECK(r.p().settings.currentScene == 2);
    CHECK(r.p().settings.tempo == 90.0); // BPM unchanged

    // Cancel: no switch.
    const int curScene = r.p().settings.currentScene;
    // set scene 3 distinct
    const_cast<model::Project&>(r.bus.project()).scenes[3].bpm = 130.0;
    REQUIRE(r.cmd("scene.queue", 3, 0));
    CHECK(r.host->ui.sceneBpmPrompt.pending);
    REQUIRE(r.cmd("scene.bpmPrompt.cancel", 0, 0));
    CHECK_FALSE(r.host->ui.sceneBpmPrompt.pending);
    CHECK(r.p().settings.currentScene == curScene);
}
