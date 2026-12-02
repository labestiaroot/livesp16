// The PLUGIN page's app side (app/views/track/PluginPage.cpp) over real plug-ins: the view follows the selected
// track's live instance; the encoders turn its parameters through the remote-controls page (SHIFT: slots 7–8, else
// fine); the host's pages of six for a plug-in without the extension; the org.sixteen.screen/2 canvas opens with the
// page, renders on request and hands over its dirty rectangles; input reaches it. BYPASS (plugin.bypass) is an undoable
// track value that reaches the live instrument without mounting it again and survives a save. A user SAVE / SAVE AS
// writes the live plug-in states first (app::Document's before-save hook → PluginHost::saveFor), with a knob turn the
// audio thread has not taken yet in them; one whose state cannot be written fails and says so.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/ModelParamSource.h"
#include "app/PluginHost.h"
#include "app/PowerHost.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/screens/plugin/PluginView.h"
#include "model/Project.h"
#include "params/Params.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"
#include "plugin/clap/StateFiles.h"
#include "services/store/Bundle.h"
#include "unit/plugin/PluginTestUtil.h"

#include "SynthCore.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
using gui::screens::PluginPageView;
using Status = PluginPageView::Status;
constexpr const char* kSynth = "org.freesp16.example-synth";
constexpr const char* kTestSynth = "test.synth.clap";

// Track 1 (0-based 0) of scene 1: the track the Track area's parts read without a shell. The engine here is not
// synced with the bus: it is told the type itself, so it renders the plug-in (and the plug-in hears its edits).
void makePlugin(edit::CommandBus& bus, app::EngineHost& audio, const std::string& id, const std::string& name)
{
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                 base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                                                 static_cast<double>(model::TrackType::Plugin)));
    audio.engine().router().setTrackParam(0, 0, engine::notes::TrackField::Type,
                                          static_cast<float>(model::TrackType::Plugin));
    REQUIRE(domain::plugins::setTrackPlugin(bus, 0, 0, id, name));
}

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("plugin-page-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen";
    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus ownBus;
    edit::CommandBus* bus = &ownBus;
    std::function<fs::path()> where = [this] { return bundle; };
    Rig()
    {
        fs::remove_all(dir);
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", clapDir / "example.clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_screen1_fixture.clap", clapDir / "screen1.clap");
    }
    ~Rig() { fs::remove_all(dir); }
    std::unique_ptr<app::PluginHost> host()
    {
        app::PluginHost::Options o;
        plugintest::setProbe(o.scan, CLAP_PROBE_TOOL);
        o.scan.workDir = dir.string();
        o.searchPaths = {clapDir.string()};
        o.background = false;
        o.autosaveMs = 1u << 30; // only the saves the test asks for
        return std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, *bus, where, o);
    }
    void blocks(int n = 2)
    {
        for (int k = 0; k < n; ++k)
            engine.engine().processBlock();
    }
    const model::PluginInstrument& slot() const { return bus->project().scenes[0].tracks[0].plugin; }
};

// The Track area's PLUGIN page part over a host, as the GUI reaches it.
struct Page
{
    app::AppContext ctx;
    std::unique_ptr<app::track::Shared> shared;
    std::unique_ptr<app::UiRouter> router;
    Page(edit::CommandBus& bus, app::PluginHost& host)
    {
        ctx.bus = &bus;
        ctx.plugins = &host;
        shared = std::make_unique<app::track::Shared>(ctx);
        router = std::make_unique<app::UiRouter>();
        app::track::registerPlugins(*router, *shared);
        app::track::registerPluginPage(*router, *shared);
    }
    ~Page() { router.reset(); } // the part lets go of the instance before the host goes
    const PluginPageView* view() const { return static_cast<const PluginPageView*>(router->view("plugin.page")); }
    bool command(std::string_view id, int a = 0, int b = 0, int c = 0) const { return router->command({id, a, b, c}); }
};
} // namespace

TEST_CASE("plugin page: the encoders turn the live plug-in's remote-controls page; SHIFT turns slots 7 and 8",
          "[app][plugin][page]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    const auto* v = page.view();
    REQUIRE(v != nullptr);
    CHECK(v->status == Status::None); // a SAMPLE track
    CHECK_FALSE(page.command("plugin.turn", 0, 1, 0));

    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    host->frame(0, 0, -1);
    page.router->frame(0);
    v = page.view();
    REQUIRE(v->status == Status::Live);
    CHECK(v->name == "Example Synth");
    CHECK(v->vendor == "freesp16 SDK");
    CHECK(v->pages == 1);
    CHECK(v->pageName == "Main");
    CHECK(v->slots[0].name == "Wave");
    CHECK(v->slots[0].stepped);
    CHECK(v->slots[1].name == "Cutoff");
    CHECK(v->slots[5].name == "Volume");
    CHECK(v->slots[6].name == "Width");
    CHECK(v->slots[7].name == "Octave");
    CHECK(v->slots[7].bipolar);
    CHECK(v->shiftSlots);
    CHECK(v->hasScreen);
    CHECK_FALSE(v->screenOpen);
    auto& inst = host->tracks().node(0, 0)->instance();

    // Encoder 2 = Cutoff: 1/100 of its range per detent, the text as the plug-in writes it.
    const auto changes = v->changes;
    const auto cutoffText = std::string(v->slots[1].value);
    REQUIRE(page.command("plugin.turn", 1, 5, 0));
    CHECK(inst.value(sp16example::Cutoff) == Catch::Approx(4000.0 + 5 * 159.0));
    v = page.view();
    CHECK(v->changes != changes);
    CHECK(v->slots[1].value != cutoffText);
    CHECK(v->slots[1].norm == Catch::Approx((4795.0 - 100.0) / 15900.0));
    // SHIFT: encoder 1 turns slot 7 (Width); encoder 4 has no slot of its own there, so it turns finely.
    REQUIRE(page.command("plugin.turn", 0, 1, 1));
    CHECK(inst.value(sp16example::Width) == Catch::Approx(0.51));
    CHECK(inst.value(sp16example::Wave) == 0.0);
    REQUIRE(page.command("plugin.turn", 3, 10, 1)); // Release (1–4000 ms): 10 fine detents of 3.999
    CHECK(inst.value(sp16example::Release) == Catch::Approx(200.0 + 39.99));
    REQUIRE(page.command("plugin.turn", 3, 10, 0)); // 10 coarse detents of 39.99
    CHECK(inst.value(sp16example::Release) == Catch::Approx(200.0 + 39.99 + 399.9));
    CHECK_FALSE(page.command("plugin.page", 1, 0, 0)); // one page only
    CHECK_FALSE(page.command("plugin.turn", 2, 0, 0)); // no detents

    // Another track, or the plug-in removed: the view lets go.
    REQUIRE(domain::plugins::setTrackPlugin(*rig.bus, 0, 0, {}, {}));
    host->frame(16, 0, -1);
    page.router->frame(16);
    CHECK(page.view()->status == Status::None);
    CHECK_FALSE(page.command("plugin.turn", 1, 1, 0));
}

TEST_CASE("plugin page: the host's pages of six for a plug-in without remote controls; a missing plug-in says so",
          "[app][plugin][page]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, "no.such.plugin", "Gone");
    host->frame(0, 0, -1);
    const auto* v = page.view();
    REQUIRE(v->status == Status::Missing);
    CHECK(v->name == "Gone");
    CHECK(v->error == "NOT INSTALLED");

    REQUIRE(domain::plugins::setTrackPlugin(*rig.bus, 0, 0, kTestSynth, "Synth (CLAP notes)"));
    host->frame(16, 0, -1);
    page.router->frame(16);
    v = page.view();
    REQUIRE(v->status == Status::Live);
    CHECK(v->pages == 1);
    CHECK(v->slots[0].name == "Gain"); // the one automatable, writable, visible parameter
    CHECK(v->slots[1].name.empty());
    CHECK_FALSE(v->shiftSlots);
    CHECK_FALSE(v->hasScreen);
    auto& fx = plugintest::introspect(host->tracks().node(0, 0)->instance());
    fx.reset();
    REQUIRE(page.command("plugin.turn", 0, 10, 0));
    REQUIRE(page.command("plugin.turn", 0, 10, 1)); // no SHIFT slots: fine
    CHECK(host->tracks().node(0, 0)->instance().value(1) == Catch::Approx(1.0 + 0.2 + 0.02));
    CHECK_FALSE(page.command("plugin.turn", 1, 1, 0)); // an empty slot
    rig.blocks();
    CHECK(fx.gestures == 1); // one gesture for the turns
    page.router->frame(16 + plugin::clap::RemoteControls::kGestureEndMs);
    rig.blocks();
    CHECK(fx.gestures == 2); // ended after the pause
    REQUIRE(page.command("plugin.screen", 1));
    CHECK_FALSE(page.view()->screenOpen); // no canvas to open
}

TEST_CASE("plugin page: the canvas opens with the page, renders on request with its dirty rectangles, takes input",
          "[app][plugin][page][screen]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    host->frame(0, 0, -1);
    page.router->frame(0);
    REQUIRE(page.view()->status == Status::Live);
    CHECK_FALSE(page.command("plugin.touch", 0, 10, 10)); // closed: nothing to touch

    REQUIRE(page.command("plugin.screen", 1));
    const auto* v = page.view();
    REQUIRE(v->screenOpen);
    const auto opened = v->screen.serial;
    page.router->frame(100); // the first frame paints everything
    v = page.view();
    REQUIRE(v->screen.pixels != nullptr);
    CHECK(v->screen.width == SIXTEEN_SCREEN_DEFAULT_WIDTH);
    CHECK(v->screen.height == SIXTEEN_SCREEN_DEFAULT_HEIGHT);
    CHECK(v->screen.stride >= v->screen.width);
    CHECK(v->screen.serial == opened + 1);
    REQUIRE(v->screen.dirty.size() == 1);
    CHECK(v->screen.dirty[0].w == v->screen.width);
    CHECK(v->screen.pixels[0] == 0xff101418u);
    page.router->frame(200); // nothing asked for: the same picture
    CHECK(page.view()->screen.serial == opened + 1);

    // A parameter edit: the plug-in asks for a redraw from process(); one bar changes.
    REQUIRE(page.command("plugin.turn", 1, 100, 0));
    rig.blocks();
    page.router->frame(300);
    v = page.view();
    CHECK(v->screen.serial == opened + 2);
    REQUIRE(v->screen.dirty.size() == 1);
    CHECK(v->screen.dirty[0].x > 0);
    CHECK(v->screen.dirty[0].w < v->screen.width / 4);

    // The rotary and a touch reach the plug-in (they move its highlight: two bars change); a push it ignores.
    CHECK(page.command("plugin.selector", 1));
    page.router->frame(400);
    CHECK(page.view()->screen.dirty.size() == 2);
    CHECK(page.command("plugin.touch", 0, v->screen.width - 1, 10));
    CHECK_FALSE(page.command("plugin.push"));

    // The screen saver blanks the screen: nothing is drawn, so the plug-in is not asked to render until it wakes.
    app::PowerHost power(nullptr, nullptr, 500);
    page.ctx.power = &power;
    power.frame(500 + domain::PowerPolicy::kScreenSaverMs + 1000, nullptr);
    REQUIRE(power.dimmed());
    const auto shown = page.view()->screen.serial;
    REQUIRE(page.command("plugin.turn", 1, 50, 0));
    rig.blocks();
    page.router->frame(600);
    page.router->frame(700);
    CHECK(page.view()->screen.serial == shown);
    REQUIRE_FALSE(power.operation(800)); // the waking operation
    page.router->frame(900);
    CHECK(page.view()->screen.serial == shown + 1); // what it asked for meanwhile
    page.ctx.power = nullptr;

    // Leaving the page closes it; the next view starts over (a new serial run, drawn whole).
    REQUIRE(page.command("plugin.screen", 0));
    v = page.view();
    CHECK_FALSE(v->screenOpen);
    CHECK(v->screen.pixels == nullptr);
    CHECK_FALSE(page.command("plugin.selector", 1));
}

TEST_CASE("plugin page: an org.sixteen.screen/1 plug-in's knob bank names the encoders; its screen input switches it",
          "[app][plugin][page][screen]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, "test.screen1", "Screen one");
    host->frame(0, 0, -1);
    page.router->frame(0);
    const auto* v = page.view();
    REQUIRE(v->status == Status::Live);
    CHECK(v->hasScreen);
    CHECK(v->pages == 1);
    CHECK(v->pageName == "FILTER"); // the bank's tab
    CHECK(v->slots[0].name == "Cutoff");
    CHECK(v->slots[3].name == "Mode");
    CHECK(v->slots[5].name == "Pan");
    CHECK_FALSE(v->shiftSlots);
    REQUIRE(page.command("plugin.screen", 1));
    page.router->frame(100);
    v = page.view();
    REQUIRE(v->screenOpen);
    CHECK(v->screen.width == 780);
    CHECK(v->screen.height == 285);
    // A turn of the plug-in's own selector steps its tab: the encoders follow at once, without waiting for a frame.
    REQUIRE(page.command("plugin.selector", 1));
    v = page.view();
    CHECK(v->pageName == "FX");
    CHECK(v->slots[0].name == "Delay");
    CHECK(v->slots[1].name.empty());
    REQUIRE(page.command("plugin.turn", 0, 10, 0));
    CHECK(host->tracks().node(0, 0)->instance().value(16) == Catch::Approx(0.1 + 0.1));
    CHECK_FALSE(page.command("plugin.turn", 1, 1, 0)); // an empty knob
}

TEST_CASE("plugin page: BYPASS is an undoable track value that reaches the live instrument and survives a save",
          "[app][plugin][bypass]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth (CLAP notes)");
    host->frame(0, 0, -1);
    auto* node = host->tracks().node(0, 0);
    REQUIRE(node != nullptr);
    CHECK_FALSE(node->bypassed());

    app::ModelParamSource values(*rig.bus);
    REQUIRE(values.spec("plugin.bypass") != nullptr);
    const auto scope = static_cast<std::uint16_t>(0); // scene 1, track 1
    values.set("plugin.bypass", scope, 1.0f);
    CHECK(rig.slot().bypass);
    host->frame(16, 0, -1);
    CHECK(host->tracks().node(0, 0) == node); // the same instance: not mounted again
    CHECK(node->bypassed());
    CHECK(host->tracks().ref(0, 0)->bypass);
    REQUIRE(rig.bus->undo());
    CHECK_FALSE(rig.slot().bypass);
    host->frame(32, 0, -1);
    CHECK_FALSE(node->bypassed());
    REQUIRE(rig.bus->redo());
    host->frame(48, 0, -1);
    CHECK(node->bypassed());

    // Saved and opened again: still bypassed, and a plug-in mounted from it starts bypassed.
    REQUIRE(doc.save().ok());
    auto opened = services::store::openBundle(doc.bundle());
    REQUIRE(opened);
    CHECK(opened.value().project->scenes[0].tracks[0].plugin.bypass);
    CHECK_FALSE(opened.value().project->scenes[0].tracks[1].plugin.bypass);
    host.reset();
    rig.blocks(4);
    rig.engine.bridge().collect();
    host = rig.host(); // a host that mounts the project afresh: bypassed from the start
    host->frame(64, 0, -1);
    REQUIRE(host->tracks().node(0, 0) != nullptr);
    CHECK(host->tracks().node(0, 0)->bypassed());
    doc.setBeforeSave({});
}

TEST_CASE("plugin page: a user SAVE writes the live plug-in states first; SAVE AS takes them along",
          "[app][plugin][save]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    doc.setBeforeSave([&host](const fs::path& b) { return host->saveFor(b); });
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth (CLAP notes)");
    host->frame(0, 0, -1);
    auto& inst = host->tracks().node(0, 0)->instance();
    const auto savedId = [&](const fs::path& bundle)
    {
        auto opened = services::store::openBundle(bundle);
        REQUIRE(opened);
        return opened.value().project->scenes[0].tracks[0].plugin.state;
    };

    // The first SAVE of a new project, right after a knob turn: the state goes into the new bundle with it.
    REQUIRE(inst.setValue(1, 0.5));
    rig.blocks();
    REQUIRE(doc.save().ok());
    const auto first = savedId(doc.bundle());
    CHECK(first.rfind("sha256:", 0) == 0);
    CHECK(first == rig.slot().state);
    CHECK(fs::is_regular_file(plugin::clap::StateStore((doc.bundle() / "plugins").string()).pathOf(first)));
    CHECK_FALSE(doc.bus().dirty()); // nothing left for later

    // SAVE again right after another turn (no autosave in between): the new state, not the old one.
    REQUIRE(inst.setValue(1, 0.25));
    rig.blocks();
    REQUIRE(doc.save().ok());
    const auto second = savedId(doc.bundle());
    CHECK(second != first);
    CHECK(fs::is_regular_file(plugin::clap::StateStore((doc.bundle() / "plugins").string()).pathOf(second)));

    // SAVE AS: the state the project names is in the new bundle too; the old file keeps its own.
    const auto copy = doc.projectsDir() / "Copy.sixteen";
    REQUIRE(doc.saveAs(copy).ok());
    CHECK(doc.bundle() == copy);
    CHECK(savedId(copy) == second);
    CHECK(fs::is_regular_file(plugin::clap::StateStore((copy / "plugins").string()).pathOf(second)));
    auto reopened = plugin::clap::StateStore((copy / "plugins").string()).get(second);
    CHECK(reopened); // whole and verified against its id
    doc.setBeforeSave({});
}

TEST_CASE("plugin page: a user SAVE right after a knob turn, with no audio block in between, keeps it",
          "[app][plugin][save][queued]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    doc.setBeforeSave([&host](const fs::path& b) { return host->saveFor(b); });
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, kSynth, "Example Synth");
    host->frame(0, 0, -1);
    REQUIRE(doc.save().ok()); // a bundle
    rig.blocks();
    REQUIRE(page.command("plugin.turn", 2, 25, 0)); // Attack, queued for the audio thread
    const double turned = host->tracks().node(0, 0)->instance().value(sp16example::Attack);
    REQUIRE(turned != 5.0);
    REQUIRE(doc.save().ok()); // SAVE in the same frame: nothing rendered the turn yet
    auto opened = services::store::openBundle(doc.bundle());
    REQUIRE(opened);
    const auto id = opened.value().project->scenes[0].tracks[0].plugin.state;
    auto st = plugin::clap::StateStore((doc.bundle() / "plugins").string()).get(id);
    REQUIRE(st);
    auto check = plugin::clap::Instance::create(rig.libraries, (rig.clapDir / "example.clap").string(), kSynth,
                                                plugin::clap::Role::Instrument);
    REQUIRE(check);
    REQUIRE(check.value()->loadState(st.value()));
    CHECK(check.value()->value(sp16example::Attack) == Catch::Approx(turned));
    doc.setBeforeSave({});
}
TEST_CASE("plugin page: a SAVE whose plug-in state cannot be written fails and says why; the file keeps its own",
          "[app][plugin][save]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    doc.setBeforeSave([&host](const fs::path& b) { return host->saveFor(b); });
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth (CLAP notes)");
    host->frame(0, 0, -1);
    auto& inst = host->tracks().node(0, 0)->instance();
    REQUIRE(inst.setValue(1, 0.5));
    rig.blocks();
    REQUIRE(doc.save().ok());
    const auto saved = rig.slot().state;

    // The store cannot take a state now (its folder is a file).
    const fs::path plugins = doc.bundle() / "plugins";
    fs::remove_all(plugins);
    std::ofstream(plugins) << "x";
    REQUIRE(inst.setValue(1, 0.25));
    rig.blocks();
    const auto r = doc.save();
    REQUIRE_FALSE(r.ok());
    CHECK_FALSE(r.error().message.empty());
    auto opened = services::store::openBundle(doc.bundle());
    REQUIRE(opened);
    CHECK(opened.value().project->scenes[0].tracks[0].plugin.state == saved); // not a state that is not there

    // The turn is not lost: once the store can take it, the next SAVE writes it.
    fs::remove(plugins);
    REQUIRE(doc.save().ok());
    opened = services::store::openBundle(doc.bundle());
    REQUIRE(opened);
    const auto id = opened.value().project->scenes[0].tracks[0].plugin.state;
    CHECK(id != saved);
    auto st = plugin::clap::StateStore(plugins.string()).get(id);
    REQUIRE(st);
    auto check = plugin::clap::Instance::create(rig.libraries, (rig.clapDir / "synth.clap").string(), kTestSynth,
                                                plugin::clap::Role::Instrument);
    REQUIRE(check);
    REQUIRE(check.value()->loadState(st.value()));
    CHECK(check.value()->value(1) == 0.25);
    doc.setBeforeSave({});
}
TEST_CASE("plugin page: OPEN mounts the project's own state, also where the one before held the same plug-in and state",
          "[app][plugin][save]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    doc.setBeforeSave([&host](const fs::path& b) { return host->saveFor(b); });
    makePlugin(*rig.bus, rig.engine, kTestSynth, "Synth (CLAP notes)");
    host->frame(0, 0, -1);
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.5));
    rig.blocks();
    REQUIRE(doc.save().ok()); // Song: gain 0.5
    const auto song = doc.bundle();
    REQUIRE(doc.saveAs(doc.projectsDir() / "Copy.sixteen").ok()); // the copy names the same state
    // Turned in the copy and not saved, then the user goes back to Song (discarding the turn).
    REQUIRE(host->tracks().node(0, 0)->instance().setValue(1, 0.25));
    rig.blocks();
    REQUIRE(doc.open(song).ok());
    REQUIRE(rig.slot().state == host->tracks().ref(0, 0)->stateFile);
    for (std::uint32_t now = 16; now < 200; now += 16)
    {
        rig.blocks();
        host->frame(now, 0, -1);
    }
    REQUIRE(host->tracks().live(0, 0));
    CHECK(host->tracks().node(0, 0)->instance().value(1) == 0.5); // Song's own state, not the copy's live turn
    CHECK(host->save() == 0);                                     // nothing of the copy written into Song
    doc.setBeforeSave({});
}
#endif
