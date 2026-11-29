// RENDER AUDIO through the router: the "render" view's host renders the current pattern (MIX) and a stem on offline
// engines in the frame hook and writes the WAV files into RenderedAudio; render.* preferences are router values;
// refusals report why; TO TRACK puts the files on the free tracks, the samples load, one undo step.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"

#include "gui/screens/render/RenderHost.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <filesystem>

namespace fs = std::filesystem;

TEST_CASE("Frame area: RENDER AUDIO writes the batch's files")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "frame-render";
    fs::remove_all(dir);
    fs::create_directories(dir);
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = 16;
    doc.bus().replaceProject(std::move(p));
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);

    const auto* view = static_cast<const gui::screens::RenderView*>(router.view("render"));
    REQUIRE(view != nullptr);
    REQUIRE(view->host != nullptr);
    auto& host = *view->host;
    auto& values = router.values();
    REQUIRE(values.spec("render.bitDepth") != nullptr);
    CHECK(values.get("render.bitDepth", 0) == 1.0f); // 24-bit
    values.set("render.bitDepth", 0, 0.0f);         // 16-bit

    gui::screens::RenderRequest req;
    CHECK_FALSE(host.start(req));
    CHECK_FALSE(host.status().error.empty());
    req.mix = true;
    req.destination = 1;
    CHECK_FALSE(host.start(req)); // no external location
    req.destination = 0;
    req.arrangement = true;
    CHECK_FALSE(host.start(req)); // the arrangement is empty
    req.arrangement = false;
    req.tracks = 1u << 2; // + track 3
    REQUIRE(host.start(req));
    CHECK(host.status().busy);
    CHECK(host.status().count == 2);
    CHECK_FALSE(host.start(req)); // busy
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
        router.frame(frame);
    const auto& s = host.status();
    CHECK_FALSE(s.busy);
    CHECK_FALSE(s.failed);
    CHECK(s.written == 2);
    CHECK(s.finished == 1);
    CHECK(s.bars == 1.0);
    CHECK(s.bpm == Catch::Approx(120.0));
    REQUIRE(fs::exists(dir / "RenderedAudio" / "Untitled_01_01_1.wav"));
    REQUIRE(fs::exists(dir / "RenderedAudio" / "Untitled_01_01_T03_1.wav"));
    CHECK(fs::file_size(dir / "RenderedAudio" / "Untitled_01_01_1.wav") == 44 + 88200 * 4); // 16-bit stereo, 1 bar
    CHECK(s.lastFile.find("T03") != std::string::npos);

    // Cancel stops the batch.
    REQUIRE(host.start(req));
    host.cancel();
    router.frame(0);
    CHECK_FALSE(host.status().busy);
    CHECK(host.status().cancelled);
    CHECK(host.status().finished == 2);
}

TEST_CASE("Frame area: RENDER AUDIO TO TRACK")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "frame-render-to-track";
    fs::remove_all(lib);
    fs::create_directories(lib);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::EngineHost engine(2, 0, 44100.0);
    samples.attach(engine);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = 16;
    p->samples.push_back(model::SampleRef {"sha256:x", "$Lib/x.wav", "x", {}});
    p->scenes[0].tracks[0].playback.sample = "sha256:x"; // track 1 is taken: the file goes to track 2
    bus.replaceProject(std::move(p));
    const auto original = bus.project();

    app::AppContext context;
    context.bus = &bus;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& host = *static_cast<const gui::screens::RenderView*>(router.view("render"))->host;

    gui::screens::RenderRequest req;
    req.mix = true;
    req.destination = 2;
    REQUIRE(host.start(req));
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
        router.frame(frame);
    REQUIRE_FALSE(host.status().failed);
    CHECK(host.status().written == 1);
    const auto& t2 = bus.project().scenes[0].tracks[1];
    REQUIRE_FALSE(t2.playback.sample.empty());
    const auto* ref = bus.project().sample(t2.playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(ref->path == "$Lib/RenderedAudio/Untitled_01_01_1.wav");
    CHECK(ref->id.rfind("sha256:", 0) == 0);
    bool loaded = false;
    for (int i = 0; i < 2000 && ! loaded; ++i)
    {
        samples.workers().drain();
        samples.frame();
        loaded = samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {1}) != nullptr;
    }
    CHECK(loaded);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // Every SAMPLE track taken: refused before rendering.
    auto full = std::make_unique<model::Project>(bus.project());
    for (auto& t : full->scenes[0].tracks)
        t.playback.sample = "sha256:x";
    bus.replaceProject(std::move(full));
    CHECK_FALSE(host.start(req));
    CHECK(host.status().error == "Not enough empty tracks");
    bus.setApplyHook({});
    samples.detach();
}
