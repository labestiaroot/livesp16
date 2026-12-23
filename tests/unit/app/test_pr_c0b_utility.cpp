// PR-C0b backend regressions (Pase 1, commit 1c4c3a6e):
//  - PR-B4B (supersedes P1-001): UiState::sceneBpmPrompt and scene.bpmPrompt.* commands were purged;
//    scene.queue switches immediately even when scene.bpmPolicy == 1.
//  - P2-001: UtilitySync::frame() counts the post when it applies audio.stretchBackend through the bridge
//    (posts_ must move by exactly one per backend change, and not move while nothing changed).
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/UtilitySync.h"
#include "app/views/Areas.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <memory>
#include <string>

namespace
{
// --- UtilitySync rig (as in test_pr_c0a_utility.cpp) ---
struct UtilityRig
{
    app::EngineHost engine{2, 0, 44100.0};
    app::SettingsValues settings{};
    edit::CommandBus bus{};
    app::UtilitySync sync{engine.bridge(), settings, &bus};

    UtilityRig()
    {
        settings.attachProject(&bus);
        sync.frame();
        engine.engine().processBlock();
    }
    void step()
    {
        sync.frame();
        engine.engine().processBlock();
    }
};

// --- FrameArea rig (as in test_pr_c0a_scene_bpm.cpp) ---
class RecordingHost final : public gui::ScreenHost
{
public:
    explicit RecordingHost(gui::ParamSource& source) : source_(source) {}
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

struct FrameRig
{
    edit::CommandBus bus;
    app::SettingsValues settings{};
    app::AppContext context;
    app::UiRouter router;
    std::unique_ptr<RecordingHost> host;
    FrameRig()
    {
        settings.attachProject(&bus);
        settings.set("scene.bpmPolicy", 0, 1.0f); // ASK
        context.bus = &bus;
        context.settings = &settings;
        host = std::make_unique<RecordingHost>(router.values());
        context.host = host.get();
        app::registerFrameArea(router, context);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0) { return router.command({id, a, b, 0}); }
    const model::Project& project() const { return bus.project(); }
    // Queue scene 1 (90 BPM vs project's 120): switches immediately after PR-B4B purge.
    void queueScene1()
    {
        auto proj = model::newProject();
        proj->scenes[0].bpm = 120.0;
        proj->scenes[1].bpm = 90.0;
        bus.replaceProject(std::move(proj));
        REQUIRE(cmd("scene.queue", 1, 0));
    }
};
} // namespace

TEST_CASE("PR-C0b: UtilitySync::frame increments posts when applying audio.stretchBackend",
          "[app][utility][pr-c0b][stretch]")
{
    UtilityRig rig;
    CHECK(rig.sync.wanted().stretchBackend == 0);
    CHECK(rig.engine.engine().stretchBank().selected() == std::string("wsola"));

    const auto idle = rig.sync.posts();
    rig.step(); // nothing changed: no post, stretch included
    CHECK(rig.sync.posts() == idle);

    rig.settings.set("audio.stretchBackend", 0, 1.0f); // PVOC
    const auto beforePvoc = rig.sync.posts();
    rig.step();
    CHECK(rig.sync.posts() - beforePvoc == 1); // the stretch backend application is counted in posts_
    CHECK(rig.engine.engine().stretchBank().selected() == std::string("pvoc"));
    CHECK(rig.engine.engine().stretchBank().installedName() == std::string("pvoc"));

    rig.step(); // unchanged again: the applied config short-circuits, posts_ stays
    CHECK(rig.sync.posts() == beforePvoc + 1);

    rig.settings.set("audio.stretchBackend", 0, 2.0f); // NONE
    const auto beforeNone = rig.sync.posts();
    rig.step();
    CHECK(rig.sync.posts() - beforeNone == 1);
    CHECK(rig.engine.engine().stretchBank().selected() == std::string("none"));

    rig.settings.set("audio.stretchBackend", 0, 0.0f); // back to WSOLA
    const auto beforeWsola = rig.sync.posts();
    rig.step();
    CHECK(rig.sync.posts() - beforeWsola == 1);
    CHECK(rig.engine.engine().stretchBank().selected() == std::string("wsola"));
}

TEST_CASE("PR-B4B: FrameArea switches immediately without sceneBpmPrompt and rejects purged commands",
          "[app][frame][pr-c0b][scene-bpm]")
{
    FrameRig rig;
    rig.queueScene1();
    CHECK(rig.project().settings.currentScene == 1);
    CHECK(rig.project().settings.currentPattern == 0);
    CHECK(rig.project().settings.tempo == 120.0);
    CHECK_FALSE(rig.cmd("scene.bpmPrompt.apply"));
    CHECK_FALSE(rig.cmd("scene.bpmPrompt.ignore"));
    CHECK_FALSE(rig.cmd("scene.bpmPrompt.cancel"));
}
