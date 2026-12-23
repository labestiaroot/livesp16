// PR-B4B (supersedes PR-C0a): scene.bpmPrompt popup/commands and UiState::sceneBpmPrompt were purged;
// scene.queue switches immediately regardless of scene.bpmPolicy (0/1/2) or distinct scene BPM.
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "edit/CommandBus.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "model/Project.h"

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

    gui::UiState ui{};
    gui::EngineFeeds feeds_;
    gui::ScreenSpec page_{};

private:
    gui::ParamSource& source_;
};

struct Rig
{
    edit::CommandBus bus;
    app::SettingsValues settings{};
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

TEST_CASE("PR-B4B: scene.queue switches immediately regardless of scene.bpmPolicy and distinct BPM",
          "[app][frame][pr-c0a][scene-bpm-policy]")
{
    for (const float policy : {0.0f, 1.0f, 2.0f})
    {
        CAPTURE(policy);
        Rig r;
        r.settings.set("scene.bpmPolicy", 0, policy);
        auto proj = model::newProject();
        proj->scenes[0].bpm = 120.0;
        proj->scenes[1].bpm = 90.0;
        r.bus.replaceProject(std::move(proj));
        REQUIRE(r.cmd("scene.queue", 1, 0));
        CHECK(r.p().settings.currentScene == 1);
        CHECK(r.p().settings.tempo == 120.0);
    }
    Rig r;
    const_cast<model::Project&>(r.bus.project()).scenes[0].bpm = 96.0;
    REQUIRE(r.cmd("scene.queue", 0, 0));
    CHECK(r.p().settings.currentScene == 0);
}

TEST_CASE("PR-B4B: purged scene.bpmPrompt commands are rejected", "[app][frame][pr-c0a][scene-bpm]")
{
    Rig r;
    auto proj = model::newProject();
    proj->scenes[0].bpm = 120.0;
    proj->scenes[1].bpm = 90.0;
    r.bus.replaceProject(std::move(proj));

    CHECK_FALSE(r.router.hasCommand("scene.bpmPrompt.apply"));
    CHECK_FALSE(r.router.hasCommand("scene.bpmPrompt.ignore"));
    CHECK_FALSE(r.router.hasCommand("scene.bpmPrompt.cancel"));
    CHECK_FALSE(r.cmd("scene.bpmPrompt.apply", 0, 0));
    CHECK_FALSE(r.cmd("scene.bpmPrompt.ignore", 0, 0));
    CHECK_FALSE(r.cmd("scene.bpmPrompt.cancel", 0, 0));

    REQUIRE(r.cmd("scene.queue", 1, 0));
    CHECK(r.p().settings.currentScene == 1);
    CHECK(r.p().settings.currentPattern == 0);
    CHECK(r.p().settings.tempo == 120.0);
}
