// The PLUGIN tracks of a project in the engine (plugin/host/PluginTracks): only the current and the queued scene's
// plug-ins are live instances; a scene switch lets the outgoing plug-in ring out, then it is taken down to stored
// state; stored state comes back when its scene is queued; unmount and replace. A project's reference: the binary
// found by the scanner, the state in the bundle's state store, autosave of the changed states only.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginTracks.h"
#include "plugin/scan/Scanner.h"

#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <vector>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugin::host::PluginRef;
using plugin::host::PluginTracks;

namespace
{
constexpr int kTrack = 2;

struct EngineRig
{
    plugintest::AudioThread audio;
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);

    EngineRig()
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        for (int s = 0; s < base::kScenes; ++s)
            e->router().setTrackParam(s, kTrack, engine::notes::TrackField::Type,
                                      static_cast<float>(model::TrackType::Plugin));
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
        float p = 0.0f;
        for (float v : l)
            p = std::max(p, std::fabs(v));
        return p;
    }
    void note(int velocity)
    {
        engine::notes::LiveNote n;
        n.track = static_cast<std::uint8_t>(kTrack);
        n.velocity = static_cast<std::uint8_t>(velocity);
        n.key = 64;
        REQUIRE(bridge->postNote(n));
    }
    void switchTo(int scene)
    {
        REQUIRE(bridge->post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request,
                                                        static_cast<std::uint8_t>(scene), 0}));
        for (int k = 0; k < 8 && e->currentScene() != scene; ++k)
            block();
        REQUIRE(e->currentScene() == scene);
    }
};

std::vector<std::byte> stateWithGain(DsoRegistry& reg, double gain)
{
    auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(r);
    REQUIRE(r.value()->setValue(1, gain)); // inactive: flushed on this thread
    auto st = r.value()->saveState();
    REQUIRE(st);
    return st.value();
}
} // namespace

TEST_CASE("plugin tracks: only the current and queued scenes are live; switches ring out", "[plugin][engine][scene]")
{
    DsoRegistry reg;
    EngineRig rig;
    auto& fx = [&]() -> FixtureIntrospect& {
        auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
        REQUIRE(r);
        return plugintest::introspect(*r.value());
    }();
    fx.reset();
    fx.releaseFrames = 200;
    const std::string synth = plugintest::behaviourFixture();
    {
        PluginTracks tracks(reg, *rig.bridge, 44100.0);
        REQUIRE(tracks.mount(0, kTrack, synth, "test.synth.clap"));
        REQUIRE(tracks.mount(1, kTrack, synth, "test.synth.clap"));
        REQUIRE(tracks.mount(5, kTrack, synth, "test.synth.clap", stateWithGain(reg, 0.5)));
        CHECK_FALSE(tracks.mount(6, kTrack, synth, "no.such.plugin"));
        CHECK_FALSE(tracks.mounted(6, kTrack));
        CHECK(tracks.live(0, kTrack)); // the current scene
        CHECK_FALSE(tracks.live(1, kTrack));
        tracks.setScenes(0, 1);
        CHECK(tracks.live(1, kTrack)); // queued: ready before the switch
        CHECK_FALSE(tracks.live(5, kTrack));
        CHECK(tracks.mounted(5, kTrack));
        rig.block();
        CHECK(rig.e->instrument(0, kTrack) == tracks.node(0, kTrack));
        CHECK(rig.e->instrument(1, kTrack) == tracks.node(1, kTrack));

        rig.note(127);
        rig.block();
        CHECK(rig.block() == Catch::Approx(0.5f));

        // Switch to scene 1; scene 0 leaves the window and rings out (the note was released by the switch).
        rig.switchTo(1);
        tracks.setScenes(1, 5);
        CHECK(tracks.busy());
        CHECK(tracks.live(5, kTrack));
        std::uint32_t now = 0;
        int frames = 0;
        while (tracks.busy() && frames < 200)
        {
            rig.block();
            tracks.idle(now += 10);
            ++frames;
        }
        CHECK_FALSE(tracks.busy());
        CHECK(frames < 20); // released and asleep well before kTailWaitMs
        CHECK_FALSE(tracks.live(0, kTrack));
        CHECK(tracks.mounted(0, kTrack));
        auto st0 = tracks.state(0, kTrack);
        REQUIRE(st0);
        CHECK_FALSE(st0.value().empty());
        for (int k = 0; k < 4; ++k)
            rig.block();
        tracks.idle(now += 10);
        CHECK(rig.e->instrument(0, kTrack) == nullptr);

        // Scene 5's stored state came back with its instance: half the level.
        rig.switchTo(5);
        tracks.setScenes(5, -1);
        rig.note(127);
        rig.block();
        CHECK(rig.block() == Catch::Approx(0.25f));
        for (int k = 0; k < 40 && tracks.busy(); ++k)
        {
            rig.block();
            tracks.idle(now += 10);
        }
        CHECK_FALSE(tracks.busy()); // scene 1 never played: the switch's all-notes-off did not wake it
        CHECK_FALSE(tracks.live(1, kTrack));

        // Unmount the playing scene's plug-in: it is detached (fades out), uninstalled, gone.
        tracks.unmount(5, kTrack);
        CHECK_FALSE(tracks.mounted(5, kTrack));
        for (int k = 0; k < 8 && tracks.busy(); ++k)
        {
            rig.block();
            tracks.idle(now += 10);
        }
        CHECK_FALSE(tracks.busy());
        for (int k = 0; k < 4; ++k)
            rig.block();
        tracks.idle(now += 10);
        CHECK(rig.e->instrument(5, kTrack) == nullptr);
        CHECK(rig.block() == 0.0f);

        // Scene 0 again: its saved state is restored into a new instance.
        tracks.setScenes(0, -1);
        CHECK(tracks.live(0, kTrack));
        rig.switchTo(0);

        // Leaving and coming back before the voices rang out keeps the same instance.
        rig.note(127);
        rig.block();
        auto* kept = tracks.node(0, kTrack);
        tracks.setScenes(1, -1); // (the engine stays on scene 0: the note keeps it processing)
        rig.block();
        tracks.idle(now += 10);
        CHECK(tracks.busy());
        tracks.setScenes(0, -1);
        CHECK_FALSE(tracks.busy());
        CHECK(tracks.node(0, kTrack) == kept);
        CHECK(tracks.live(0, kTrack));
        CHECK(rig.block() > 0.0f);
    }
    for (int k = 0; k < 4; ++k)
        rig.block();
    rig.bridge->collect();
    CHECK(fx.wrongThread == 0);
}

TEST_CASE("plugin tracks: a project's reference resolves through the scanner; autosave writes changed states",
          "[plugin][engine][state]")
{
    namespace fs = std::filesystem;
    const std::string dir = base::os::tempDirectory() + "/clap-tracks-ref-" + std::to_string(base::os::processId());
    fs::remove_all(dir);
    fs::create_directories(dir);
    plugin::scan::ScanOptions o;
    plugintest::setProbe(o, CLAP_PROBE_TOOL);
    o.workDir = dir;
    plugin::scan::Scanner scanner(o);
    const std::string synth = fs::weakly_canonical(plugintest::behaviourFixture()).string();
    scanner.scan(synth);
    const plugin::clap::StateStore store(dir + "/states");

    // The binary: the hint when it holds the plug-in, else wherever the scanner found it; a clear reason otherwise.
    PluginRef ref;
    ref.pluginId = "test.synth.clap";
    ref.pathHint = "/moved/away/plugins.clap";
    auto bin = plugin::host::resolveBinary(ref, scanner);
    REQUIRE(bin);
    CHECK(bin.value() == synth);
    PluginRef missing;
    missing.pluginId = "no.such.plugin";
    auto none = plugin::host::resolveBinary(missing, scanner);
    REQUIRE_FALSE(none);
    CHECK(none.error().message == "The plug-in is not installed");
    CHECK_FALSE(plugin::host::resolveBinary(PluginRef {}, scanner));

    DsoRegistry reg;
    EngineRig rig;
    std::uint32_t now = 0;
    {
        PluginTracks tracks(reg, *rig.bridge, 44100.0);
        ref.bypass = true;
        ref.presetRef = "factory:Lead";
        REQUIRE(tracks.mount(0, kTrack, ref, scanner, store));
        auto back = tracks.ref(0, kTrack);
        REQUIRE(back);
        CHECK(back->pathHint == synth); // the resolved binary is the next hint
        CHECK(back->bypass);
        CHECK(back->presetRef == "factory:Lead");
        CHECK(back->stateFile.empty()); // defaults
        CHECK_FALSE(tracks.ref(3, kTrack));
        auto written = tracks.saveDirty(store);
        REQUIRE(written);
        CHECK(written.value() == 0); // nothing changed yet

        // An edit dirties the state: autosave writes it once.
        REQUIRE(tracks.node(0, kTrack)->instance().setValue(1, 0.5));
        rig.block();
        written = tracks.saveDirty(store);
        REQUIRE(written);
        CHECK(written.value() == 1);
        const std::string saved = tracks.ref(0, kTrack)->stateFile;
        CHECK(saved.rfind("sha256:", 0) == 0);
        written = tracks.saveDirty(store);
        REQUIRE(written);
        CHECK(written.value() == 0);

        // The saved reference mounts the same sound elsewhere (scene 1, queued, then current).
        PluginRef copy = *tracks.ref(0, kTrack);
        REQUIRE(tracks.mount(1, kTrack, copy, scanner, store));
        CHECK(tracks.ref(1, kTrack)->stateFile == saved);
        tracks.setScenes(0, 1);
        rig.block();
        rig.switchTo(1);
        tracks.setScenes(1, -1);
        rig.note(127);
        rig.block();
        CHECK(rig.block() == Catch::Approx(0.25f)); // gain 0.5
        for (int k = 0; k < 40 && tracks.busy(); ++k)
        {
            rig.block();
            tracks.idle(now += 10);
        }
        // Scene 0 was taken down with its state already in the store: nothing new to write.
        written = tracks.saveDirty(store);
        REQUIRE(written);
        CHECK(written.value() == 0);

        // A damaged state file mounts the plug-in with its defaults and says why.
        {
            std::ofstream f(store.pathOf(saved), std::ios::binary | std::ios::app);
            f << "x";
        }
        REQUIRE(tracks.mount(5, kTrack, copy, scanner, store));
        CHECK(tracks.lastError() == "The plug-in state is damaged");
        CHECK(tracks.ref(5, kTrack)->stateFile.empty());
    }
    for (int k = 0; k < 4; ++k)
        rig.block();
    rig.bridge->collect();
    std::error_code ec;
    fs::remove_all(dir, ec);
}
