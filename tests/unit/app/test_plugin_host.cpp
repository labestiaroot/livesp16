// app/PluginHost: the project's PLUGIN tracks become mounted plug-ins (the binary from a scan of the search path, the
// state from the bundle's plugins/ store); the engine's scene window decides which are live; a plug-in that is not
// installed stays unmounted; autosave writes a changed state and records its id in the project without an undo step;
// a track that is no longer a PLUGIN track is unmounted; a reopened project mounts the saved state. PLUGIN FX slots the
// same way (a type change away keeps the plug-in in the slot with its state of then; an undoable state remounts it),
// SELECT EFFECT PLUGIN and the effect panel's keys over the plug-in's page, and a slot's EDITOR (the fixture's /2
// screen: opened, rendered by the frame hook, its input, closed once no effect page shows it).
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/PowerHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "app/views/track/TrackShared.h"
#include "base/os/DynLib.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "engine/scene/SceneImage.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/screens/effects/FxPluginView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "model/Project.h"
#include "params/Params.h"
#include "unit/plugin/PluginTestUtil.h"

#include "fixtures/clap/FixtureProbe.h"

#include "plugin/clap/StateFiles.h"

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
    app::EngineHost engine{2, 0, 44100.0};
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
        o.sessionFolder = (dir / "session").string();
        return o;
    }
    std::unique_ptr<app::PluginHost> host(bool background = false)
    {
        return std::make_unique<app::PluginHost>(
            libraries, engine.bridge(), 44100.0, bus, [this] { return bundle; }, options(background));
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
        CHECK(tracks.live(5, kTrack)); // Multi-Rack: all populated racks stay live concurrently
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
        CHECK(fs::is_regular_file(plugin::clap::StateStore((rig.dir / "session").string()).pathOf(saved)));
        CHECK_FALSE(fs::exists(rig.bundle / "plugins")); // the bundle gets states from a SAVE only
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
    rig.bus.replaceProject(withPlugin(model::Project{}, 0, kTrack, "test.synth.clap", saved));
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
    REQUIRE(host->scanned());           // asking for the list started the scan
    REQUIRE(view->plugins.size() >= 2); // the fixture's instruments, A→Z
    for (std::size_t i = 1; i < view->plugins.size(); ++i)
    {
        auto lower = [](std::string_view v)
        {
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

namespace
{
// PLUGIN FX slots: the effect fixture next to the instrument.
struct FxRig : Rig
{
    FxRig() { fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap", clapDir / "effects.clap"); }
    const model::EffectSlot& fx(int slot, int scene, int track = kTrack) const
    {
        return domain::fxSlotOf(bus.project(), slot, scene, track);
    }
    // The current scene's FX settings into the engine (what EngineSync installs on an edit), then one block.
    void block()
    {
        auto image = engine::scene::buildSceneImage(bus.project(), 0, engine.engine().fx());
        engine.bridge().prefetchFxScene(image->fx);
        REQUIRE(engine.bridge().install(engine::bridge::InstallKind::Scene, 0, 0, std::move(image)));
        for (int k = 0; k < 4; ++k)
            engine.engine().processBlock();
    }
};

std::unique_ptr<model::Project> withFxPlugin(const model::Project& from, int slot, int scene, int track, std::string id,
                                             std::string state = {})
{
    auto p = std::make_unique<model::Project>(from);
    auto& s = const_cast<model::EffectSlot&>(domain::fxSlotOf(*p, slot, scene, track));
    s.type = model::EffectType::Plugin;
    s.params[5] = 1.0;
    s.plugin.id = std::move(id);
    s.plugin.state = std::move(state);
    return p;
}
} // namespace

TEST_CASE("PluginHost: PLUGIN FX slots are mounted from the project; their states autosave without an undo step")
{
    FxRig rig;
    const int fx1 = engine::fxbank::insertSlot(kTrack, 0);
    auto p = withFxPlugin(rig.bus.project(), 0, 0, kTrack, "test.stereo"); // FX1
    p = withFxPlugin(*p, 3, 0, 0, "test.mono");                            // MASTER
    p = withFxPlugin(*p, 2, 4, 0, "test.stereo");                          // SEND of scene 5
    p = withFxPlugin(*p, 1, 1, kTrack, "no.such.effect");                  // FX2 of scene 2
    rig.bus.replaceProject(std::move(p));

    std::string saved;
    {
        auto host = rig.host();
        std::uint32_t now = 0;
        host->frame(now, 0, -1);
        auto& fx = host->fx();
        CHECK(fx.live(0, fx1));
        CHECK(fx.live(0, engine::fxbank::kMasterSlot));
        CHECK(fx.mounted(4, engine::fxbank::kSendSlot));
        CHECK(fx.live(4, engine::fxbank::kSendSlot)); // global Send A shared at canonical scene 0
        CHECK(fx.node(4, engine::fxbank::kSendSlot) == fx.node(0, engine::fxbank::kSendSlot));
        CHECK_FALSE(fx.mounted(1, engine::fxbank::insertSlot(kTrack, 1)));
        rig.block();
        CHECK(rig.engine.engine().fxPlugin(0, fx1) == fx.node(0, fx1));
        CHECK(rig.engine.engine().fx().plugin(fx1) == fx.node(0, fx1));

        // An edit of the plug-in: its state is written once and its id recorded, without an undo step.
        CHECK(host->save() == 0);
        REQUIRE(fx.node(0, fx1)->instance().setValue(42, 60.0));
        rig.block(); // the slot runs the plug-in: the edit reaches it
        CHECK(host->save() >= 1);
        saved = rig.fx(0, 0).plugin.state;
        CHECK(saved.rfind("sha256:", 0) == 0);
        CHECK_FALSE(rig.bus.canUndo());
        auto* node = fx.node(0, fx1);
        host->frame(now += 16, 0, -1);
        CHECK(fx.node(0, fx1) == node); // its own record is not a reason to mount again

        // An undoable state (a preset loaded, say): the plug-in comes back with the old one on undo.
        REQUIRE(domain::setFxPluginState(rig.bus, 0, 0, kTrack, ""));
        host->frame(now += 16, 0, -1);
        CHECK(fx.node(0, fx1) != node);
        CHECK(fx.ref(0, fx1)->stateFile.empty());
        REQUIRE(rig.bus.undo());
        CHECK(rig.fx(0, 0).plugin.state == saved);
        host->frame(now += 16, 0, -1);
        CHECK(fx.ref(0, fx1)->stateFile == saved);

        // An edit not autosaved yet, then the slot becomes CHORUS: unmounted, and the plug-in is kept in the slot
        // with its state of then; undo (PLUGIN again) mounts it with that state.
        REQUIRE(fx.node(0, fx1)->instance().setValue(42, 70.0));
        rig.block();
        REQUIRE(domain::selectFxType(rig.bus, 0, 0, kTrack, model::EffectType::Chorus));
        host->frame(now += 16, 0, -1);
        CHECK_FALSE(fx.mounted(0, fx1));
        CHECK(rig.fx(0, 0).plugin.id == "test.stereo");
        const auto kept = rig.fx(0, 0).plugin.state;
        CHECK(kept.rfind("sha256:", 0) == 0);
        CHECK(kept != saved);
        rig.block();
        CHECK(rig.engine.engine().fxPlugin(0, fx1) == nullptr);
        REQUIRE(rig.bus.undo());
        CHECK(rig.fx(0, 0).type == model::EffectType::Plugin);
        CHECK(rig.fx(0, 0).plugin.state == kept); // the undo kept the state recorded after the edit
        host->frame(now += 16, 0, -1);
        REQUIRE(fx.live(0, fx1));
        CHECK(fx.node(0, fx1)->instance().value(42) == 70.0);
        REQUIRE(fx.node(0, fx1)->instance().setValue(42, 60.0)); // back to the saved state for the reopen below
        rig.block();
        CHECK(host->save() >= 1);
        CHECK(rig.fx(0, 0).plugin.state == saved); // the same content, the same id
    }
    rig.engine.engine().processBlock();
    rig.engine.bridge().collect();

    // Reopened: the saved state comes back from the bundle.
    rig.bus.replaceProject(withFxPlugin(model::Project{}, 0, 0, kTrack, "test.stereo", saved));
    auto host = rig.host();
    host->frame(0, 0, -1);
    REQUIRE(host->fx().live(0, fx1));
    CHECK(host->fx().ref(0, fx1)->stateFile == saved);
    CHECK(host->fx().lastError().empty());
    CHECK(host->fx().node(0, fx1)->instance().value(42) == 60.0); // the state as the plug-in loaded it
}

TEST_CASE("PluginHost: SELECT EFFECT PLUGIN lists the effects; a choice makes the slot PLUGIN; the panel's keys turn "
          "the plug-in's page")
{
    FxRig rig;
    auto host = rig.host();
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    app::UiRouter router;
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);

    const auto* view = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
    REQUIRE(view != nullptr);
    REQUIRE(host->scanned());
    std::vector<std::string> names;
    int stereo = -1;
    for (std::size_t i = 0; i < view->plugins.size(); ++i)
    {
        names.emplace_back(view->plugins[i].name);
        if (view->plugins[i].id == "test.stereo")
            stereo = static_cast<int>(i);
        CHECK(view->plugins[i].id != "test.instrument"); // effects only
        CHECK(view->plugins[i].id != "test.synth.clap");
        CHECK(view->plugins[i].id != "test.unsupported"); // 6 channels
    }
    CHECK(names == std::vector<std::string>{"Mono gain", "Stereo gain"}); // A→Z
    REQUIRE(stereo >= 0);
    CHECK(view->current[0] == -1);

    // SELECT FX lists PLUGIN as a picker (it opens this list instead of choosing).
    const auto* grid = static_cast<const gui::popups::FxSelectView*>(router.view("fx.select"));
    REQUIRE(grid != nullptr);
    int pickers = 0;
    for (const auto& c : grid->insert)
        pickers += c.picker ? 1 : 0;
    CHECK(pickers == 1);
    CHECK(std::any_of(grid->send.begin(), grid->send.end(), [](const auto& c) { return c.picker; }));
    CHECK(std::any_of(grid->master.begin(), grid->master.end(), [](const auto& c) { return c.picker; }));

    // FX1 of track 1, scene 1: one undo step; the host mounts it.
    REQUIRE(router.command({"fx.pluginSelect", 0, 0, stereo}));
    CHECK(rig.fx(0, 0, 0).type == model::EffectType::Plugin);
    CHECK(rig.fx(0, 0, 0).plugin.id == "test.stereo");
    CHECK(rig.fx(0, 0, 0).plugin.name == "Stereo gain");
    CHECK(rig.fx(0, 0, 0).params[5] == 1.0); // MIX 100 %
    view = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
    CHECK(view->current[0] == stereo);
    host->frame(16, 0, -1);
    REQUIRE(host->fx().live(0, 0));

    // The panel: the plug-in's name and page; knobs 1–5 = the page, knob 6 = MIX.
    const auto* panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    REQUIRE(panel != nullptr);
    CHECK(panel->slots[0].name == "Stereo gain");
    CHECK(panel->slots[0].loaded);
    CHECK_FALSE(panel->slots[0].screen);
    CHECK(panel->slots[0].pageCount == 1);
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    REQUIRE(slots != nullptr);
    const auto& cols = slots->slots[0].columns;
    CHECK(cols[0] == "fx1.plugin.c1");
    CHECK(cols[5] == "fx1.plugin.mix");
    auto& values = router.values();
    const auto* gain = values.spec("fx1.plugin.c1");
    REQUIRE(gain != nullptr);
    CHECK(gain->label == "Gain");
    CHECK(values.spec("fx1.plugin.c2") == nullptr); // an empty slot of the page
    CHECK(values.get("fx1.plugin.c1", 0) == 25.0f);
    values.set("fx1.plugin.c1", 0, values.get("fx1.plugin.c1", 0) + gain->coarseStep * 4);
    CHECK(host->fx().node(0, 0)->instance().value(42) == 29.0); // stepped: one step a detent
    CHECK(values.get("fx1.plugin.mix", 0) == 1.0f);
    char text[32];
    CHECK(gain->formatValue(30.0f, text, sizeof text) > 0);
    CHECK_FALSE(router.command({"fx.plugin.editor", 0, 0, 1})); // no screen

    // NONE: the slot goes Off; undo brings the plug-in back.
    REQUIRE(router.command({"fx.pluginSelect", 0, 0, -1}));
    CHECK(rig.fx(0, 0, 0).type == model::EffectType::Off);
    host->frame(32, 0, -1);
    CHECK_FALSE(host->fx().mounted(0, 0));
    REQUIRE(rig.bus.undo());
    CHECK(rig.fx(0, 0, 0).type == model::EffectType::Plugin);
    CHECK_FALSE(router.command({"fx.pluginSelect", 0, 0, 99}));
}

namespace
{
// The shell as PluginFx sees it: the screen shown and the selection.
struct PageHost final : gui::ScreenHost
{
    PageHost() { page.id = "device.fx"; }
    using gui::ScreenHost::showToast;
    gui::ScreenSpec page{};
    gui::UiState ui;
    gui::EngineFeeds feeds_;
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    void showToast(std::string_view) override {}
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return *source; }
    const gui::ScreenSpec& current() const override { return page; }
    gui::ParamSource* source = nullptr;
};
} // namespace

TEST_CASE("PluginHost: a PLUGIN slot's EDITOR: the plug-in's screen opens, renders, takes its input, closes when no "
          "effect page shows it")
{
    FxRig rig;
    auto lib = base::os::DynLib::open((rig.clapDir / "effects.clap").string());
    REQUIRE(lib);
    auto* probe = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe")();
    REQUIRE(probe != nullptr);
    const int opens = probe->screenOpens, closes = probe->screenCloses, touches = probe->screenTouches;
    rig.bus.replaceProject(withFxPlugin(rig.bus.project(), 0, 0, 0, "test.mono")); // FX1 of track 1
    auto host = rig.host();
    PageHost page;
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    ctx.host = &page;
    app::UiRouter router;
    page.source = &router.values();
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);
    host->frame(0, 0, -1);
    REQUIRE(host->fx().live(0, 0));

    const auto* panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    REQUIRE(panel != nullptr);
    CHECK(panel->slots[0].screen);
    CHECK_FALSE(panel->slots[0].editor);
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    CHECK(slots->slots[0].columns[5] == "fx1.plugin.mix"); // SLOT MIX: knob 6 is MIX

    REQUIRE(router.command({"fx.plugin.editor", 0, 0, 1}));
    CHECK(probe->screenOpens == opens + 1);
    router.frame(100); // the frame hook renders it
    panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    CHECK(panel->slots[0].editor);
    REQUIRE(panel->pixels != nullptr);
    CHECK(panel->width == 64);
    CHECK(panel->height == 32);
    CHECK(panel->pixels[0] == 0xff323232u); // the gain's grey (25 · 2)
    CHECK(probe->screenRenders >= 1);
    // The EDITOR's image: the same pixels, a serial the first render moved, the rectangles it changed.
    CHECK(panel->image.pixels == panel->pixels);
    CHECK(panel->image.width == 64);
    CHECK(panel->image.height == 32);
    CHECK(panel->image.serial >= 3); // opened (+2: drawn whole), rendered (+1)
    CHECK_FALSE(panel->image.dirty.empty());
    slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    CHECK(slots->slots[0].columns[5] == "fx1.plugin.c6"); // EDITOR: knob 6 on the page's slot 6

    REQUIRE(router.command({"fx.plugin.touch", 0, 10, 20}));
    CHECK(probe->screenTouches == touches + 1);
    CHECK(probe->touchX == 10);
    CHECK(probe->touchY == 20);
    CHECK(router.command({"fx.plugin.selector", 0, 1, 0}));
    CHECK(router.command({"fx.plugin.selector", 1, 0, 0}));

    // The screen saver blanks the screen: the EDITOR is not rendered until it wakes.
    app::PowerHost power(nullptr, nullptr, 100);
    ctx.power = &power;
    power.frame(100 + domain::PowerPolicy::kScreenSaverMs + 1000, nullptr);
    REQUIRE(power.dimmed());
    const int renders = probe->screenRenders;
    router.frame(120);
    router.frame(160);
    CHECK(probe->screenRenders == renders);
    REQUIRE_FALSE(power.operation(170));
    router.frame(180);
    CHECK(probe->screenRenders == renders + 1);
    ctx.power = nullptr;

    page.page.id = "home"; // no effect page shows it: closed by the next frame
    router.frame(200);
    CHECK(probe->screenCloses == closes + 1);
    panel = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
    CHECK_FALSE(panel->slots[0].editor);
    CHECK(panel->pixels == nullptr);
    CHECK(panel->image.pixels == nullptr);
    CHECK_FALSE(router.command({"fx.plugin.touch", 0, 1, 1}));

    page.page.id = "device.fx";
    REQUIRE(router.command({"fx.plugin.editor", 0, 0, 1}));
    REQUIRE(router.command({"fx.plugin.editor", 0, 0, 0})); // SLOT MIX
    CHECK(probe->screenCloses == closes + 2);
}

TEST_CASE("PluginHost: a SEND or MASTER EDITOR stays open and shown across a track change; an insert's closes",
          "[app][plugin][editor]")
{
    FxRig rig;
    auto lib = base::os::DynLib::open((rig.clapDir / "effects.clap").string());
    REQUIRE(lib);
    auto* probe = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe")();
    REQUIRE(probe != nullptr);
    // MASTER and FX1 of track 1 hold the gain with a screen.
    rig.bus.replaceProject(withFxPlugin(*withFxPlugin(rig.bus.project(), 3, 0, 0, "test.mono"), 0, 0, 0, "test.mono"));
    auto host = rig.host();
    PageHost page;
    page.ui.selectedTrack = 1;
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    ctx.host = &page;
    app::UiRouter router;
    page.source = &router.values();
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);
    host->frame(0, 0, -1);
    REQUIRE(host->fx().live(0, engine::fxbank::kMasterSlot));
    const auto panel = [&] { return static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin")); };

    page.page.id = "device.fx";
    REQUIRE(router.command({"device.setScope", static_cast<int>(gui::screens::DeviceScope::Master), 0, 0}));
    REQUIRE(router.command({"fx.plugin.editor", 3, 0, 1}));
    router.frame(100);
    REQUIRE(panel()->slots[3].editor);
    const int closes = probe->screenCloses;
    page.ui.selectedTrack = 5; // MASTER belongs to no track: its EDITOR is the same one
    router.frame(200);
    CHECK(probe->screenCloses == closes);
    CHECK(panel()->slots[3].editor);
    CHECK(panel()->pixels != nullptr);
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    CHECK(slots->slots[3].columns[5] == "master.plugin.c6"); // knob 6 still on the page's slot 6
    REQUIRE(router.command({"fx.plugin.editor", 3, 4, 0}));  // its own toggle closes it from here
    CHECK(probe->screenCloses == closes + 1);
    CHECK_FALSE(panel()->slots[3].editor);

    page.ui.selectedTrack = 1;
    page.page.id = "device.fx";
    REQUIRE(router.command({"device.setScope", static_cast<int>(gui::screens::DeviceScope::Track), 0, 0}));
    REQUIRE(router.command({"fx.plugin.editor", 0, 0, 1}));
    router.frame(300);
    REQUIRE(panel()->slots[0].editor);
    page.ui.selectedTrack = 5; // an insert's: another track's slot shows, so it closes
    router.frame(400);
    CHECK(probe->screenCloses == closes + 2);
}

TEST_CASE("PluginHost: a plug-in that leaves its track or FX slot keeps the turns not autosaved yet for undo",
          "[app][plugin][undo]")
{
    FxRig rig;
    auto host = rig.host();
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    app::UiRouter router;
    app::track::Shared shared(ctx);
    app::track::registerPlugins(router, shared);
    app::track::registerEffects(router, shared);
    const auto indexOf = [](const auto& list, std::string_view id)
    {
        for (std::size_t i = 0; i < list.size(); ++i)
            if (list[i].id == id)
                return static_cast<int>(i);
        return -1;
    };
    const auto* tracks = static_cast<const gui::popups::PluginSelectView*>(router.view("plugin.select"));
    const auto* effects = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
    REQUIRE(tracks != nullptr);
    REQUIRE(effects != nullptr);
    const int midi = indexOf(tracks->plugins, "test.synth.midi"), mono = indexOf(effects->plugins, "test.mono");
    REQUIRE(midi >= 0);
    REQUIRE(mono >= 0);

    // Track 1 with the synth, FX1 with the stereo gain, both saved, then turned (no autosave since).
    rig.bus.replaceProject(
        withFxPlugin(*withPlugin(rig.bus.project(), 0, 0, "test.synth.clap"), 0, 0, 0, "test.stereo"));
    std::uint32_t now = 0;
    const auto frames = [&]
    {
        for (int k = 0; k < 3; ++k)
        {
            rig.block();
            host->frame(now += 16, 0, -1);
        }
    };
    frames();
    REQUIRE(host->tracks().live(0, 0));
    REQUIRE(host->fx().live(0, 0));
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.5));
    REQUIRE(host->fx().node(0, 0)->instance().setValue(42, 60.0));
    frames();
    REQUIRE(host->save() == 2);
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.3));
    REQUIRE(host->fx().node(0, 0)->instance().setValue(42, 70.0));
    frames();

    SECTION("TRACK TYPE away and back")
    {
        rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                         base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}),
                                                         static_cast<double>(model::TrackType::Sample)));
        frames();
        REQUIRE_FALSE(host->tracks().mounted(0, 0));
        REQUIRE(rig.bus.undo());
    }
    SECTION("SELECT PLUGIN another one, then undo")
    {
        REQUIRE(router.command({"plugin.select", 0, 0, midi}));
        frames();
        REQUIRE(host->tracks().ref(0, 0)->pluginId == "test.synth.midi");
        REQUIRE(rig.bus.undo());
    }
    SECTION("SELECT EFFECT PLUGIN another one, then undo")
    {
        REQUIRE(router.command({"fx.pluginSelect", 0, 0, mono}));
        frames();
        REQUIRE(host->fx().ref(0, 0)->pluginId == "test.mono");
        REQUIRE(rig.bus.undo());
    }
    frames();
    REQUIRE(host->tracks().live(0, 0));
    REQUIRE(host->fx().live(0, 0));
    CHECK(host->tracks().node(0, 0)->instance().value(1) == Catch::Approx(0.3));
    CHECK(host->fx().node(0, 0)->instance().value(42) == 70.0);
}

TEST_CASE("PluginHost: snapshotTrackStates and snapshotSceneStates preserve unsaved live CLAP states across copy "
          "without disk save",
          "[app][plugin][snapshot]")
{
    FxRig rig;
    rig.bundle.clear(); // No bundle on disk yet: states must survive purely in memory via held_!
    rig.bus.setApplyHook([&rig](const edit::ChangeSet& c, const model::Project& p) { rig.engine.sync().apply(c, p); });

    auto p = withPlugin(rig.bus.project(), 0, 0, "test.synth.clap");
    p = withFxPlugin(*p, 0, 0, 0, "test.stereo"); // FX1 on (S0, T0)
    p = withFxPlugin(*p, 1, 0, 0, "test.mono");   // FX2 on (S0, T0)
    p = withFxPlugin(*p, 2, 0, 0, "test.stereo"); // SEND on S0
    p = withFxPlugin(*p, 3, 0, 0, "test.mono");   // MASTER on S0
    rig.bus.replaceProject(std::move(p));

    auto host = rig.host();
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    ctx.engine = &rig.engine;
    app::UiRouter router;
    app::registerFrameArea(router, ctx);

    std::uint32_t now = 0;
    const auto pump = [&](int currentScene, int queuedScene = -1)
    {
        for (int k = 0; k < 4; ++k)
        {
            rig.engine.engine().processBlock();
            host->frame(now += 16, currentScene, queuedScene);
        }
    };
    pump(0);

    const int fx1Src = engine::fxbank::insertSlot(0, 0);
    const int fx2Src = engine::fxbank::insertSlot(0, 1);
    const int sendSlot = engine::fxbank::kSendSlot;
    const int masterSlot = engine::fxbank::kMasterSlot;

    REQUIRE(host->tracks().live(0, 0));
    REQUIRE(host->fx().live(0, fx1Src));
    REQUIRE(host->fx().live(0, fx2Src));
    REQUIRE(host->fx().live(0, sendSlot));
    REQUIRE(host->fx().live(0, masterSlot));

    // Modify live parameters on instrument and all FX slots without saving to disk.
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.25));
    REQUIRE(host->fx().node(0, fx1Src)->instance().setValue(42, 65.0));
    REQUIRE(host->fx().node(0, fx2Src)->instance().setValue(42, 35.0));
    REQUIRE(host->fx().node(0, sendSlot)->instance().setValue(42, 82.0));
    REQUIRE(host->fx().node(0, masterSlot)->instance().setValue(42, 18.0));
    pump(0);
    CHECK(rig.slot(0, 0).state.empty());
    CHECK(rig.fx(0, 0, 0).plugin.state.empty());
    CHECK_FALSE(fs::exists(rig.bundle));

    // OOB calls are safe no-ops.
    host->snapshotTrackStates(-1, 0);
    host->snapshotTrackStates(0, base::kTracks);
    host->snapshotSceneStates(-1);
    host->snapshotSceneStates(base::kScenes);

    // track.copyTo: (S0, T0) -> (S1, T3) snapshots track + FX1 + FX2 live states with 0 extra undo steps.
    const auto undoBefore = rig.bus.history().undoDepth();
    REQUIRE(router.command({"track.copyTo", 0 * base::kTracks + 0, 1 * base::kTracks + 3, 1}));
    CHECK(rig.bus.history().undoDepth() == undoBefore + 1);

    const std::string trackStateId = rig.slot(0, 0).state;
    const std::string fx1StateId = rig.fx(0, 0, 0).plugin.state;
    const std::string fx2StateId = rig.fx(1, 0, 0).plugin.state;
    CHECK(trackStateId.rfind("sha256:", 0) == 0);
    CHECK(fx1StateId.rfind("sha256:", 0) == 0);
    CHECK(fx2StateId.rfind("sha256:", 0) == 0);
    CHECK(rig.slot(1, 3).state == trackStateId);
    CHECK(rig.fx(0, 1, 3).plugin.state == fx1StateId);
    CHECK(rig.fx(1, 1, 3).plugin.state == fx2StateId);

    // Further live edit on source (S0, T0) before mounting destination must NOT leak into the cloned state.
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.9));
    REQUIRE(host->fx().node(0, fx1Src)->instance().setValue(42, 99.0));
    pump(1);

    const int fx1Dst = engine::fxbank::insertSlot(3, 0);
    const int fx2Dst = engine::fxbank::insertSlot(3, 1);
    REQUIRE(host->tracks().live(1, 3));
    REQUIRE(host->fx().live(1, fx1Dst));
    REQUIRE(host->fx().live(1, fx2Dst));
    CHECK(host->tracks().node(1, 3)->instance().value(1) == Catch::Approx(0.25));
    CHECK(host->fx().node(1, fx1Dst)->instance().value(42) == 65.0);
    CHECK(host->fx().node(1, fx2Dst)->instance().value(42) == 35.0);

    // scene.copyTo: S0 -> S2 snapshots latest (0.9 / 99.0) + SEND (82.0) + MASTER (18.0) without disk save.
    pump(0);
    REQUIRE(router.command({"scene.copyTo", 0, 2, 0}));
    CHECK(rig.fx(2, 2, 0).plugin.state.rfind("sha256:", 0) == 0);
    CHECK(rig.fx(3, 2, 0).plugin.state.rfind("sha256:", 0) == 0);
    pump(2);
    REQUIRE(host->tracks().live(2, 0));
    REQUIRE(host->fx().live(2, fx1Src));
    REQUIRE(host->fx().live(2, sendSlot));
    REQUIRE(host->fx().live(2, masterSlot));
    CHECK(host->tracks().node(2, 0)->instance().value(1) == Catch::Approx(0.9));
    CHECK(host->fx().node(2, fx1Src)->instance().value(42) == 99.0);
    CHECK(host->fx().node(2, sendSlot)->instance().value(42) == 82.0);
    CHECK(host->fx().node(2, masterSlot)->instance().value(42) == 18.0);
}

TEST_CASE("P0-3 (M-MR-12): Multi-Rack CLAP lifecycle across 4 Racks + shared Send A/B/Master & explicit unmount",
          "[app][plugin][multirack][p0-3][m-mr-12]")
{
    FxRig rig;
    auto p = model::newProject();
    const std::array<int, 4> racks{0, 1, 2, 5};
    for (int r : racks)
    {
        p = withPlugin(*p, r, 0, "test.synth.clap");
        p = withFxPlugin(*p, 0, r, 0, "test.stereo");
    }
    // Mount global Send A (160), Send B (164), and Master (168) on the project.
    {
        auto& sa = p->sendChainSlot(0);
        sa.type = model::EffectType::Plugin;
        sa.params[5] = 1.0;
        sa.plugin.id = "test.stereo";
        auto& sb = p->sendBChainSlot(0);
        sb.type = model::EffectType::Plugin;
        sb.params[5] = 1.0;
        sb.plugin.id = "test.mono";
        auto& ms = p->masterChainSlot(0);
        ms.type = model::EffectType::Plugin;
        ms.params[5] = 1.0;
        ms.plugin.id = "test.stereo";
    }
    rig.bus.replaceProject(std::move(p));

    auto host = rig.host();
    std::uint32_t now = 0;
    const auto pump = [&](int currentScene, int queuedScene = -1)
    {
        for (int k = 0; k < 4; ++k)
        {
            rig.engine.engine().processBlock();
            host->frame(now += 16, currentScene, queuedScene);
        }
    };
    pump(0);

    const int fx1Slot = engine::fxbank::insertSlot(0, 0);
    const int sendASlot = engine::fxbank::kSendASlotBase;
    const int sendBSlot = engine::fxbank::kSendBSlotBase;
    const int masterSlot = engine::fxbank::kMasterSlotBase;

    // All 4 Racks' CLAP instruments and Track FX are live simultaneously, plus 3 global FX slots.
    CHECK(host->tracks().liveCount() == 4);
    CHECK(host->fx().liveCount() == 7); // 4 per-rack Track FX + Send A + Send B + Master (no global duplicates!)
    std::array<void*, 4> instNodes{};
    std::array<void*, 4> fxNodes{};
    for (std::size_t i = 0; i < racks.size(); ++i)
    {
        const int r = racks[i];
        REQUIRE(host->tracks().live(r, 0));
        REQUIRE(host->fx().live(r, fx1Slot));
        instNodes[i] = host->tracks().node(r, 0);
        fxNodes[i] = host->fx().node(r, fx1Slot);
    }
    auto* sendANode = host->fx().node(0, sendASlot);
    auto* sendBNode = host->fx().node(0, sendBSlot);
    auto* masterNode = host->fx().node(0, masterSlot);
    REQUIRE(sendANode != nullptr);
    REQUIRE(sendBNode != nullptr);
    REQUIRE(masterNode != nullptr);

    // Switch UI/current scene across 0 -> 1 -> 2 -> 3 -> 5 -> 0: zero teardown, zero duplicates, zero clobbering!
    for (int targetScene : {1, 2, 3, 5, 0})
    {
        REQUIRE(rig.engine.bridge().post(
            engine::bridge::SwitchMsg{engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(targetScene), 0}));
        pump(targetScene, -1);
        REQUIRE(rig.engine.engine().currentScene() == targetScene);
        CHECK_FALSE(host->tracks().busy());
        CHECK_FALSE(host->fx().busy());
        CHECK(host->tracks().liveCount() == 4);
        CHECK(host->fx().liveCount() == 7);
        for (std::size_t i = 0; i < racks.size(); ++i)
        {
            const int r = racks[i];
            CHECK(host->tracks().live(r, 0));
            CHECK(host->fx().live(r, fx1Slot));
            CHECK(host->tracks().node(r, 0) == instNodes[i]);
            CHECK(host->fx().node(r, fx1Slot) == fxNodes[i]);
        }
        CHECK(host->fx().node(targetScene, sendASlot) == sendANode);
        CHECK(host->fx().node(targetScene, sendBSlot) == sendBNode);
        CHECK(host->fx().node(targetScene, masterSlot) == masterNode);
        CHECK(rig.engine.engine().fx().plugin(sendASlot) == sendANode);
        CHECK(rig.engine.engine().fx().plugin(sendBSlot) == sendBNode);
        CHECK(rig.engine.engine().fx().plugin(masterSlot) == masterNode);
    }

    // Explicit unmount of Rack 2 Track 0 + Send B executes atomic Detaching -> stepDown() -> retired cleanly.
    auto nextProj = std::make_unique<model::Project>(rig.bus.project());
    nextProj->scenes[2].tracks[0].type = model::TrackType::Sample;
    nextProj->sendBChainSlot(0) = {};
    rig.bus.replaceProject(std::move(nextProj));
    for (int k = 0; k < 16; ++k)
    {
        rig.engine.engine().processBlock();
        host->frame(now += 50, 0, -1);
    }
    CHECK_FALSE(host->tracks().busy());
    CHECK_FALSE(host->fx().busy());
    CHECK_FALSE(host->tracks().mounted(2, 0));
    CHECK_FALSE(host->fx().mounted(0, sendBSlot));
    CHECK(host->tracks().liveCount() == 3);
    CHECK(host->fx().liveCount() == 6);
    CHECK(host->tracks().live(0, 0));
    CHECK(host->tracks().live(1, 0));
    CHECK(host->tracks().live(5, 0));
}

TEST_CASE("PluginHost: BUG-13 snapshotChainStates preserves live CLAP parameter states across device.insert, "
          "device.move, and device.remove",
          "[app][plugin][snapshot][bug-13]")
{
    FxRig rig;
    rig.bundle.clear(); // No bundle on disk: states must survive purely in memory via held_!
    rig.bus.setApplyHook([&rig](const edit::ChangeSet& c, const model::Project& p) { rig.engine.sync().apply(c, p); });

    auto p = withFxPlugin(rig.bus.project(), 0, 0, 0, "test.stereo"); // (S0, T0) unit 0
    p = withFxPlugin(*p, 1, 0, 0, "test.mono");                       // (S0, T0) unit 1
    {
        auto& rackSlot0 = p->scenes[0].bus.chainSlot(0);
        rackSlot0.type = model::EffectType::Plugin;
        rackSlot0.params[5] = 1.0;
        rackSlot0.plugin.id = "test.stereo";
    }
    rig.bus.replaceProject(std::move(p));
    rig.engine.sync().installProject(rig.bus.project());

    auto host = rig.host();
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    ctx.engine = &rig.engine;
    app::UiRouter router;
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);

    std::uint32_t now = 0;
    const auto pump = [&](int count = 8, std::uint32_t dt = 50)
    {
        for (int k = 0; k < count; ++k)
        {
            rig.engine.engine().processBlock();
            host->frame(now += dt, 0, -1);
        }
    };
    pump(6, 16);

    const int u0 = engine::fxbank::insertSlot(0, 0);
    const int u1 = engine::fxbank::insertSlot(0, 1);
    const int u2 = engine::fxbank::insertSlot(0, 2);
    const int r0 = engine::fxbank::rackSlot(0, 0);
    const int r2 = engine::fxbank::rackSlot(0, 2);

    REQUIRE(host->fx().live(0, u0));
    REQUIRE(host->fx().live(0, u1));
    REQUIRE(host->fx().live(0, r0));

    // Edit live CLAP parameters without saving to disk.
    REQUIRE(host->fx().node(0, u0)->instance().setValue(42, 67.0));
    REQUIRE(host->fx().node(0, u1)->instance().setValue(42, 33.0));
    REQUIRE(host->fx().node(0, r0)->instance().setValue(42, 55.0));
    pump(4, 16);
    CHECK(rig.fx(0, 0, 0).plugin.state.empty());
    CHECK(rig.fx(1, 0, 0).plugin.state.empty());
    CHECK_FALSE(fs::exists(rig.bundle));

    // Find a built-in insert effect index (chorus) in fx.select for device.insert.
    const auto* sel = static_cast<const gui::popups::FxSelectView*>(router.view("fx.select"));
    REQUIRE(sel != nullptr);
    int chorusChoice = -1;
    for (std::size_t i = 0; i < sel->insert.size(); ++i)
        if (sel->insert[i].icon == "chorus")
            chorusChoice = static_cast<int>(i);
    REQUIRE(chorusChoice > 0);

    // 1. device.insert at Track unit 0 -> shifts unit 0 (67.0) -> unit 1, unit 1 (33.0) -> unit 2.
    REQUIRE(router.command({"device.insert", static_cast<int>(gui::screens::DeviceScope::Track), 0, chorusChoice}));
    CHECK(rig.bus.project().scenes[0].tracks[0].chainSlot(0).type == model::EffectType::Chorus);
    CHECK(rig.bus.project().scenes[0].tracks[0].chainSlot(1).plugin.id == "test.stereo");
    CHECK(rig.bus.project().scenes[0].tracks[0].chainSlot(2).plugin.id == "test.mono");
    pump(16, 50);
    REQUIRE(host->fx().live(0, u1));
    REQUIRE(host->fx().live(0, u2));
    CHECK(host->fx().node(0, u1)->instance().value(42) == Catch::Approx(67.0));
    CHECK(host->fx().node(0, u2)->instance().value(42) == Catch::Approx(33.0));

    // 2. Edit unit 1 live to 81.0 without disk save, then device.move unit 1 -> unit 2 (unit 2 -> unit 1, unit 1 ->
    // unit 2).
    REQUIRE(host->fx().node(0, u1)->instance().setValue(42, 81.0));
    pump(4, 16);
    REQUIRE(router.command({"device.move", static_cast<int>(gui::screens::DeviceScope::Track), 1, 2}));
    CHECK(rig.bus.project().scenes[0].tracks[0].chainSlot(1).plugin.id == "test.mono");
    CHECK(rig.bus.project().scenes[0].tracks[0].chainSlot(2).plugin.id == "test.stereo");
    pump(16, 50);
    REQUIRE(host->fx().live(0, u1));
    REQUIRE(host->fx().live(0, u2));
    CHECK(host->fx().node(0, u1)->instance().value(42) == Catch::Approx(33.0));
    CHECK(host->fx().node(0, u2)->instance().value(42) == Catch::Approx(81.0));

    // 3. device.remove unit 0 (Chorus) -> shifts unit 1 (33.0) -> unit 0 and unit 2 (81.0) -> unit 1.
    REQUIRE(router.command({"device.remove", static_cast<int>(gui::screens::DeviceScope::Track), 0, 0}));
    CHECK(rig.bus.project().scenes[0].tracks[0].chainSlot(0).plugin.id == "test.mono");
    CHECK(rig.bus.project().scenes[0].tracks[0].chainSlot(1).plugin.id == "test.stereo");
    pump(16, 50);
    REQUIRE(host->fx().live(0, u0));
    REQUIRE(host->fx().live(0, u1));
    CHECK(host->fx().node(0, u0)->instance().value(42) == Catch::Approx(33.0));
    CHECK(host->fx().node(0, u1)->instance().value(42) == Catch::Approx(81.0));

    // 4. Direct PluginHost::snapshotChainStates() on ChainTarget::Rack + OOB safety.
    host->snapshotChainStates(-1, domain::ChainTarget::Rack, 0);
    host->snapshotChainStates(base::kScenes, domain::ChainTarget::Rack, 0);
    host->snapshotChainStates(0, domain::ChainTarget::Rack, 0);
    CHECK(rig.bus.project().scenes[0].bus.chainSlot(0).plugin.state.rfind("sha256:", 0) == 0);
    REQUIRE(domain::moveDevice(rig.bus, 0, domain::ChainTarget::Rack, 0, 0, 2));
    pump(16, 50);
    REQUIRE(host->fx().live(0, r2));
    CHECK(host->fx().node(0, r2)->instance().value(42) == Catch::Approx(55.0));
}

TEST_CASE("PluginHost: BUG-11 CLAP plugins in non-legacy DeviceView chains (Track U3, Rack U1, Send B U0, Master U1)",
          "[app][plugin][deviceView][bug-11]")
{
    FxRig rig;
    auto lib = base::os::DynLib::open((rig.clapDir / "effects.clap").string());
    REQUIRE(lib);
    auto* probe = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe")();
    REQUIRE(probe != nullptr);

    auto opts = rig.options();
    opts.presetsFolder = (rig.dir / "presets").string();
    auto host = std::make_unique<app::PluginHost>(
        rig.libraries, rig.engine.bridge(), 44100.0, rig.bus, [&rig] { return rig.bundle; }, opts);
    PageHost page;
    page.page.id = "device.fx";
    app::AppContext ctx;
    ctx.bus = &rig.bus;
    ctx.plugins = host.get();
    ctx.engine = &rig.engine;
    ctx.host = &page;
    app::UiRouter router;
    page.source = &router.values();
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);

    // Trigger plugin scan and find "test.mono" (has screen) and "test.stereo".
    const auto* selView = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
    REQUIRE(selView != nullptr);
    REQUIRE(host->scanned());
    int monoIdx = -1, stereoIdx = -1;
    for (std::size_t i = 0; i < selView->plugins.size(); ++i)
    {
        if (selView->plugins[i].id == "test.mono")
            monoIdx = static_cast<int>(i);
        else if (selView->plugins[i].id == "test.stereo")
            stereoIdx = static_cast<int>(i);
    }
    REQUIRE(monoIdx >= 0);
    REQUIRE(stereoIdx >= 0);

    std::uint32_t now = 0;
    const auto pump = [&](int count = 6, std::uint32_t dt = 16)
    {
        for (int k = 0; k < count; ++k)
        {
            rig.block();
            host->frame(now += dt, 0, -1);
            router.frame(now);
        }
    };

    struct ChainCase
    {
        int scope; // gui::screens::DeviceScope
        domain::ChainAddress addr;
        std::string_view prefix;
        int pluginIdx;
        std::string_view pluginId;
        std::string_view pluginName;
        bool hasScreen;
    };
    const std::array<ChainCase, 4> cases = {{
        {static_cast<int>(gui::screens::DeviceScope::Track),
         {domain::ChainTarget::Track, 0, 2},
         "trk2",
         monoIdx,
         "test.mono",
         "Mono gain",
         true},
        {static_cast<int>(gui::screens::DeviceScope::Scene),
         {domain::ChainTarget::Rack, 0, 1},
         "rack1",
         stereoIdx,
         "test.stereo",
         "Stereo gain",
         false},
        {static_cast<int>(gui::screens::DeviceScope::SendB),
         {domain::ChainTarget::Send, 1, 0},
         "sendb0",
         monoIdx,
         "test.mono",
         "Mono gain",
         true},
        {static_cast<int>(gui::screens::DeviceScope::Master),
         {domain::ChainTarget::Master, 0, 1},
         "mst1",
         stereoIdx,
         "test.stereo",
         "Stereo gain",
         false},
    }};

    for (const auto& tc : cases)
    {
        CAPTURE(tc.prefix, tc.pluginId);
        page.page.id = "device.fx";
        REQUIRE(router.command({"device.setScope", tc.scope, 0, 0}));
        REQUIRE(router.command({"device.selectUnit", tc.scope, static_cast<int>(tc.addr.unitIndex), 1}));

        const auto* dv0 = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
        REQUIRE(dv0 != nullptr);
        const int gSlot = domain::toGlobalFxSlot(tc.addr);
        REQUIRE(dv0->globalSlot == gSlot);
        const auto changesBefore = dv0->changes;

        // Host via device.pluginSelect.
        REQUIRE(router.command({"device.pluginSelect", tc.scope, static_cast<int>(tc.addr.unitIndex), tc.pluginIdx}));
        pump();

        REQUIRE(host->fx().live(0, gSlot));
        const auto& modelSlot = domain::chainSlotOf(rig.bus.project(), 0, tc.addr);
        CHECK(modelSlot.type == model::EffectType::Plugin);
        CHECK(modelSlot.plugin.id == tc.pluginId);

        // FxPluginSelectView reports deviceCurrent (and sendBCurrent for Send B unit 0).
        const auto* psel = static_cast<const gui::popups::FxPluginSelectView*>(router.view("fx.pluginSelect"));
        REQUIRE(psel != nullptr);
        CHECK(psel->deviceCurrent == tc.pluginIdx);
        if (tc.addr.target == domain::ChainTarget::Send && tc.addr.busIndex == 1 && tc.addr.unitIndex == 0)
            CHECK(psel->sendBCurrent == tc.pluginIdx);

        // FxPluginView::device populates cleanly and fx.deviceSlot columns use chainColumns + SLOT MIX.
        const auto* pv = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
        REQUIRE(pv != nullptr);
        CHECK(pv->device.loaded);
        CHECK(pv->device.name == tc.pluginName);
        CHECK(pv->device.screen == tc.hasScreen);
        CHECK_FALSE(pv->device.editor);
        CHECK(pv->device.pageCount >= 1);
        CHECK(pv->device.presets.source != nullptr);

        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->changes != changesBefore);
        CHECK(dv->slot.effect == "plugin");
        CHECK(dv->slot.columns[0] == std::string(tc.prefix) + ".plugin.c1");
        CHECK(dv->slot.columns[5] == std::string(tc.prefix) + ".plugin.mix");

        // chainView reflects the same plugin columns.
        const auto* dc = static_cast<const gui::screens::DeviceChainView*>(router.view("device.chain"));
        REQUIRE(dc != nullptr);
        const gui::screens::DeviceChainScopeView* scv = tc.addr.target == domain::ChainTarget::Master  ? &dc->scopes[0]
                                                        : tc.addr.target == domain::ChainTarget::Rack  ? &dc->scopes[1]
                                                        : tc.addr.target == domain::ChainTarget::Track ? &dc->scopes[2]
                                                                                                       : &dc->sendB;
        CHECK(scv->slots[tc.addr.unitIndex].effect == "plugin");
        CHECK(scv->slots[tc.addr.unitIndex].name == tc.pluginName);
        CHECK(scv->slots[tc.addr.unitIndex].page1[0] == std::string(tc.prefix) + ".plugin.c1");

        // ParamSource spec + value get/set works for the chain slot key.
        const auto c1Key = std::string(tc.prefix) + ".plugin.c1";
        const auto* c1Spec = router.values().spec(c1Key);
        REQUIRE(c1Spec != nullptr);
        CHECK(c1Spec->label == "Gain");
        CHECK(router.values().get(c1Key, 0) == Catch::Approx(25.0f));
        router.values().set(c1Key, 0, 31.0f);
        CHECK(host->fx().node(0, gSlot)->instance().value(42) == Catch::Approx(31.0));

        // devicePresets() exposes PresetSource backed by presetChainFxSlot.
        const auto* presets = static_cast<const gui::screens::FxPresetsView*>(router.view("fx.presets"));
        REQUIRE(presets != nullptr);
        REQUIRE(presets->device != nullptr);
        CHECK(presets->device == pv->device.presets.source);
        auto pSlot = host->presetChainFxSlot(0, tc.addr);
        REQUIRE(pSlot != nullptr);
        gui::PresetInfo pInfo{};
        CHECK(presets->device->info(pInfo));
        std::vector<gui::PresetItem> pItems;
        std::uint64_t pToken = 0;
        REQUIRE(presets->device->list(pItems, pToken));
        std::string pMsg;
        const std::string presetName = std::string("ChainTest_") + std::string(tc.prefix);
        CHECK(presets->device->save(pToken, presetName, true, pMsg) == gui::PresetSource::Saved::Done);
        REQUIRE(presets->device->list(pItems, pToken));
        CHECK(pItems.size() >= 1);

        // device.plugin.page succeeds on the active chain engineSlot.
        CHECK(router.command({"device.plugin.page", gSlot, 0, 1}));

        // device.plugin.editor opens screen (when available), switches knob 6 to .c6, renders pixels, and closes
        // cleanly.
        if (tc.hasScreen)
        {
            const int opensBefore = probe->screenOpens;
            const int closesBefore = probe->screenCloses;
            REQUIRE(router.command({"device.plugin.editor", gSlot, 0, 1}));
            CHECK(probe->screenOpens == opensBefore + 1);
            pump(2);
            pv = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
            REQUIRE(pv != nullptr);
            CHECK(pv->device.editor);
            REQUIRE(pv->pixels != nullptr);
            CHECK(pv->width == 64);
            CHECK(pv->height == 32);

            dv = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
            REQUIRE(dv != nullptr);
            CHECK(dv->slot.columns[5] == std::string(tc.prefix) + ".plugin.c6");

            // Close via command c=0.
            REQUIRE(router.command({"device.plugin.editor", gSlot, 0, 0}));
            CHECK(probe->screenCloses == closesBefore + 1);
            pv = static_cast<const gui::screens::FxPluginView*>(router.view("fx.plugin"));
            CHECK_FALSE(pv->device.editor);
            CHECK(pv->pixels == nullptr);

            // Re-open, then verify changing active unit on device.fx auto-closes the editor on frame().
            REQUIRE(router.command({"device.plugin.editor", gSlot, 0, 1}));
            pump(1);
            REQUIRE(router.command({"device.selectUnit", tc.scope, 0, 1}));
            if (tc.addr.unitIndex == 0) // Send B U0 was already unit 0 -> switch scope away
                REQUIRE(router.command({"device.setScope", 0, 0, 0}));
            router.frame(now += 16);
            CHECK(probe->screenCloses == closesBefore + 2);
            REQUIRE(router.command({"device.setScope", tc.scope, 0, 0}));
            REQUIRE(router.command({"device.selectUnit", tc.scope, static_cast<int>(tc.addr.unitIndex), 1}));
        }
        else
        {
            CHECK_FALSE(router.command({"device.plugin.editor", gSlot, 0, 1}));
        }

        // Clearing via device.pluginSelect(..., -1) sets EffectType::Off and unmounts.
        REQUIRE(router.command({"device.pluginSelect", tc.scope, static_cast<int>(tc.addr.unitIndex), -1}));
        pump(6);
        CHECK(domain::chainSlotOf(rig.bus.project(), 0, tc.addr).type == model::EffectType::Off);
        CHECK_FALSE(host->fx().mounted(0, gSlot));
    }

    // Also test direct domain::selectChainFxPlugin mounts via PluginHost.
    const domain::ChainAddress rackU1{domain::ChainTarget::Rack, 2, 1};
    REQUIRE(domain::selectChainFxPlugin(rig.bus, 2, rackU1, "test.mono", "Mono gain",
                                        (rig.clapDir / "effects.clap").string()));
    pump(6);
    CHECK(host->fx().live(2, domain::toGlobalFxSlot(rackU1)));
}

TEST_CASE("PluginHost: the session store adopts the states a project names from its bundle and prunes stale states",
          "[app][plugin][session][d1.1]")
{
    Rig rig;
    const auto bytes = [](unsigned char c) { return std::vector<std::byte>(8, std::byte{c}); };
    const plugin::clap::StateStore bundleStore((rig.bundle / "plugins").string());
    const plugin::clap::StateStore session((rig.dir / "session").string());
    const auto inBundle = bundleStore.put(bytes(1)).value();
    const auto stale = session.put(bytes(2)).value(); // left by a previous project
    // A plug-in that is not installed: nothing mounts, the states are only files here.
    rig.bus.replaceProject(withPlugin(rig.bus.project(), 0, kTrack, "no.such.plugin", inBundle));
    auto host = rig.host();
    host->frame(0, 0, -1);
    CHECK(fs::is_regular_file(session.pathOf(inBundle))); // copied in: SAVE AS / bundle move stay independent
    CHECK_FALSE(fs::exists(session.pathOf(stale)));
    fs::remove_all(rig.bundle / "plugins");
    CHECK(host->store().get(inBundle)); // served from session store now
    const auto files = host->companions(rig.bus.project());
    CHECK(files.name == "plugins");
    REQUIRE(files.files.size() == 1);
    CHECK(files.files[0].first == plugin::clap::StateStore::fileNameOf(inBundle));
    CHECK(files.files[0].second == fs::path(session.pathOf(inBundle)));

    // OPEN of another project: the session follows it and drops unreferenced states.
    rig.bus.replaceProject(withPlugin(model::Project{}, 0, kTrack, "no.such.plugin"));
    host->frame(16, 0, -1);
    CHECK(session.ids().empty());
}
#endif
