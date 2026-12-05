// The sp16plugins standard (SPEC 0.2) from the plug-in's side: the kit's conformance plug-in
// (sp16plugins-conformance.clap, github.com/hdslave/sp16plugins conformance/) records every call the host makes and
// checks it against the SPEC. Here it goes through the host's own paths as a user drives them: the scanner finds it in
// <shared>/Plugins/, a PLUGIN track plays its instrument (notes, encoders, its version 2 screen, BYPASS, the transport,
// sleep and wake, scene switches), a second track its params-only plug-in (params-v1 state, its version 1 screen and
// knob bank), FX1 and FX2 of the track its stereo and mono effects (the mono one's latency restart), bundled presets
// load through fresh instances, the states are autosaved and mounted again, and everything is torn down. Its report
// must then list no violation. Built outside this tree (conformance/README.md); the test finds the .clap through
// $SP16PLUGINS_CONFORMANCE_CLAP or the CMake cache variable of the same name, and skips when there is none.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "engine/scene/SceneImage.h"
#include "model/Project.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/Presets.h"
#include "plugin/clap/RemoteControls.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginFxSlots.h"
#include "plugin/host/PluginRef.h"
#include "plugin/host/PluginTracks.h"
#include "plugin/scan/Scanner.h"

#include "base/os/DynLib.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <sp16plugins/conformance.h>

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <filesystem>
#include <string>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugin::host::PluginFxSlots;
using plugin::host::PluginRef;
using plugin::host::PluginTracks;
namespace fs = std::filesystem;

namespace
{
constexpr int kTrack = 2;       // the instrument; FX1 = the stereo effect, FX2 = the mono effect
constexpr int kParamsTrack = 3; // the params-only plug-in
const int kFx1 = engine::fxbank::insertSlot(kTrack, 0), kFx2 = engine::fxbank::insertSlot(kTrack, 1);
constexpr const char* kInstrument = SP16PLUGINS_CONFORMANCE_INSTRUMENT_ID;
constexpr const char* kParamsOnly = SP16PLUGINS_CONFORMANCE_PARAMS_ONLY_ID;
constexpr const char* kStereoFx = SP16PLUGINS_CONFORMANCE_STEREO_FX_ID;
constexpr const char* kMonoFx = SP16PLUGINS_CONFORMANCE_MONO_FX_ID;

std::string conformanceClap()
{
    if (const char* env = std::getenv("SP16PLUGINS_CONFORMANCE_CLAP"); env != nullptr && *env != 0)
        return env;
    return SP16PLUGINS_CONFORMANCE_CLAP;
}

// The engine with the project's scene images (FX slot types from the model), its audio thread and the UI frame's
// pumps; one block is ≈ 1.45 ms, counted as 2 ms of UI time.
struct Rig
{
    plugintest::AudioThread audio;
    std::unique_ptr<model::Project> project = model::newProject();
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);
    PluginTracks* tracks = nullptr;
    PluginFxSlots* fx = nullptr;
    std::vector<plugin::clap::RemoteControls*> controls;
    std::vector<plugin::clap::PluginScreen*> screens;
    std::uint32_t now = 0;

    Rig()
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        for (auto& scene : project->scenes)
        {
            scene.tracks[kTrack].type = model::TrackType::Plugin;
            scene.tracks[kParamsTrack].type = model::TrackType::Plugin;
        }
        for (int s = 0; s < 2; ++s)
            install(s);
    }
    model::EffectSlot& slot(int scene, int fxSlot)
    {
        auto& sc = project->scenes[static_cast<std::size_t>(scene)];
        return sc.tracks[static_cast<std::size_t>(fxSlot / engine::fxbank::kInsertUnits)]
            .chainSlot(fxSlot % engine::fxbank::kInsertUnits);
    }
    void setPlugin(int scene, int fxSlot, const char* id, bool bypass = false)
    {
        auto& s = slot(scene, fxSlot);
        s.type = model::EffectType::Plugin;
        s.params[5] = 1.0; // MIX
        s.bypass = bypass;
        s.plugin.id = id;
    }
    void install(int scene)
    {
        REQUIRE(bridge->install(engine::bridge::InstallKind::Scene, scene, 0,
                                engine::scene::buildSceneImage(*project, scene, e->fx())));
    }
    void pump()
    {
        if (tracks != nullptr)
            tracks->idle(now);
        if (fx != nullptr)
            fx->idle(now);
        for (auto* c : controls)
            c->idle(now);
        for (auto* s : screens)
            static_cast<void>(s->frame(now));
    }
    float block()
    {
        std::array<float*, engine::Engine::kOutputs> out {};
        out[0] = l.data();
        out[1] = r.data();
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        audio.run([&] { e->process(io); });
        now += 2;
        pump();
        float p = 0.0f;
        for (float v : l)
            p = std::max(p, std::fabs(v));
        return p;
    }
    float run(int blocks)
    {
        float p = 0.0f;
        for (int k = 0; k < blocks; ++k)
            p = std::max(p, block());
        return p;
    }
    void note(int track, int key, int velocity) // velocity 0 = the pad's release
    {
        engine::notes::LiveNote n;
        n.track = static_cast<std::uint8_t>(track);
        n.velocity = static_cast<std::uint8_t>(velocity);
        n.key = static_cast<std::uint8_t>(key);
        REQUIRE(bridge->postNote(n));
    }
    void transport(engine::TransportCmd::Kind kind) { REQUIRE(bridge->post(engine::TransportCmd {kind, 1.0})); }
    void switchTo(int scene)
    {
        REQUIRE(bridge->post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request,
                                                        static_cast<std::uint8_t>(scene), 0}));
        for (int k = 0; k < 8 && e->currentScene() != scene; ++k)
            block();
        REQUIRE(e->currentScene() == scene);
    }
};

struct TempTree
{
    std::string root = base::os::tempDirectory() + "/sp16conf-" + std::to_string(base::os::processId());
    TempTree() { fs::remove_all(root); }
    ~TempTree()
    {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

void listViolations(const sp16plugins_conformance_report_t& r)
{
    for (std::uint32_t i = 0; i < r.violation_count; ++i)
    {
        const auto& v = r.violations[i];
        UNSCOPED_INFO("SPEC " << v.section << " [" << v.code << "] " << v.plugin_id << ": " << v.message << " ("
                              << v.count << " times)");
    }
    for (std::uint32_t i = 0; i < r.warning_count; ++i)
    {
        const auto& w = r.warnings[i];
        WARN("warning SPEC " << w.section << " [" << w.code << "] " << w.plugin_id << ": " << w.message);
    }
}

// Turns every encoder of every page a little, as a user does, letting the gestures time out.
void turnEverything(Rig& rig, plugin::clap::RemoteControls& rc)
{
    for (int page = 0; page < rc.pageCount(); ++page)
    {
        REQUIRE(rc.selectPage(page));
        for (int knob = 0; knob < base::kKnobs; ++knob)
        {
            rc.turn(knob, false, 3, rig.now);
            rig.run(2);
            rc.turn(knob, false, -1, rig.now, true);
        }
        rig.run(300); // past RemoteControls::kGestureEndMs
    }
}

// The SELECT PRESET path (app/PluginPresets): each listed preset is loaded into a fresh instance of the slot's
// plug-in, which then takes the live one's place.
template <typename Slots>
int loadEveryPreset(Rig& rig, DsoRegistry& reg, Slots& slots, int scene, int slot, const Instance& live)
{
    // (The live instance is replaced by the first load: what makes a fresh one is copied first.)
    const std::string path = live.info().path, id = live.info().id;
    const Role role = live.role();
    auto index = plugin::clap::BundledPresets::index(reg, path, id);
    REQUIRE(index);
    int loaded = 0;
    for (const auto& p : index.value().presets())
    {
        auto fresh = Instance::create(reg, path, id, role);
        REQUIRE(fresh);
        const auto loadedOk = plugin::clap::BundledPresets::load(*fresh.value(), p);
        CHECK(loadedOk);
        if (! loadedOk)
            continue;
        auto after = fresh.value()->saveState();
        REQUIRE(after);
        REQUIRE(slots.replace(scene, slot, std::move(fresh.value()), after.value(), "", plugin::clap::presetRef(p)));
        rig.run(20);
        ++loaded;
    }
    return loaded;
}
} // namespace

TEST_CASE("sp16plugins: the conformance plug-in through the host reports no violation", "[plugin][sp16plugins][engine]")
{
    const std::string clap = conformanceClap();
    if (clap.empty() || ! fs::is_regular_file(clap))
        SKIP("sp16-plugins-conformance.clap is not built (set SP16PLUGINS_CONFORMANCE_CLAP)");

    // The test's own handle: the same library the host loads (dlopen of the same file), kept loaded for the report.
    auto lib = base::os::DynLib::open(fs::canonical(clap).string());
    REQUIRE(lib);
    const auto report = lib.value().function<sp16plugins_conformance_report_fn>(SP16PLUGINS_CONFORMANCE_REPORT_SYMBOL);
    REQUIRE(report != nullptr);
    report(SP16PLUGINS_CONFORMANCE_RESET);

    // <shared>/Plugins/<Folder>/<File>.clap, as a release ZIP puts it (SPEC 2.5); the bundle's state store.
    TempTree tree;
    const fs::path pluginsDir = fs::path(tree.root) / "Plugins" / "Conformance";
    fs::create_directories(pluginsDir);
    fs::create_symlink(fs::canonical(clap), pluginsDir / "sp16plugins-conformance.clap");
    const plugin::clap::StateStore store(tree.root + "/bundle/plugins");

    {
        DsoRegistry reg;
        plugin::scan::ScanOptions so;
        plugintest::setProbe(so, CLAP_PROBE_TOOL);
        so.workDir = tree.root;
        plugin::scan::Scanner scanner(so);
        scanner.scanAll({(fs::path(tree.root) / "Plugins").string()});
        for (const char* id : {kInstrument, kParamsOnly, kStereoFx, kMonoFx})
            REQUIRE(scanner.plugin(id) != nullptr);

        Rig rig;
        auto tracks = std::make_unique<PluginTracks>(reg, *rig.bridge, 44100.0);
        auto fx = std::make_unique<PluginFxSlots>(reg, *rig.bridge, 44100.0);
        rig.tracks = tracks.get();
        rig.fx = fx.get();

        // ---- Mount: a project's references, resolved by the scanner ------------------------------------------------
        const auto ref = [](const char* id) {
            PluginRef r;
            r.pluginId = id;
            return r;
        };
        const PluginRef inst = ref(kInstrument), params = ref(kParamsOnly), stereo = ref(kStereoFx),
                        mono = ref(kMonoFx);
        REQUIRE(tracks->mount(0, kTrack, inst, scanner, store));
        REQUIRE(tracks->mount(0, kParamsTrack, params, scanner, store));
        rig.setPlugin(0, kFx1, kStereoFx);
        rig.setPlugin(0, kFx2, kMonoFx);
        rig.install(0);
        REQUIRE(fx->mount(0, kFx1, stereo, scanner, store));
        REQUIRE(fx->mount(0, kFx2, mono, scanner, store));
        tracks->setScenes(0, -1);
        fx->setScenes(0, -1);
        REQUIRE(tracks->live(0, kTrack));
        REQUIRE(fx->live(0, kFx2));
        rig.run(20);

        // ---- Play: pads, overlapping notes of one key, the params-only plug-in (MIDI) -----------------------------
        rig.note(kTrack, 60, 100);
        rig.note(kParamsTrack, 62, 90);
        CHECK(rig.run(40) > 0.0f);
        rig.note(kTrack, 64, 127);
        rig.run(10);
        rig.note(kTrack, 60, 0);
        rig.note(kTrack, 64, 0);
        rig.note(kParamsTrack, 62, 0);
        rig.run(100);

        // ---- Encoders: the instrument's remote-controls pages, the params-only plug-in's version 1 knob bank -------
        {
            auto& synth = tracks->node(0, kTrack)->instance();
            plugin::clap::RemoteControls rc(synth);
            CHECK(rc.usesPluginPages());
            rig.controls = {&rc};
            rig.note(kTrack, 67, 100);
            turnEverything(rig, rc);
            rig.note(kTrack, 67, 0);
            rig.controls.clear();
        }
        {
            auto& po = tracks->node(0, kParamsTrack)->instance();
            plugin::clap::RemoteControls rc(po);
            plugin::clap::PluginScreen screen(po);
            CHECK(screen.version() == 1);
            REQUIRE(screen.open());
            rig.controls = {&rc};
            rig.screens = {&screen};
            rig.run(30);
            CHECK(rc.usesScreenBank());
            turnEverything(rig, rc);
            screen.touch(SIXTEEN_TOUCH_DOWN, 100, 100);
            screen.touch(SIXTEEN_TOUCH_MOVE, 120, 110);
            screen.touch(SIXTEEN_TOUCH_UP, 120, 110);
            screen.selectorTurn(2);
            screen.selectorPush();
            rig.run(30);
            screen.close();
            rig.screens.clear();
            rig.controls.clear();
        }

        // ---- The instrument's version 2 screen (it also offers version 1) ------------------------------------------
        {
            auto& synth = tracks->node(0, kTrack)->instance();
            plugin::clap::PluginScreen screen(synth);
            CHECK(screen.version() == 2);
            REQUIRE(screen.open());
            rig.screens = {&screen};
            rig.run(30);
            // Its lower left sets Depth from the plug-in's side (6.7: an edit by the plug-in, request_flush).
            const int x = 10, y = screen.height() - 10;
            screen.touch(SIXTEEN_TOUCH_DOWN, x, y);
            rig.run(5);
            screen.touch(SIXTEEN_TOUCH_MOVE, x + 5, y);
            rig.run(5);
            screen.touch(SIXTEEN_TOUCH_UP, x + 5, y);
            screen.selectorTurn(-1);
            screen.selectorPush();
            rig.run(40);
            screen.close();
            rig.run(5);
            REQUIRE(screen.open()); // reopened: a new canvas
            rig.run(20);
            screen.close();
            rig.screens.clear();
        }

        // ---- The FX slots' screens and encoders (EDITOR) ------------------------------------------------------------
        for (int s : {kFx1, kFx2})
        {
            if (auto* scr = fx->screen(0, s); scr != nullptr && scr->available())
            {
                REQUIRE(scr->open());
                rig.screens = {scr};
                rig.run(20);
                scr->close();
                rig.screens.clear();
            }
            if (auto* rc = fx->controls(0, s); rc != nullptr)
                turnEverything(rig, *rc); // (the mono effect's Delay restarts it while a gesture is open)
        }

        // ---- Transport: start, notes while playing, stop twice ------------------------------------------------------
        rig.run(4000); // long enough for every plug-in to sleep (CONTINUE: 3450 quiet blocks)
        rig.transport(engine::TransportCmd::Play);
        rig.run(50);
        rig.note(kTrack, 60, 100);
        rig.run(20);
        rig.transport(engine::TransportCmd::Stop);
        rig.run(20);
        rig.note(kTrack, 60, 0);
        rig.transport(engine::TransportCmd::Stop);
        rig.run(100);

        // ---- BYPASS: an instrument with a held note, an effect crossfaded ------------------------------------------
        rig.note(kTrack, 65, 110);
        rig.run(20);
        tracks->setBypass(0, kTrack, true);
        rig.run(20);
        rig.note(kTrack, 65, 0);
        rig.run(10);
        tracks->setBypass(0, kTrack, false);
        rig.setPlugin(0, kFx1, kStereoFx, true);
        rig.install(0);
        rig.note(kTrack, 66, 100);
        rig.run(30);
        rig.setPlugin(0, kFx1, kStereoFx, false);
        rig.install(0);
        rig.run(30);
        rig.note(kTrack, 66, 0);
        rig.run(100);

        // ---- Latency: the mono effect's Delay changes its latency, through request_restart --------------------------
        {
            auto& delay = fx->node(0, kFx2)->instance();
            const auto restarts = delay.restarts();
            rig.note(kTrack, 60, 100);
            rig.run(10);
            REQUIRE(delay.setValue(3, 1.0));
            for (int k = 0; k < 2000 && delay.restarts() == restarts; ++k)
                rig.block();
            CHECK(delay.restarts() > restarts);
            CHECK(delay.latency() == 74);
            CHECK(fx->node(0, kFx2)->latency() >= 74);
            rig.note(kTrack, 60, 0);
            rig.run(100);
        }

        // ---- Sleep and wake: quiet until every plug-in sleeps; a note, an edit, the transport start wake them ------
        rig.run(4000);
        rig.note(kTrack, 62, 100);
        rig.note(kParamsTrack, 62, 100);
        rig.run(10);
        rig.note(kTrack, 62, 0);
        rig.note(kParamsTrack, 62, 0);
        rig.run(4000);
        REQUIRE(tracks->node(0, kTrack)->instance().setValue(1, 0.4));
        rig.run(4000);
        rig.transport(engine::TransportCmd::Play);
        rig.run(100);
        rig.transport(engine::TransportCmd::Stop);
        rig.run(100);

        // ---- Presets: the bundled ones as SELECT PRESET loads them, then the params-only plug-in's own state ------
        CHECK(loadEveryPreset(rig, reg, *tracks, 0, kTrack, tracks->node(0, kTrack)->instance()) == 2); // Init, Bright
        CHECK(loadEveryPreset(rig, reg, *fx, 0, kFx1, fx->node(0, kFx1)->instance()) == 0);
        rig.run(50);

        // ---- State: params-v1 for the plug-in without clap.state; autosave, then every slot mounted again ----------
        REQUIRE(tracks->node(0, kParamsTrack)->instance().setValue(3, 900.0));
        REQUIRE(fx->node(0, kFx1)->instance().setValue(2, 0.6));
        rig.run(20);
        REQUIRE(tracks->saveDirty(store, true));
        REQUIRE(fx->saveDirty(store, true));
        auto poState = tracks->state(0, kParamsTrack);
        REQUIRE(poState);
        const std::string poText(reinterpret_cast<const char*>(poState.value().data()), poState.value().size());
        CHECK(poText.rfind("params-v1:[", 0) == 0);
        const auto refs = std::array {*tracks->ref(0, kTrack), *tracks->ref(0, kParamsTrack)};
        const auto fxRefs = std::array {*fx->ref(0, kFx1), *fx->ref(0, kFx2)};
        tracks->unmount(0, kTrack);
        tracks->unmount(0, kParamsTrack);
        fx->unmount(0, kFx1);
        fx->unmount(0, kFx2);
        for (int k = 0; k < 400 && (tracks->busy() || fx->busy()); ++k)
            rig.block();
        REQUIRE(tracks->mount(0, kTrack, refs[0], scanner, store));
        REQUIRE(tracks->mount(0, kParamsTrack, refs[1], scanner, store));
        REQUIRE(fx->mount(0, kFx1, fxRefs[0], scanner, store));
        REQUIRE(fx->mount(0, kFx2, fxRefs[1], scanner, store));
        CHECK(tracks->node(0, kParamsTrack)->instance().value(3) == Catch::Approx(900.0));
        rig.note(kTrack, 60, 100);
        rig.run(20);
        rig.note(kTrack, 60, 0);
        rig.run(50);

        // ---- Scenes: scene 1 queued and switched to with a note sounding; back again -------------------------------
        REQUIRE(tracks->mount(1, kTrack, refs[0], scanner, store));
        tracks->setScenes(0, 1);
        fx->setScenes(0, 1);
        rig.note(kTrack, 60, 100);
        rig.run(10);
        rig.switchTo(1);
        tracks->setScenes(1, -1);
        fx->setScenes(1, -1);
        for (int k = 0; k < 2000 && (tracks->busy() || fx->busy()); ++k)
            rig.block();
        rig.note(kTrack, 60, 0);
        rig.run(50);
        tracks->setScenes(1, 0);
        fx->setScenes(1, 0);
        rig.switchTo(0);
        tracks->setScenes(0, -1);
        fx->setScenes(0, -1);
        for (int k = 0; k < 2000 && (tracks->busy() || fx->busy()); ++k)
            rig.block();

        // ---- Teardown: every slot unmounted with a note held, the engine and the libraries released ---------------
        rig.note(kTrack, 61, 100);
        rig.run(5);
        for (int s = 0; s < 2; ++s)
        {
            tracks->unmount(s, kTrack);
            tracks->unmount(s, kParamsTrack);
            fx->unmount(s, kFx1);
            fx->unmount(s, kFx2);
        }
        for (int k = 0; k < 400 && (tracks->busy() || fx->busy()); ++k)
            rig.block();
        CHECK_FALSE(tracks->busy());
        CHECK_FALSE(fx->busy());
        rig.run(10);
        rig.tracks = nullptr;
        rig.fx = nullptr;
        fx.reset();
        tracks.reset();
        rig.bridge->collect();
    }

    const auto* r = report(SP16PLUGINS_CONFORMANCE_FINAL);
    REQUIRE(r != nullptr);
    CHECK(r->created > 8);
    CHECK(r->note_ons > 0);
    CHECK(r->midi_events > 0);
    CHECK(r->state_loads > 0);
    CHECK(r->preset_loads > 0);
    CHECK(r->renders_v2 > 0);
    CHECK(r->renders_v1 > 0);
    CHECK(r->sleeps + r->stops > 0);
    CHECK(r->live_instances == 0);
    CHECK(r->entry_initialized == 0);
    listViolations(*r); // (attached to the next assertion)
    CHECK(r->violation_total == 0);
}
