// SystemArea extraTargets (CLAP Track + CLAP FX + MIDI CC 0..119), ribbon.assignExtra
// sync+persistence, catalogue targets keeping ParamSpec intact (#1841), path display and DELETE.
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/SettingsValues.h"
#include "app/StripLive.h"
#include "app/UiRouter.h"
#include "app/UtilitySync.h"
#include "app/views/Areas.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/FxEdits.h"
#include "domain/PluginState.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "engine/scene/SceneImage.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/UtilityView.h"
#include "model/Project.h"
#include "params/Params.h"
#include "plugin/clap/DsoRegistry.h"

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
#include "unit/plugin/PluginTestUtil.h"
#endif

#include <catch_amalgamated.hpp>

#include <filesystem>

namespace
{
using gui::screens::touchstrip::TouchStripView;

struct Fixture
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::AppContext context;
    app::UiRouter router;
    Fixture()
    {
        settings.attachProject(&bus);
        context.bus = &bus;
        context.settings = &settings;
        app::registerSystemArea(router, context);
    }
    const TouchStripView& strip() const
    {
        return *static_cast<const TouchStripView*>(router.view(gui::screens::touchstrip::kTouchStripView));
    }
};
} // namespace

TEST_CASE("SystemArea.extraTargets: CLAP Track + FX + MIDI CC 0..119 without plugins", "[app][ribbon][extra]")
{
    Fixture f;
    const auto& v = f.strip();
    // Without a PluginHost there are no CLAP entries, but MIDI CC 0..119 are always present.
    REQUIRE(v.extraTargets.size() >= 120);
    int midiCount = 0;
    for (const auto& t : v.extraTargets)
        if (t.group == "MIDI")
            ++midiCount;
    CHECK(midiCount == 120);
    // Catalogue targets intact: every catalogue target still has its ParamSpec strip flag.
    REQUIRE_FALSE(v.targets.empty());
    for (const auto& t : v.targets)
    {
        const auto* spec = params::find(t.key);
        REQUIRE(spec != nullptr);
        CHECK(spec->has(params::kStripTarget));
    }
    // Extra MIDI keys are canonical.
    bool foundCc74 = false;
    for (const auto& t : v.extraTargets)
        if (t.key == "midi.cc.74")
            foundCc74 = true;
    CHECK(foundCc74);
}

TEST_CASE("SystemArea.assignExtra: MIDI CC syncs, persists and keeps ParamSpec intact", "[app][ribbon][assignExtra]")
{
    Fixture f;
    // Find the MIDI CC 74 extra index.
    const auto& v0 = f.strip();
    int cc74 = -1;
    for (int i = 0; i < static_cast<int>(v0.extraTargets.size()); ++i)
        if (v0.extraTargets[i].key == "midi.cc.74")
            cc74 = i;
    REQUIRE(cc74 >= 0);

    REQUIRE(f.router.command({"ribbon.assignExtra", 0, 0, cc74}));
    const auto& item = f.bus.project().ribbon.user[0][0];
    CHECK(item.target == "midi.cc.74");
    CHECK(item.kind == 3);
    CHECK(item.ccNo == 74);
    CHECK(item.flags == 2u);
    const auto& v1 = f.strip();
    CHECK(v1.user[0][0].target == "midi.cc.74");
    CHECK(v1.user[0][0].path.find("CC 74") != std::string::npos);
    CHECK(v1.user[0][0].ccNo == 74);
    CHECK(v1.user[0][0].stepped);

    // UtilitySync carries the extra kind through without touching catalogue ParamSpecs (#1841).
    app::EngineHost engine(2, 0, 44100.0);
    app::UtilitySync sync(engine.bridge(), f.settings, &f.bus);
    sync.frame();
    const auto wanted = sync.wanted();
    CHECK(wanted.user[0][0].kind == 3);
    CHECK(wanted.user[0][0].ccNo == 74);
    // Catalogue target still resolves to its ParamId.
    REQUIRE(f.router.command({"ribbon.assignItem", 1, 0, 0}));
    sync.frame();
    const auto wanted2 = sync.wanted();
    CHECK(wanted2.user[1][0].kind == 0);
    CHECK(wanted2.user[1][0].target != -1);

    // Re-assigning the same extra is a no-op.
    CHECK_FALSE(f.router.command({"ribbon.assignExtra", 0, 0, cc74}));

    // Undo restores the previous extra assignment state.
    f.bus.undo(); // catalogue assign
    f.bus.undo(); // extra assign
    CHECK(f.bus.project().ribbon.user[0][0].target.empty());
}

TEST_CASE("TouchStripScreen paths: PLUGIN/FX/MIDI display and DELETE", "[app][ribbon][touchstrip]")
{
    Fixture f;
    namespace sys = domain::system;
    // MIDI CC path display (assignRibbonItem packs contiguously from index 0).
    const auto& v0 = f.strip();
    int cc10 = -1;
    for (int i = 0; i < static_cast<int>(v0.extraTargets.size()); ++i)
        if (v0.extraTargets[i].key == "midi.cc.10")
            cc10 = i;
    REQUIRE(cc10 >= 0);
    REQUIRE(f.router.command({"ribbon.assignExtra", 0, 0, cc10}));
    CHECK(f.strip().user[0][0].path == "MIDI \xE2\x80\xBA CC 10");

    // Catalogue path display in place 1.
    REQUIRE(f.router.command({"ribbon.assignItem", 0, 1, 0}));
    const auto catKey = std::string(f.strip().targets[0].key);
    const auto* spec = params::find(catKey);
    REQUIRE(spec != nullptr);
    CHECK(f.strip().user[0][1].path == std::string(spec->group) + " \xE2\x80\xBA " + std::string(spec->label));

    // DELETE place 0 removes and shifts place 1 up to place 0; undo restores.
    const auto secondTarget = f.strip().user[0][1].target;
    const auto firstTarget = f.strip().user[0][0].target;
    REQUIRE_FALSE(secondTarget.empty());
    REQUIRE(f.router.command({"ribbon.deleteItem", 0, 0}));
    CHECK(f.strip().user[0][0].target == secondTarget);
    CHECK(f.strip().user[0][1].target.empty());
    f.bus.undo();
    CHECK(f.strip().user[0][0].target == firstTarget);
    CHECK(f.strip().user[0][1].target == secondTarget);
    // DELETE both remaining items; further DELETE on empty fails.
    REQUIRE(f.router.command({"ribbon.deleteItem", 0, 1}));
    REQUIRE(f.router.command({"ribbon.deleteItem", 0, 0}));
    CHECK_FALSE(f.router.command({"ribbon.deleteItem", 0, 0}));
}

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
TEST_CASE("SystemArea.extraTargets: CLAP Track + CLAP FX + MIDI CC with live PluginHost",
          "[app][ribbon][extra][clap]")
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(base::os::tempDirectory()) / ("ribbon-extra-" + std::to_string(base::os::processId()));
    const fs::path clapDir = dir / "clap";
    const fs::path bundle = dir / "Song.sixteen";
    fs::remove_all(dir);
    fs::create_directories(clapDir);
    fs::create_directories(bundle);
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap", clapDir / "effect.clap");

    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    app::SettingsValues settings;
    settings.attachProject(&bus);

    app::PluginHost::Options opts;
    plugintest::setProbe(opts.scan, CLAP_PROBE_TOOL);
    opts.scan.workDir = dir.string();
    opts.searchPaths = {clapDir.string()};
    opts.background = false;
    opts.autosaveMs = 1u << 30;
    opts.sessionFolder = (dir / "session").string();
    auto host = std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, bus,
                                                  [&bundle] { return bundle; }, opts);

    // Mount CLAP instrument on scene 0 track 0, and CLAP FX on insert FX1 (track 0, unit 0).
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                 base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                                                 static_cast<double>(model::TrackType::Plugin)));
    REQUIRE(domain::plugins::setTrackPlugin(bus, 0, 0, "test.synth.clap", "Behaviour Synth"));
    REQUIRE(domain::selectFxPlugin(bus, 0, 0, 0, "test.stereo", "Stereo gain", ""));
    REQUIRE(engine.bridge().install(engine::bridge::InstallKind::Scene, 0, 0,
                                    engine::scene::buildSceneImage(bus.project(), 0, engine.engine().fx())));
    std::uint32_t now = 0;
    for (int k = 0; k < 4; ++k)
    {
        for (int b = 0; b < 4; ++b)
            engine.engine().processBlock();
        host->frame(now += 16, 0, 0);
    }
    REQUIRE(host->tracks().live(0, 0));
    REQUIRE(host->fx().live(0, engine::fxbank::insertSlot(0, 0)));

    app::AppContext context;
    context.bus = &bus;
    context.settings = &settings;
    context.plugins = host.get();
    app::UiRouter router;
    app::registerSystemArea(router, context);

    const auto& v = *static_cast<const TouchStripView*>(router.view(gui::screens::touchstrip::kTouchStripView));
    int plugIdx = -1;
    int fxIdx = -1;
    int midiCount = 0;
    for (int i = 0; i < static_cast<int>(v.extraTargets.size()); ++i)
    {
        const auto& t = v.extraTargets[static_cast<std::size_t>(i)];
        if (t.group == "PLUGIN" && plugIdx < 0)
            plugIdx = i;
        else if (t.group == "FX" && fxIdx < 0)
            fxIdx = i;
        else if (t.group == "MIDI")
            ++midiCount;
    }
    CHECK(plugIdx >= 0);
    CHECK(fxIdx >= 0);
    CHECK(midiCount == 120);

    // Assign CLAP Track and CLAP FX extras and verify UtilitySync + TouchStripView paths.
    REQUIRE(router.command({"ribbon.assignExtra", 0, 0, plugIdx}));
    REQUIRE(router.command({"ribbon.assignExtra", 0, 1, fxIdx}));

    const auto& vAfter = *static_cast<const TouchStripView*>(router.view(gui::screens::touchstrip::kTouchStripView));
    CHECK(vAfter.user[0][0].kind == 1);
    CHECK(vAfter.user[0][0].path.rfind("PLUGIN \xE2\x80\xBA ", 0) == 0);
    CHECK(vAfter.user[0][1].kind == 2);
    CHECK(vAfter.user[0][1].path.rfind("FX \xE2\x80\xBA ", 0) == 0);

    app::UtilitySync sync(engine.bridge(), settings, &bus);
    sync.frame();
    const auto wanted = sync.wanted();
    CHECK(wanted.user[0][0].kind == 1);
    CHECK(wanted.user[0][0].clapId == bus.project().ribbon.user[0][0].clapId);
    CHECK(wanted.user[0][1].kind == 2);
    CHECK(wanted.user[0][1].scope == bus.project().ribbon.user[0][1].scope);

    // Catalogue targets remain purely catalogue ParamSpecs (#1841).
    for (const auto& t : vAfter.targets)
        CHECK(params::find(t.key) != nullptr);

    host.reset();
    engine.engine().processBlock();
    engine.bridge().collect();
    fs::remove_all(dir);
}
#endif
