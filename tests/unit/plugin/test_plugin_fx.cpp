// CLAP effects in FX slots (plugin/host/PluginFxSlots, adapters/PluginEffect as the engine's FxPlugin): the fixture's
// stereo gain (×0.25) in FX1, FX2 and MASTER of a live engine, fed by a PLUGIN track's instrument, through the
// project's own FX settings (the scene image built from the model: type PLUGIN, MIX, BYPASS); only the current and
// queued scene's slots are live, a state edit is autosaved and comes back with the next instance; and the CLAP rules
// of the strict fixture: processing starts on the audio thread, and stops there when the slot is uninstalled, when
// its scene is switched away, or (torn down with the engine) in the destructor as its last audio call. A preset's fresh
// instance takes the live one's place (replace); saves keep the knob turns still queued for the audio thread: an
// autosave writes without them and stays dirty, a settled save and a slot leaving the window have them.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "engine/scene/SceneImage.h"
#include "model/Project.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginFxSlots.h"
#include "plugin/host/PluginTracks.h"

#include "base/os/DynLib.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include "fixtures/clap/FixtureProbe.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <memory>
#include <string>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugin::host::PluginFxSlots;
using plugin::host::PluginTracks;
using P = ClapFixtureProbe;

namespace
{
constexpr int kTrack = 4;
constexpr clap_id kGain = 42;
const int kFx1 = engine::fxbank::insertSlot(kTrack, 0), kFx2 = engine::fxbank::insertSlot(kTrack, 1);
constexpr int kMaster = engine::fxbank::kMasterSlot;

struct Rig
{
    plugintest::AudioThread audio;
    std::unique_ptr<model::Project> project = model::newProject();
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);

    Rig()
    {
        e->prepare(engine::EngineConfig{});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        for (auto& scene : project->scenes)
            scene.tracks[kTrack].type = model::TrackType::Plugin;
        for (int s = 0; s < 2; ++s)
            install(s);
    }
    model::EffectSlot& fx(int scene, int slot)
    {
        auto& sc = project->scenes[static_cast<std::size_t>(scene)];
        if (slot >= engine::fxbank::kMasterSlotBase)
            return project->masterChainSlot(slot - engine::fxbank::kMasterSlotBase);
        if (slot >= engine::fxbank::kSendSlotBase)
            return project->sendChainSlot(slot - engine::fxbank::kSendSlotBase);
        if (slot >= engine::fxbank::kRackSlotBase)
        {
            const int rel = slot - engine::fxbank::kRackSlotBase;
            return project->scenes[static_cast<std::size_t>(rel / engine::fxbank::kRackUnits)]
                .bus.chainSlot(rel % engine::fxbank::kRackUnits);
        }
        return sc.tracks[static_cast<std::size_t>(slot / engine::fxbank::kInsertUnits)]
            .chainSlot(slot % engine::fxbank::kInsertUnits);
    }
    void setPlugin(int scene, int slot, double mix = 1.0, bool bypass = false)
    {
        auto& s = fx(scene, slot);
        s.type = model::EffectType::Plugin;
        s.params[5] = mix;
        s.bypass = bypass;
        s.plugin.id = "test.stereo";
    }
    void install(int scene) // what EngineSync posts for a scene's edit
    {
        REQUIRE(bridge->install(engine::bridge::InstallKind::Scene, scene, 0,
                                engine::scene::buildSceneImage(*project, scene, e->fx())));
    }
    float block()
    {
        std::array<float*, engine::Engine::kOutputs> out{};
        out[0] = l.data();
        out[1] = r.data();
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        audio.run([&] { e->process(io); });
        float p = 0.0f;
        for (float v : l)
            p = std::max(p, std::fabs(v));
        return p;
    }
    float settled() // past the shell's and the plug-in's crossfades
    {
        for (int k = 0; k < 12; ++k)
            block();
        return block();
    }
    void note()
    {
        engine::notes::LiveNote n;
        n.track = static_cast<std::uint8_t>(kTrack);
        n.velocity = 100;
        n.key = 64;
        REQUIRE(bridge->postNote(n));
    }
    void switchTo(int scene)
    {
        REQUIRE(bridge->post(
            engine::bridge::SwitchMsg{engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(scene), 0}));
        for (int k = 0; k < 8 && e->currentScene() != scene; ++k)
            block();
        REQUIRE(e->currentScene() == scene);
    }
};

// The test's own handle keeps the fixture library, and its probe, loaded.
struct Probe
{
    base::os::DynLib lib;
    P* p = nullptr;
    int starts0 = 0, stops0 = 0, wrong0 = 0, turn0 = 0;
    Probe()
    {
        auto l = base::os::DynLib::open(plugintest::effectFixture());
        REQUIRE(l);
        lib = std::move(l.value());
        const auto fn = lib.function<ClapFixtureProbeFn>("clap_fixture_probe");
        REQUIRE(fn != nullptr);
        p = fn();
        starts0 = p->starts;
        stops0 = p->stops;
        wrong0 = p->wrongThread;
        turn0 = p->outOfTurn;
    }
    int starts() const { return p->starts - starts0; }
    int stops() const { return p->stops - stops0; }
    void inTurn() const
    {
        CHECK(p->wrongThread - wrong0 == 0);
        CHECK(p->outOfTurn - turn0 == 0);
    }
};
} // namespace

TEST_CASE("plugin fx: a CLAP effect in FX1, FX2 and MASTER, with MIX and BYPASS", "[plugin][fx][engine]")
{
    DsoRegistry reg;
    Rig rig;
    const std::string lib = plugintest::effectFixture();
    PluginTracks tracks(reg, *rig.bridge, 44100.0);
    PluginFxSlots slots(reg, *rig.bridge, 44100.0);
    REQUIRE(tracks.mount(0, kTrack, lib, "test.instrument"));
    rig.note();
    const float dry = rig.settled();
    REQUIRE(dry > 0.05f);

    // FX1 = PLUGIN without its plug-in yet (the scan has not found it): the insert passes.
    rig.setPlugin(0, kFx1);
    rig.install(0);
    CHECK(rig.settled() == Catch::Approx(dry));
    REQUIRE(slots.mount(0, kFx1, lib, "test.stereo"));
    CHECK(slots.live(0, kFx1));
    CHECK(rig.settled() == Catch::Approx(0.25f * dry));
    CHECK(rig.e->fxPlugin(0, kFx1) == slots.node(0, kFx1));
    CHECK(rig.e->fx().plugin(kFx1) == slots.node(0, kFx1));

    rig.setPlugin(0, kFx1, 0.5); // MIX 50 %: dry 0.5, wet 0.5
    rig.install(0);
    CHECK(rig.settled() == Catch::Approx(0.625f * dry));
    rig.setPlugin(0, kFx1, 0.5, true); // BYPASS
    rig.install(0);
    CHECK(rig.settled() == Catch::Approx(dry));
    CHECK(slots.node(0, kFx1)->bypassed());

    rig.setPlugin(0, kFx1);
    rig.setPlugin(0, kFx2);
    rig.setPlugin(0, kMaster);
    rig.install(0);
    REQUIRE(slots.mount(0, kFx2, lib, "test.stereo"));
    REQUIRE(slots.mount(0, kMaster, lib, "test.mono"));
    CHECK(rig.settled() == Catch::Approx(0.25f * 0.25f * 0.25f * dry));

    // The project's FX slot becomes Off again: the host unmounts, the insert passes.
    slots.unmount(0, kFx2);
    rig.fx(0, kFx2) = {};
    rig.install(0);
    CHECK(rig.settled() == Catch::Approx(0.25f * 0.25f * dry));
    CHECK(rig.e->fxPlugin(0, kFx2) == nullptr);
    slots.idle(0);
    rig.bridge->collect();
}

TEST_CASE("plugin fx: the scene window; a state edit is autosaved and restored", "[plugin][fx][engine][state]")
{
    namespace fs = std::filesystem;
    const std::string dir = base::os::tempDirectory() + "/clap-fx-" + std::to_string(base::os::processId());
    fs::remove_all(dir);
    const plugin::clap::StateStore store(dir);
    DsoRegistry reg;
    Rig rig;
    const std::string lib = plugintest::effectFixture();
    PluginTracks tracks(reg, *rig.bridge, 44100.0);
    PluginFxSlots slots(reg, *rig.bridge, 44100.0);
    REQUIRE(tracks.mount(0, kTrack, lib, "test.instrument"));
    REQUIRE(tracks.mount(1, kTrack, lib, "test.instrument"));
    tracks.setScenes(0, 1); // both instruments play throughout
    rig.setPlugin(0, kMaster);
    rig.setPlugin(1, kMaster);
    rig.install(0);
    rig.install(1);
    REQUIRE(slots.mount(0, kMaster, lib, "test.stereo"));
    REQUIRE(slots.mount(1, kMaster, lib, "test.stereo"));
    CHECK_FALSE(slots.mount(2, kMaster, lib, "test.instrument")); // not an audio effect
    CHECK_FALSE(slots.mounted(2, kMaster));
    CHECK(slots.live(0, kMaster));
    CHECK_FALSE(slots.live(1, kMaster));
    REQUIRE(slots.controls(0, kMaster) != nullptr); // the encoders' pages of a live slot
    CHECK(slots.controls(1, kMaster) == nullptr);
    rig.note();
    const float wet = rig.settled();
    REQUIRE(wet > 0.01f);

    // An edit of scene 1's plug-in: autosaved once.
    CHECK(slots.saveDirty(store).value() == 0);
    REQUIRE(slots.node(0, kMaster)->instance().setValue(kGain, 50.0)); // ×0.5
    CHECK(rig.settled() == Catch::Approx(2.0f * wet));
    CHECK(slots.saveDirty(store).value() == 1);
    const auto saved = slots.ref(0, kMaster)->stateFile;
    CHECK(saved.rfind("sha256:", 0) == 0);
    CHECK(slots.saveDirty(store).value() == 0);
    REQUIRE(slots.node(0, kMaster)->instance().setValue(kGain, 75.0)); // not autosaved before it is taken down
    CHECK(rig.settled() == Catch::Approx(3.0f * wet));

    // Scene 2 queued: its slot comes up before the switch; scene 1 leaves the window after it.
    slots.setScenes(0, 1);
    CHECK(slots.live(1, kMaster));
    const auto gen0 = slots.generation(0, kMaster);
    rig.switchTo(1);
    slots.setScenes(1, -1);
    CHECK_FALSE(slots.live(0, kMaster));
    CHECK(slots.mounted(0, kMaster));
    CHECK(slots.generation(0, kMaster) != gen0); // the GUI's handles went with it
    CHECK(slots.controls(0, kMaster) == nullptr);
    CHECK_FALSE(slots.busy());
    // Under concurrent Multi-Rack (`ADR-TWL-05`), scene 0 and scene 1 both stay live (`tracks.setScenes(0, 1)`)
    // and sum in `mainBus`: scene 0 (dry/unslotted here) + scene 1 (`wet`) = `2.0f * wet`.
    rig.note();
    CHECK(rig.settled() == Catch::Approx(2.0f * wet));

    CHECK(slots.saveDirty(store).value() == 1); // the state taken when it went down
    CHECK(slots.ref(0, kMaster)->stateFile != saved);

    // Back: a new instance with the edited state (×0.75 = 3×wet summed across both active Racks -> `6.0f * wet`).
    slots.setScenes(1, 0);
    rig.switchTo(0);
    slots.setScenes(0, -1);
    rig.note();
    CHECK(rig.settled() == Catch::Approx(6.0f * wet));
    auto st = slots.state(0, kMaster);
    REQUIRE(st);
    CHECK(st.value().size() == 1);
    CHECK(static_cast<int>(st.value()[0]) == 75);
    for (int k = 0; k < 4; ++k)
        rig.block();
    slots.idle(0);
    rig.bridge->collect();
    fs::remove_all(dir);
}

TEST_CASE("plugin fx: processing starts and stops on the audio thread", "[plugin][fx][clap-rules][engine]")
{
    Probe probe;
    DsoRegistry reg;
    auto rig = std::make_unique<Rig>();
    auto tracks = std::make_unique<PluginTracks>(reg, *rig->bridge, 44100.0);
    auto slots = std::make_unique<PluginFxSlots>(reg, *rig->bridge, 44100.0);
    const std::string lib = plugintest::effectFixture();
    rig->setPlugin(0, kFx1);
    rig->install(0);
    REQUIRE(slots->mount(0, kFx1, lib, "test.stereo"));
    CHECK(probe.starts() == 0); // mounting it on the message thread does not start it
    REQUIRE(tracks->mount(0, kTrack, lib, "test.instrument"));
    rig->note();
    rig->settled();
    CHECK(probe.starts() == 2); // the instrument and the effect, on the audio thread

    SECTION("uninstalled")
    {
        slots->unmount(0, kFx1);
        CHECK_FALSE(slots->mounted(0, kFx1));
        for (int k = 0; k < 4; ++k)
            rig->block();
        CHECK(probe.stops() == 1);
        slots->idle(0);
        rig->bridge->collect();
        CHECK(rig->e->fxPlugin(0, kFx1) == nullptr);
    }
    SECTION("its scene switched away, then taken down")
    {
        auto* node = slots->node(0, kFx1);
        REQUIRE(node != nullptr);
        REQUIRE(node->instance().processingNow());
        node->retain();
        // Multi-Rack v5: switching UI/engine focus to Scene 1 leaves Scene 0's FX running until slots->setScenes() tears it down.
        rig->switchTo(1);
        CHECK(node->instance().processingNow());
        CHECK(probe.stops() == 0);
        slots->setScenes(1, -1);
        CHECK_FALSE(slots->live(0, kFx1));
        for (int k = 0; k < 4; ++k)
            rig->block();
        CHECK_FALSE(node->instance().processingNow());
        CHECK(probe.stops() >= 1);
        slots->idle(0);
        rig->bridge->collect();
        CHECK(rig->e->fxPlugin(0, kFx1) == nullptr);
        CHECK(node->refs() == 1); // only ours is left
        node->release();
    }
    SECTION("still installed when the engine is torn down: stopped by its destructor as its last audio call")
    {
        slots.reset();
        tracks.reset();
        rig.reset();
        CHECK(probe.stops() == 2);
    }
    probe.inTurn();
}

namespace
{
int gainOf(const plugin::clap::StateStore& store, const std::string& id)
{
    auto st = store.get(id);
    REQUIRE(st);
    REQUIRE(st.value().size() == 1);
    return static_cast<int>(st.value()[0]);
}
} // namespace

TEST_CASE("plugin fx: a preset's fresh instance takes the live one's place", "[plugin][fx][engine][presets]")
{
    namespace fs = std::filesystem;
    const std::string dir = base::os::tempDirectory() + "/clap-fx-replace-" + std::to_string(base::os::processId());
    fs::remove_all(dir);
    const plugin::clap::StateStore store(dir);
    DsoRegistry reg;
    Rig rig;
    const std::string lib = plugintest::effectFixture();
    PluginTracks tracks(reg, *rig.bridge, 44100.0);
    PluginFxSlots slots(reg, *rig.bridge, 44100.0);
    REQUIRE(tracks.mount(0, kTrack, lib, "test.instrument"));
    rig.setPlugin(0, kFx1);
    rig.install(0);
    REQUIRE(slots.mount(0, kFx1, lib, "test.stereo"));
    rig.note();
    const float wet = rig.settled();
    REQUIRE(wet > 0.01f);
    auto* old = slots.node(0, kFx1);
    const auto gen = slots.generation(0, kFx1);

    // Refused: another plug-in, an active instance.
    {
        auto other = Instance::create(reg, lib, "test.mono", Role::Effect);
        REQUIRE(other);
        CHECK_FALSE(slots.replace(0, kFx1, std::move(other.value()), {}, {}, {}));
        auto active = Instance::create(reg, lib, "test.stereo", Role::Effect);
        REQUIRE(active);
        REQUIRE(active.value()->activate(44100.0));
        CHECK_FALSE(slots.replace(0, kFx1, std::move(active.value()), {}, {}, {}));
        CHECK(slots.node(0, kFx1) == old);
    }
    // The preset's instance (gain 50, inactive) with its state: live at once, in the engine, from the next block.
    auto fresh = Instance::create(reg, lib, "test.stereo", Role::Effect);
    REQUIRE(fresh);
    const std::vector<std::byte> state{std::byte{50}};
    REQUIRE(fresh.value()->loadState(state));
    auto* raw = fresh.value().get();
    REQUIRE(slots.replace(0, kFx1, std::move(fresh.value()), state, {}, "plugin:half"));
    REQUIRE(slots.live(0, kFx1));
    CHECK(&slots.node(0, kFx1)->instance() == raw); // that instance, not a new one
    CHECK(slots.generation(0, kFx1) != gen);
    CHECK(slots.ref(0, kFx1)->presetRef == "plugin:half");
    CHECK(rig.settled() == Catch::Approx(2.0f * wet));
    CHECK(rig.e->fxPlugin(0, kFx1) == slots.node(0, kFx1));
    // Its state is not in the store yet: the next autosave puts it there.
    CHECK(slots.saveDirty(store).value() == 1);
    CHECK(gainOf(store, slots.ref(0, kFx1)->stateFile) == 50);
    slots.setPresetRef(0, kFx1, {});
    CHECK(slots.ref(0, kFx1)->presetRef.empty());
    slots.idle(0);
    rig.bridge->collect();
    fs::remove_all(dir);
}

TEST_CASE("plugin fx: saves keep the knob turns still queued for the audio thread", "[plugin][fx][state]")
{
    namespace fs = std::filesystem;
    const std::string dir = base::os::tempDirectory() + "/clap-fx-settle-" + std::to_string(base::os::processId());
    fs::remove_all(dir);
    const plugin::clap::StateStore store(dir);
    DsoRegistry reg;
    Rig rig; // nothing renders below unless the test runs blocks: the turns stay queued
    const std::string lib = plugintest::effectFixture();
    PluginFxSlots slots(reg, *rig.bridge, 44100.0);
    rig.setPlugin(0, kMaster);
    rig.setPlugin(1, kMaster);
    rig.install(0);
    REQUIRE(slots.mount(0, kMaster, lib, "test.stereo"));
    REQUIRE(slots.mount(1, kMaster, lib, "test.stereo"));
    auto& inst = slots.node(0, kMaster)->instance();

    // An autosave right after a turn: written without it, and still dirty so the next one has it.
    REQUIRE(inst.setValue(kGain, 60.0));
    CHECK(slots.saveDirty(store).value() == 1);
    CHECK(gainOf(store, slots.ref(0, kMaster)->stateFile) == 25);
    CHECK(inst.stateDirty());
    // A user SAVE (settled): with it, though no block ran.
    CHECK(slots.saveDirty(store, true).value() == 1);
    CHECK(gainOf(store, slots.ref(0, kMaster)->stateFile) == 60);
    // Delivered by a block: the next autosave writes it once more and cleans the flag.
    rig.settled();
    CHECK(slots.saveDirty(store).value() == 1);
    CHECK_FALSE(inst.stateDirty());
    CHECK(slots.saveDirty(store).value() == 0);

    // A turn, then the scene leaves the window before any block: the state it keeps has the turn.
    REQUIRE(slots.node(0, kMaster)->instance().setValue(kGain, 70.0));
    slots.setScenes(1, -1);
    CHECK_FALSE(slots.live(0, kMaster));
    auto kept = slots.state(0, kMaster);
    REQUIRE(kept);
    REQUIRE(kept.value().size() == 1);
    CHECK(static_cast<int>(kept.value()[0]) == 70);
    // A live slot's state() is settled too.
    REQUIRE(slots.node(1, kMaster)->instance().setValue(kGain, 40.0));
    auto now = slots.state(1, kMaster);
    REQUIRE(now);
    CHECK(static_cast<int>(now.value()[0]) == 40);
    // An unmount keeps nothing of the slot.
    slots.unmount(1, kMaster);
    CHECK_FALSE(slots.mounted(1, kMaster));
    slots.idle(0);
    rig.bridge->collect();
    fs::remove_all(dir);
}
