// PRESETS of a PLUGIN FX slot (app/PluginPresets over PluginHost::presetFxSlot, each slot's source in the view
// "fx.plugin" of app/views/track/PluginFx.cpp) over the effect fixture's gains: a user preset saved from FX1 with a
// knob turn still queued, found in the library the PLUGIN tracks use and loaded into FX2 (the same plug-in) as one
// undo step on a fresh instance, the state from before recorded first, so undo and redo bring the states back; INIT;
// a list that refuses to act on another plug-in; a preset reference that changes alone mounts the slot again only
// when it has no state; a project without a bundle holds the states until its first SAVE; a user SAVE writes the FX
// states with the turns still queued, and SAVE AS takes them into the new bundle, the ones undo brings back too.
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "engine/scene/SceneImage.h"
#include "gui/screens/effects/FxPluginView.h"
#include "gui/screens/plugin/PluginPresets.h"
#include "model/Project.h"
#include "plugin/clap/StateFiles.h"
#include "unit/plugin/PluginTestUtil.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
using gui::screens::PluginPresetItem;
using gui::screens::PluginPresetSource;
using Kind = PluginPresetItem::Kind;
using Saved = PluginPresetSource::Saved;
constexpr clap_id kGain = 42;
constexpr int kFx1 = 0, kFx2 = 1, kMaster = 3; // FxSlot order
const int kEngineFx1 = engine::fxbank::insertSlot(0, 0), kEngineFx2 = engine::fxbank::insertSlot(0, 1);

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("fx-presets-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen", presets = dir / "Presets" / "Plugins";
    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine{2, 0, 44100.0};
    edit::CommandBus bus;
    fs::path where = bundle;
    std::unique_ptr<app::PluginHost> host;
    app::AppContext ctx;
    std::unique_ptr<app::track::Shared> shared;
    std::unique_ptr<app::UiRouter> router;
    std::uint32_t now = 0;

    Rig()
    {
        fs::remove_all(dir);
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap", clapDir / "effects.clap");
        app::PluginHost::Options o;
        plugintest::setProbe(o.scan, CLAP_PROBE_TOOL);
        o.scan.workDir = dir.string();
        o.searchPaths = {clapDir.string()};
        o.background = false;
        o.autosaveMs = 1u << 30; // only the saves the test asks for
        o.presetsFolder = presets.string();
        o.sessionFolder = (dir / "session").string();
        host = std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, bus, [this] { return where; }, o);
        ctx.bus = &bus;
        ctx.plugins = host.get();
        shared = std::make_unique<app::track::Shared>(ctx);
        router = std::make_unique<app::UiRouter>();
        app::track::registerEffects(*router, *shared);
    }
    ~Rig()
    {
        router.reset();
        host.reset();
        engine.engine().processBlock();
        engine.bridge().collect();
        fs::remove_all(dir);
    }
    const model::EffectSlot& fx(int slot) const { return domain::fxSlotOf(bus.project(), slot, 0, 0); }
    // The project's FX into the engine (what EngineSync installs on an edit), blocks, the host's frames.
    void settle()
    {
        REQUIRE(engine.bridge().install(engine::bridge::InstallKind::Scene, 0, 0,
                                        engine::scene::buildSceneImage(bus.project(), 0, engine.engine().fx())));
        for (int k = 0; k < 3; ++k)
        {
            for (int b = 0; b < 4; ++b)
                engine.engine().processBlock();
            host->frame(now += 16, 0, -1);
        }
    }
    PluginPresetSource& source(int slot) const
    {
        const auto* v = static_cast<const gui::screens::FxPluginView*>(router->view("fx.plugin"));
        REQUIRE(v != nullptr);
        REQUIRE(v->slots[static_cast<std::size_t>(slot)].presets.source != nullptr);
        return *v->slots[static_cast<std::size_t>(slot)].presets.source;
    }
    plugin::clap::Instance& live(int engineSlot) const
    {
        auto* node = host->fx().node(0, engineSlot);
        REQUIRE(node != nullptr);
        return node->instance();
    }
    int gainIn(const std::string& stateId) const // the stored state's gain (the fixture's state is that one byte)
    {
        auto st = host->store().get(stateId);
        REQUIRE(st);
        REQUIRE(st.value().size() == 1);
        return static_cast<int>(st.value()[0]);
    }
};

std::vector<PluginPresetItem> listOf(PluginPresetSource& s, std::uint64_t& token)
{
    std::vector<PluginPresetItem> out;
    REQUIRE(s.list(out, token));
    return out;
}
int indexOf(const std::vector<PluginPresetItem>& items, std::string_view name)
{
    for (std::size_t i = 0; i < items.size(); ++i)
        if (items[i].name == name)
            return static_cast<int>(i);
    return -1;
}
} // namespace

TEST_CASE("fx presets: a user preset saved from FX1 loads into FX2 as one undo step; INIT; the list keeps its plug-in",
          "[app][plugin][presets][fx]")
{
    Rig rig;
    std::vector<PluginPresetItem> items;
    std::uint64_t token = 0;
    CHECK_FALSE(rig.source(kFx1).list(items, token)); // no plug-in in FX1: NO PLUGIN LOADED
    REQUIRE(domain::selectFxPlugin(rig.bus, kFx1, 0, 0, "test.stereo", "Stereo gain", ""));
    REQUIRE(domain::selectFxPlugin(rig.bus, kFx2, 0, 0, "test.stereo", "Stereo gain", ""));
    rig.settle();
    REQUIRE(rig.host->fx().live(0, kEngineFx1));
    REQUIRE(rig.host->fx().live(0, kEngineFx2));

    // The fixture has parameters and no bundled presets: INIT only.
    items = listOf(rig.source(kFx1), token);
    REQUIRE(items.size() == 1);
    CHECK(items[0].kind == Kind::Init);

    // FX1's gain turned to 60, still queued (no block): SAVE PRESET has it.
    REQUIRE(rig.live(kEngineFx1).setValue(kGain, 60.0));
    std::string why;
    REQUIRE(rig.source(kFx1).save(token, "Loud", false, why) == Saved::Done);
    CHECK(rig.source(kFx1).save(token, "loud", false, why) == Saved::Exists); // case ignored: REPLACE asks
    CHECK(rig.host->presets().users().exists("test.stereo", "Loud"));         // the library the PLUGIN tracks use
    const auto preset = rig.host->presets().users().read("test.stereo", "Loud");
    REQUIRE(preset);
    REQUIRE(preset.value().size() == 1);
    CHECK(static_cast<int>(preset.value()[0]) == 60);

    // FX2 lists it (the same plug-in) and loads it: a fresh instance, one undo step.
    rig.settle();
    auto* old = rig.host->fx().node(0, kEngineFx2);
    items = listOf(rig.source(kFx2), token);
    const int loud = indexOf(items, "Loud");
    REQUIRE(loud >= 0);
    CHECK(items[static_cast<std::size_t>(loud)].kind == Kind::User);
    REQUIRE(rig.source(kFx2).load(token, static_cast<std::size_t>(loud), why));
    CHECK(rig.host->fx().node(0, kEngineFx2) != old);
    CHECK(rig.live(kEngineFx2).value(kGain) == 60.0);
    const auto after = rig.fx(kFx2).plugin.state;
    CHECK(after.rfind("sha256:", 0) == 0);
    CHECK(rig.gainIn(after) == 60);
    CHECK(rig.fx(kFx2).plugin.preset.empty()); // a user preset: no reference
    auto* loaded = rig.host->fx().node(0, kEngineFx2);
    rig.settle();
    CHECK(rig.host->fx().node(0, kEngineFx2) == loaded); // the project's new state is the slot's: no mount again

    // Undo: the state from before (recorded just before the load) comes back with a new instance; redo: the preset.
    REQUIRE(rig.bus.undo());
    const auto before = rig.fx(kFx2).plugin.state;
    CHECK(before != after);
    CHECK(rig.gainIn(before) == 25);
    rig.settle();
    CHECK(rig.live(kEngineFx2).value(kGain) == 25.0);
    REQUIRE(rig.bus.redo());
    rig.settle();
    CHECK(rig.fx(kFx2).plugin.state == after);
    CHECK(rig.live(kEngineFx2).value(kGain) == 60.0);

    // INIT on FX1: the parameters' defaults.
    items = listOf(rig.source(kFx1), token);
    const int init = indexOf(items, "INIT (parameter defaults)");
    REQUIRE(init >= 0);
    REQUIRE(rig.source(kFx1).load(token, static_cast<std::size_t>(init), why));
    CHECK(rig.live(kEngineFx1).value(kGain) == 25.0);
    REQUIRE(rig.bus.undo()); // the turn to 60 came back, recorded just before
    rig.settle();
    CHECK(rig.live(kEngineFx1).value(kGain) == 60.0);

    // A list acts on the plug-in it was made for only.
    items = listOf(rig.source(kFx2), token);
    REQUIRE(domain::selectFxPlugin(rig.bus, kFx2, 0, 0, "test.mono", "Mono gain", ""));
    rig.settle();
    CHECK_FALSE(rig.source(kFx2).load(token, 0, why));
    CHECK(why == "Plugin selection changed");
    CHECK(rig.source(kFx2).save(token, "Other", false, why) == Saved::Failed);
}

TEST_CASE("fx presets: an open EDITOR stays open across a preset load (on the new instance)",
          "[app][plugin][presets][fx]")
{
    Rig rig;
    REQUIRE(domain::selectFxPlugin(rig.bus, kMaster, 0, 0, "test.mono", "Mono gain", "")); // the one with a screen
    rig.settle();
    REQUIRE(rig.router->command({"fx.plugin.editor", kMaster, 0, 1}));
    rig.router->frame(100);
    const auto* view = static_cast<const gui::screens::FxPluginView*>(rig.router->view("fx.plugin"));
    REQUIRE(view->slots[kMaster].editor);
    std::vector<PluginPresetItem> items;
    std::uint64_t token = 0;
    items = listOf(rig.source(kMaster), token);
    std::string why;
    auto* old = rig.host->fx().node(0, engine::fxbank::kMasterSlot);
    REQUIRE(
        rig.source(kMaster).load(token, static_cast<std::size_t>(indexOf(items, "INIT (parameter defaults)")), why));
    CHECK(rig.host->fx().node(0, engine::fxbank::kMasterSlot) != old);
    rig.router->frame(200); // the old screen went with its instance: the new one's opens
    view = static_cast<const gui::screens::FxPluginView*>(rig.router->view("fx.plugin"));
    CHECK(view->slots[kMaster].editor);
    REQUIRE(rig.host->fx().screen(0, engine::fxbank::kMasterSlot) != nullptr);
    CHECK(rig.host->fx().screen(0, engine::fxbank::kMasterSlot)->isOpen());
    CHECK(view->image.pixels != nullptr);
}

TEST_CASE("fx presets: a preset reference alone mounts the slot again only without a state",
          "[app][plugin][presets][fx]")
{
    Rig rig;
    const int master = engine::fxbank::kMasterSlot;
    REQUIRE(domain::selectFxPlugin(rig.bus, kMaster, 0, 0, "test.stereo", "Stereo gain", ""));
    rig.settle();
    REQUIRE(rig.live(master).setValue(kGain, 30.0));
    rig.settle();
    REQUIRE(rig.host->save() == 1); // a state of its own
    const auto state = rig.fx(kMaster).plugin.state;
    REQUIRE_FALSE(state.empty());
    rig.settle();
    // With a state: the sound is the state's, the reference only the project's.
    auto* node = rig.host->fx().node(0, master);
    REQUIRE(domain::setFxPluginState(rig.bus, kMaster, 0, 0, state, "plugin:b"));
    rig.settle();
    CHECK(rig.host->fx().node(0, master) == node);
    CHECK(rig.host->fx().ref(0, master)->presetRef == "plugin:b");
    // Without one: the preset is the sound, so the slot comes up again (loading it).
    REQUIRE(domain::setFxPluginState(rig.bus, kMaster, 0, 0, "", "plugin:b"));
    rig.settle();
    node = rig.host->fx().node(0, master);
    REQUIRE(node != nullptr);
    REQUIRE(domain::setFxPluginState(rig.bus, kMaster, 0, 0, "", "plugin:c"));
    rig.settle();
    CHECK(rig.host->fx().node(0, master) != node);
    CHECK(rig.host->fx().ref(0, master)->presetRef == "plugin:c");
}

TEST_CASE("fx presets: without a bundle the states are in the session store; SAVE has the queued turns, a save "
          "takes the FX states the project names along",
          "[app][plugin][presets][fx][state]")
{
    Rig rig;
    rig.where.clear(); // a project never saved
    REQUIRE(domain::selectFxPlugin(rig.bus, kFx1, 0, 0, "test.stereo", "Stereo gain", ""));
    rig.settle();
    std::vector<PluginPresetItem> items;
    std::uint64_t token = 0;
    REQUIRE(rig.live(kEngineFx1).setValue(kGain, 80.0));
    rig.settle();
    items = listOf(rig.source(kFx1), token);
    std::string why;
    REQUIRE(rig.source(kFx1).load(token, static_cast<std::size_t>(indexOf(items, "INIT (parameter defaults)")), why));
    const auto init = rig.fx(kFx1).plugin.state;
    REQUIRE_FALSE(init.empty());
    REQUIRE(rig.bus.undo()); // back to the state the load recorded (in the session store: no bundle yet)
    rig.settle();
    CHECK(rig.live(kEngineFx1).value(kGain) == 80.0);
    const auto held = rig.fx(kFx1).plugin.state;

    // The first SAVE: the states are there, with a turn still queued in the live one.
    REQUIRE(rig.live(kEngineFx1).setValue(kGain, 45.0));
    rig.where = rig.bundle;
    REQUIRE(rig.host->saveFor(rig.bundle));
    CHECK(rig.gainIn(held) == 80);
    CHECK(rig.gainIn(init) == 25);
    CHECK(rig.gainIn(rig.fx(kFx1).plugin.state) == 45);

    // SAVE AS: FX1's state, and a state a slot keeps under another type, come along.
    REQUIRE(domain::selectFxPlugin(rig.bus, kFx2, 0, 0, "test.mono", "Mono gain", ""));
    rig.settle();
    REQUIRE(rig.live(kEngineFx2).setValue(kGain, 10.0));
    rig.settle();
    REQUIRE(domain::selectFxType(rig.bus, kFx2, 0, 0, model::EffectType::Chorus));
    rig.settle(); // the slot changed type: its state of then is recorded
    const auto kept = rig.fx(kFx2).plugin.state;
    REQUIRE_FALSE(kept.empty());
    const auto other = rig.dir / "Copy.sixteen";
    fs::create_directories(other);
    REQUIRE(rig.host->saveFor(other));
    const auto companions = rig.host->companions(rig.bus.project()); // what the save puts into the bundle
    CHECK(companions.name == "plugins");
    for (const auto& id : {rig.fx(kFx1).plugin.state, kept})
    {
        const auto file = plugin::clap::StateStore::fileNameOf(id);
        const auto it = std::find_if(companions.files.begin(), companions.files.end(),
                                     [&](const auto& f) { return f.first == file; });
        REQUIRE(it != companions.files.end());
        CHECK(fs::is_regular_file(it->second));
    }
}
TEST_CASE("fx presets: after SAVE AS, undo finds the states it brings back in the new bundle",
          "[app][plugin][presets][fx][state][save]")
{
    Rig rig;
    // FX1: a turn the store has, then INIT (the preset load names INIT's state, undo the turn's).
    REQUIRE(domain::selectFxPlugin(rig.bus, kFx1, 0, 0, "test.stereo", "Stereo gain", ""));
    rig.settle();
    REQUIRE(rig.live(kEngineFx1).setValue(kGain, 60.0));
    rig.settle();
    std::vector<PluginPresetItem> items;
    std::uint64_t token = 0;
    items = listOf(rig.source(kFx1), token);
    std::string why;
    REQUIRE(rig.source(kFx1).load(token, static_cast<std::size_t>(indexOf(items, "INIT (parameter defaults)")), why));
    rig.settle();
    // FX2: a turn the store has, then another plug-in (undo brings the first back with its state).
    REQUIRE(domain::selectFxPlugin(rig.bus, kFx2, 0, 0, "test.stereo", "Stereo gain", ""));
    rig.settle();
    REQUIRE(rig.live(kEngineFx2).setValue(kGain, 70.0));
    rig.settle();
    REQUIRE(rig.host->save() >= 1);
    REQUIRE(domain::selectFxPlugin(rig.bus, kFx2, 0, 0, "test.mono", "Mono gain", ""));
    rig.settle();

    const auto other = rig.dir / "Copy.sixteen";
    fs::create_directories(other);
    REQUIRE(rig.host->saveFor(other));
    rig.where = other; // the document is the copy now
    rig.settle();
    REQUIRE(rig.bus.undo()); // FX2: the stereo gain at 70
    rig.settle();
    CHECK(rig.fx(kFx2).plugin.id == "test.stereo");
    CHECK(rig.gainIn(rig.fx(kFx2).plugin.state) == 70);
    CHECK(rig.live(kEngineFx2).value(kGain) == 70.0);
    REQUIRE(rig.bus.undo()); // FX2: none
    REQUIRE(rig.bus.undo()); // FX1: INIT undone, the turn to 60
    rig.settle();
    CHECK(rig.gainIn(rig.fx(kFx1).plugin.state) == 60);
    CHECK(rig.live(kEngineFx1).value(kGain) == 60.0);
}
#endif
