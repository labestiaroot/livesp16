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
        // Scene 0 immediately reclaims `kept` in Phase::Live and keeps sounding; under Multi-Rack, Scene 1 was
        // activated/processed on the audio thread at line 187 (`processingNow() == true`) so it rings out/detaches
        // over `idle()` ticks before `tracks.busy()` returns false.
        CHECK(tracks.node(0, kTrack) == kept);
        CHECK(tracks.live(0, kTrack));
        CHECK(rig.block() > 0.0f);
        for (int k = 0; k < 250 && tracks.busy(); ++k)
        {
            rig.block();
            tracks.idle(now += 10);
        }
        CHECK_FALSE(tracks.busy());
        CHECK(tracks.node(0, kTrack) == kept);
        CHECK(tracks.live(0, kTrack));
    }
    for (int k = 0; k < 4; ++k)
        rig.block();
    rig.bridge->collect();
    CHECK(fx.wrongThread == 0);
}

TEST_CASE("plugin tracks: an instrument the engine dropped from its fades plays again when its scene comes back",
          "[plugin][engine][scene]")
{
    DsoRegistry reg;
    EngineRig rig;
    auto& fx = [&]() -> FixtureIntrospect& {
        auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
        REQUIRE(r);
        return plugintest::introspect(*r.value());
    }();
    fx.reset();
    fx.releaseFrames = 1 << 20; // it rings for as long as the test runs
    {
        PluginTracks tracks(reg, *rig.bridge, 44100.0);
        REQUIRE(tracks.mount(0, kTrack, plugintest::behaviourFixture(), "test.synth.clap"));
        rig.block();
        rig.note(127);
        rig.block();
        REQUIRE(rig.block() > 0.1f);
        auto* node = tracks.node(0, kTrack);
        // What the engine does to the oldest of a track's fading instruments when newer fades push it out.
        const auto dropped = [&] {
            REQUIRE(node->instance().processingNow());
            rig.audio.run([&] { node->drop(engine::BlockContext {}); });
            REQUIRE_FALSE(node->instance().processingNow());
        };

        SECTION("its slot leaving the window comes back before it was taken down")
        {
            rig.switchTo(1);
            tracks.setScenes(1, -1); // ringing out
            REQUIRE(tracks.busy());
            dropped();
            tracks.setScenes(0, -1); // back before the next UI frame took it down
        }
        SECTION("its slot stays live as the queued scene")
        {
            rig.switchTo(1);
            tracks.setScenes(1, 0);
            REQUIRE_FALSE(tracks.busy());
            dropped();
            tracks.idle(10);
            tracks.setScenes(0, -1);
        }
        CHECK(tracks.live(0, kTrack));
        CHECK(tracks.node(0, kTrack) == node);
        rig.switchTo(0);
        rig.note(127);
        rig.block();
        CHECK(rig.block() > 0.1f);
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
        CHECK(tracks.bypassed(0, kTrack));
        copy.bypass = false; // to be heard (BYPASS itself: test_clap_host_rules)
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

TEST_CASE("plugin tracks: a plug-in mounted bypassed is never rendered un-bypassed", "[plugin][engine][bypass]")
{
    DsoRegistry reg;
    EngineRig rig;
    const std::string synth = plugintest::behaviourFixture();
    {
        PluginTracks tracks(reg, *rig.bridge, 44100.0);
        rig.note(127); // already waiting when the plug-in is installed
        REQUIRE(tracks.mount(0, kTrack, synth, "test.synth.clap", {}, true));
        REQUIRE(tracks.live(0, kTrack));
        CHECK(tracks.node(0, kTrack)->bypassed()); // bypassed as it was installed, not after
        CHECK(tracks.ref(0, kTrack)->bypass);
        for (int k = 0; k < 3; ++k)
            CHECK(rig.block() == 0.0f);
    }
    for (int k = 0; k < 4; ++k)
        rig.block();
    rig.bridge->collect();
}

TEST_CASE("plugin tracks: BYPASS reaches the live instrument and one brought up later", "[plugin][engine][bypass]")
{
    DsoRegistry reg;
    EngineRig rig;
    const std::string synth = plugintest::behaviourFixture();
    {
        PluginTracks tracks(reg, *rig.bridge, 44100.0);
        REQUIRE(tracks.mount(0, kTrack, synth, "test.synth.clap"));
        REQUIRE(tracks.mount(1, kTrack, synth, "test.synth.clap"));
        tracks.setBypass(1, kTrack, true); // stored (not in the window): kept for its bring-up
        CHECK(tracks.bypassed(1, kTrack));
        rig.block();
        rig.note(127);
        rig.block();
        REQUIRE(rig.block() > 0.0f);
        tracks.setBypass(0, kTrack, true);
        CHECK(tracks.node(0, kTrack)->bypassed());
        CHECK(tracks.ref(0, kTrack)->bypass);
        rig.block();
        CHECK(rig.block() == 0.0f);
        tracks.setBypass(0, kTrack, false);
        CHECK_FALSE(tracks.node(0, kTrack)->bypassed());
        CHECK_FALSE(tracks.ref(0, kTrack)->bypass);

        tracks.setScenes(0, 1); // scene 1's plug-in comes up bypassed, before the engine renders it
        REQUIRE(tracks.live(1, kTrack));
        CHECK(tracks.node(1, kTrack)->bypassed());
        CHECK(tracks.ref(1, kTrack)->bypass);
        tracks.setBypass(16, kTrack, true); // out of range: nothing
    }
    for (int k = 0; k < 4; ++k)
        rig.block();
    rig.bridge->collect();
}

TEST_CASE("plugin tracks: a plug-in that will not start is tried once, stays in the project and is shown as failed",
          "[plugin][engine][failed]")
{
    DsoRegistry reg;
    EngineRig rig;
    const std::string synth = plugintest::behaviourFixture();
    auto probe = Instance::create(reg, synth, "test.synth.clap", Role::Instrument);
    REQUIRE(probe);
    FixtureIntrospect& fx = plugintest::introspect(*probe.value());
    fx.refuseActivate = true;
    const int before = fx.activates.load();
    {
        PluginTracks tracks(reg, *rig.bridge, 44100.0);
        tracks.setScenes(0, -1);
        REQUIRE(tracks.mount(0, kTrack, synth, "test.synth.clap"));
        CHECK_FALSE(tracks.live(0, kTrack));
        CHECK(tracks.failed(0, kTrack));
        CHECK(tracks.mounted(0, kTrack));
        CHECK(tracks.ref(0, kTrack).has_value()); // a save keeps it in the project
        CHECK_FALSE(tracks.lastError().empty());
        for (std::uint32_t k = 0; k < 10; ++k) // the UI frames: not created and dropped again on each
        {
            tracks.setScenes(0, -1);
            tracks.idle(k * 16);
        }
        CHECK(fx.activates.load() == before + 1);

        // Its scene leaves the window and comes back: tried again, and this time it starts.
        fx.refuseActivate = false;
        tracks.setScenes(1, -1);
        CHECK_FALSE(tracks.failed(0, kTrack));
        tracks.setScenes(0, -1);
        CHECK(tracks.live(0, kTrack));
        CHECK(fx.activates.load() == before + 2);
    }
    fx.refuseActivate = false;
    probe.value().reset();
    for (int k = 0; k < 4; ++k)
        rig.block();
    rig.bridge->collect();
}
