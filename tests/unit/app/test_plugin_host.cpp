// app/PluginHost: the project's PLUGIN tracks become mounted plug-ins (the binary from a scan of the search path, the
// state from the bundle's plugins/ store); the engine's scene window decides which are live; a plug-in that is not
// installed stays unmounted; autosave writes a changed state and records its id in the project without an undo step;
// a track that is no longer a PLUGIN track is unmounted; a reopened project mounts the saved state.
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "gui/core/ScreenHost.h"
#include "gui/popups/PluginSelectView.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "unit/plugin/PluginTestUtil.h"

#include <catch_amalgamated.hpp>

#include <cctype>
#include <chrono>
#include <filesystem>
#include <thread>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
constexpr int kTrack = 2;

std::unique_ptr<model::Project> withPlugin(const model::Project& from, int scene, int track, std::string id,
                                           std::string state = {})
{
    auto p = std::make_unique<model::Project>(from);
    auto& t = p->scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    t.type = model::TrackType::Plugin;
    t.plugin.id = std::move(id);
    t.plugin.state = std::move(state);
    return p;
}

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("plugin-host-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen";
    plugin::clap::DsoRegistry libraries; // outlives the engine (its queues may still hold plug-ins)
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    Rig()
    {
        fs::remove_all(dir);
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        // Only the well-behaved fixture on the search path (the crash / hang fixtures sit next to it).
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
    }
    ~Rig() { fs::remove_all(dir); }
    app::PluginHost::Options options(bool background = false) const
    {
        app::PluginHost::Options o;
        plugintest::setProbe(o.scan, CLAP_PROBE_TOOL); // through qemu-arm in the armel check
        o.scan.workDir = dir.string();
        o.searchPaths = {clapDir.string()};
        o.background = background;
        o.autosaveMs = 1u << 30; // save() by hand
        return o;
    }
    std::unique_ptr<app::PluginHost> host(bool background = false)
    {
        return std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, bus, [this] { return bundle; },
                                                 options(background));
    }
    const model::PluginInstrument& slot(int scene, int track) const
    {
        return bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    }
};
} // namespace

TEST_CASE("PluginHost: PLUGIN tracks are mounted from the project; states autosave into the bundle")
{
    Rig rig;
    auto p = withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap");
    p = withPlugin(*p, 5, kTrack, "test.synth.clap");
    p = withPlugin(*p, 1, kTrack + 1, "no.such.plugin");
    rig.bus.replaceProject(std::move(p));

    std::string saved;
    {
        auto host = rig.host();
        std::uint32_t now = 0;
        host->frame(now, 0, -1);
        CHECK(host->scanned());
        auto& tracks = host->tracks();
        CHECK(tracks.live(0, kTrack));
        CHECK(tracks.mounted(5, kTrack));
        CHECK_FALSE(tracks.live(5, kTrack)); // not in the scene window
        CHECK_FALSE(tracks.mounted(1, kTrack + 1));
        CHECK_FALSE(host->lastError().empty());
        rig.engine.engine().processBlock();
        CHECK(rig.engine.engine().instrument(0, kTrack) == tracks.node(0, kTrack));

        host->frame(now += 16, 0, 5); // scene 6 queued: ready before the switch
        CHECK(tracks.live(5, kTrack));

        // Nothing changed: nothing written, the project untouched.
        CHECK(host->save() == 0);
        CHECK(rig.slot(0, kTrack).state.empty());
        // An edit of the plug-in: its state is written once and its id recorded, without an undo step.
        auto* node = tracks.node(0, kTrack);
        REQUIRE(node != nullptr);
        REQUIRE(node->instance().setValue(1, 0.5));
        rig.engine.engine().processBlock();
        CHECK(host->save() >= 1);
        saved = rig.slot(0, kTrack).state;
        CHECK(saved.rfind("sha256:", 0) == 0);
        CHECK(fs::is_directory(rig.bundle / "plugins"));
        CHECK_FALSE(rig.bus.canUndo());
        CHECK(rig.bus.dirty());
        host->frame(now += 16, 0, 5);
        CHECK(tracks.node(0, kTrack) == node); // its own write is not a reason to mount again

        // The track becomes a SAMPLE track: unmounted.
        auto q = std::make_unique<model::Project>(rig.bus.project());
        q->scenes[5].tracks[kTrack].type = model::TrackType::Sample;
        const auto keep = q->scenes[0].tracks[kTrack];
        rig.bus.replaceProject(std::move(q));
        host->frame(now += 16, 0, -1);
        CHECK_FALSE(tracks.mounted(5, kTrack));
        CHECK(tracks.mounted(0, kTrack));
        CHECK(rig.slot(0, kTrack) == keep.plugin);
        for (int k = 0; k < 8 && tracks.busy(); ++k)
        {
            rig.engine.engine().processBlock();
            host->frame(now += 3000, 0, -1);
        }
    }
    rig.engine.engine().processBlock();
    rig.engine.bridge().collect();

    // Reopened: the saved state comes back from the bundle.
    rig.bus.replaceProject(withPlugin(model::Project {}, 0, kTrack, "test.synth.clap", saved));
    auto host = rig.host();
    host->frame(0, 0, -1);
    REQUIRE(host->tracks().mounted(0, kTrack));
    CHECK(host->tracks().ref(0, kTrack)->stateFile == saved);
    CHECK(host->tracks().lastError().empty());
}

TEST_CASE("PluginHost: the scan runs in the background; slots wait for it")
{
    Rig rig;
    rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, kTrack, "test.synth.clap"));
    auto host = rig.host(true);
    std::uint32_t now = 0;
    host->frame(now, 0, -1);
    for (int k = 0; k < 1000 && ! host->scanned(); ++k)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        host->frame(now += 10, 0, -1);
    }
    REQUIRE(host->scanned());
    CHECK(host->tracks().live(0, kTrack));
}
TEST_CASE("PluginHost: SELECT PLUGIN lists the scanned instruments; a choice mounts it on the track")
{
    Rig rig;
    auto host = rig.host(); // the scan runs on the first request, synchronously here
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    app::UiRouter router;
    app::track::Shared shared(ctx);
    app::track::registerPlugins(router, shared);

    CHECK_FALSE(host->scanned());
    const auto* view = static_cast<const gui::popups::PluginSelectView*>(router.view("plugin.select"));
    REQUIRE(view != nullptr);
    REQUIRE(host->scanned()); // asking for the list started the scan
    REQUIRE(view->plugins.size() >= 2); // the fixture's instruments, A→Z
    for (std::size_t i = 1; i < view->plugins.size(); ++i)
    {
        auto lower = [](std::string_view v) {
            std::string t(v);
            for (auto& c : t)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return t;
        };
        CHECK(lower(view->plugins[i - 1].name) <= lower(view->plugins[i].name)); // A→Z without case
    }
    CHECK(view->current == -1);
    CHECK(view->currentName.empty());
    int synth = -1;
    for (std::size_t i = 0; i < view->plugins.size(); ++i)
        if (view->plugins[i].id == "test.synth.clap")
            synth = static_cast<int>(i);
    REQUIRE(synth >= 0);

    // TRACK TYPE = PLUGIN (track 1, scene 1), then SELECT PLUGIN: one undo step, and the host mounts it.
    auto p = std::make_unique<model::Project>(rig.bus.project());
    p->scenes[0].tracks[0].type = model::TrackType::Plugin;
    rig.bus.replaceProject(std::move(p));
    REQUIRE(router.command({"plugin.select", 0, 0, synth}));
    CHECK(rig.slot(0, 0).id == "test.synth.clap");
    CHECK(rig.slot(0, 0).name == "Synth (CLAP notes)");
    view = static_cast<const gui::popups::PluginSelectView*>(router.view("plugin.select"));
    CHECK(view->current == synth);
    CHECK(view->currentName == "Synth (CLAP notes)");
    host->frame(16, 0, -1);
    CHECK(host->tracks().mounted(0, 0));

    REQUIRE(router.command({"plugin.select", 0, 0, -1})); // NONE
    CHECK(rig.slot(0, 0).id.empty());
    host->frame(32, 0, -1);
    CHECK_FALSE(host->tracks().mounted(0, 0));
    REQUIRE(rig.bus.undo());
    CHECK(rig.slot(0, 0).id == "test.synth.clap");
    CHECK_FALSE(router.command({"plugin.select", 0, 0, 99}));
}
#endif
