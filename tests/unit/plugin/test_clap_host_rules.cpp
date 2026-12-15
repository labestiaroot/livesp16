// The CLAP host against the rules the effect fixture holds it to (tests/fixtures/clap/FixtureProbe.h), the ones PR
// #16's rule fix covered on v1: one clap_entry init per library whoever uses it, start / stop_processing on the audio
// thread (a PLUGIN track's instrument retired, leaving its scene, or still installed when its engine goes), an active
// plug-in's flush only on the audio thread, BYPASS and a detach ending the notes the plug-in holds, the transport's
// time signature declared, and a plug-in whose start_processing fails: silent, its edits still delivered, logged once,
// never detached (nor deactivated by a restart) while the audio thread is inside its flush.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "plugin/adapters/PluginInstrument.h"
#include "plugin/host/PluginTracks.h"
#include "plugin/scan/Probe.h"

#include "base/Log.h"
#include "base/os/DynLib.h"

#include "fixtures/clap/FixtureProbe.h"

#include <clap/ext/params.h>

#include <catch_amalgamated.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using plugin::adapters::PluginInstrument;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using NK = engine::notes::NoteKind;
using P = ClapFixtureProbe;

namespace
{
constexpr clap_id kGain = 42;
constexpr int kTrack = 5;

// The test's own handle on the fixture library keeps it, and its probe, loaded for the whole test.
class Fixture
{
public:
    using Count = std::atomic<int> P::*;
    Fixture()
    {
        auto lib = base::os::DynLib::open(plugintest::effectFixture());
        REQUIRE(lib);
        lib_ = std::move(lib.value());
        const auto probe = lib_.function<ClapFixtureProbeFn>("clap_fixture_probe");
        REQUIRE(probe != nullptr);
        probe_ = probe();
        for (Count c : kCounts)
            was_.emplace_back(c, (probe_->*c).load());
    }
    P* operator->() const noexcept { return probe_; }
    P& probe() const noexcept { return *probe_; }
    int was(Count c) const
    {
        for (const auto& [k, v] : was_)
            if (k == c)
                return v;
        return 0;
    }
    int delta(Count c) const { return (probe_->*c).load() - was(c); }
    // Every call the host made was one CLAP allows, in the state and on the thread CLAP gives it.
    void checkInTurn() const
    {
        CHECK(delta(&P::outOfTurn) == 0);
        CHECK(delta(&P::wrongThread) == 0);
        CHECK(delta(&P::strayDeinits) == 0);
        CHECK(delta(&P::refusedInits) == 0);
        CHECK(delta(&P::deinitsWithLiveInstances) == 0);
        CHECK(delta(&P::activeFlushesOffAudio) == 0);
    }
    void requestFlush() const
    {
        const auto request = lib_.function<ClapFixtureRequestFlushFn>("clap_fixture_request_flush");
        REQUIRE(request != nullptr);
        request();
    }

private:
    static constexpr Count kCounts[] = {&P::inits,           &P::deinits,
                                        &P::refusedInits,    &P::deinitsWithLiveInstances,
                                        &P::strayDeinits,    &P::instances,
                                        &P::processing,      &P::starts,
                                        &P::stops,           &P::outOfTurn,
                                        &P::wrongThread,     &P::processCalls,
                                        &P::activeFlushes,   &P::activeFlushesOffAudio,
                                        &P::inactiveFlushes, &P::heldKeys,
                                        &P::noteOns,         &P::chokes};
    base::os::DynLib lib_;
    P* probe_ = nullptr;
    std::vector<std::pair<Count, int>> was_;
};

std::unique_ptr<Instance> make(DsoRegistry& reg, const char* id, Role role = Role::Instrument,
                               const std::string& path = plugintest::effectFixture())
{
    auto r = Instance::create(reg, path, id, role);
    REQUIRE(r);
    return std::move(r.value());
}

// One instrument wrapped as a PLUGIN track's source, rendered on its own audio thread.
struct Node
{
    DsoRegistry reg;
    plugintest::AudioThread audio;
    PluginInstrument* node = nullptr;
    engine::BlockContext ctx = {};
    plugintest::Block out;

    Node()
    {
        auto inst = make(reg, "test.instrument");
        REQUIRE(inst->activate(44100.0));
        node = new PluginInstrument(std::move(inst));
    }
    ~Node() { node->release(); }
    Instance& inst() { return node->instance(); }
    bool block(std::initializer_list<engine::notes::NoteEvent> events = {})
    {
        out = plugintest::Block();
        audio.run(
            [&]
            {
                for (const auto& e : events)
                    node->push(e);
                out.wrote = node->render(ctx, out.l.data(), out.r.data());
            });
        return out.wrote;
    }
    float heard(std::initializer_list<engine::notes::NoteEvent> events = {})
    {
        return block(events) ? out.peak() : 0.0f;
    }
};

struct EngineRig
{
    plugintest::AudioThread audio;
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);

    EngineRig()
    {
        e->prepare(engine::EngineConfig());
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        for (int s = 0; s < base::kScenes; ++s)
            e->router().setTrackParam(s, kTrack, engine::notes::TrackField::Type,
                                      static_cast<float>(model::TrackType::Plugin));
    }
    float block()
    {
        std::array<float*, engine::Engine::kOutputs> outs = {};
        outs[0] = l.data();
        outs[1] = r.data();
        engine::AudioIO io;
        io.out = outs.data();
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
        REQUIRE(bridge->post(
            engine::bridge::SwitchMsg{engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(scene), 0}));
        for (int k = 0; k < 8 && e->currentScene() != scene; ++k)
            block();
        REQUIRE(e->currentScene() == scene);
    }
};

int logLines(const std::string& path, const std::string& text)
{
    std::ifstream f(path);
    int n = 0;
    for (std::string line; std::getline(f, line);)
        n += line.find(text) != std::string::npos ? 1 : 0;
    return n;
}
} // namespace

TEST_CASE("clap rules: one clap_entry init per library, whoever uses it and however its path is spelt",
          "[plugin][clap-rules]")
{
    Fixture fx;
    {
        INFO("an earlier test left an instance of the fixture library alive");
        REQUIRE(fx->instances == 0);
    }
    const std::string path = plugintest::effectFixture();
    const auto p = std::filesystem::path(path);
    const std::string spelt = (p.parent_path() / "." / p.filename()).string();
    {
        DsoRegistry live, offline; // the live host and an offline render's host
        auto instrument = make(live, "test.instrument");
        CHECK(fx.delta(&P::inits) == 1);
        auto effect = make(offline, "test.stereo", Role::Effect);
        auto other = make(live, "test.mono", Role::Effect, spelt); // the same file by another path
        auto probed = plugin::scan::probeBinary(path);             // the scanner's probe (a child process in the app)
        CHECK(probed);
        CHECK(fx.delta(&P::inits) == 1);
        CHECK(fx.delta(&P::refusedInits) == 0);
        instrument.reset();
        other.reset();
        CHECK(fx.delta(&P::deinits) == 0); // the effect still uses the library
        effect.reset();
        CHECK(fx.delta(&P::deinits) == 0); // the registries still hold it
    }
    CHECK(fx.delta(&P::inits) == 1);
    CHECK(fx.delta(&P::deinits) == 1);
    CHECK(fx.delta(&P::instances) == 0);
    fx.checkInTurn();
}

TEST_CASE("clap rules: the init path of a macOS bundle is the bundle", "[plugin][clap-rules]")
{
    using plugin::clap::clapInitPath;
    CHECK(clapInitPath("/Library/Audio/Plug-Ins/CLAP/Anvil.clap/Contents/MacOS/Anvil") ==
          "/Library/Audio/Plug-Ins/CLAP/Anvil.clap");
    CHECK(clapInitPath("/usr/lib/clap/anvil.clap") == "/usr/lib/clap/anvil.clap");
    CHECK(clapInitPath("/x/Contents/MacOS/anvil") == "/x/Contents/MacOS/anvil"); // not inside a .clap bundle
    CHECK(clapInitPath("anvil.clap") == "anvil.clap");
}

TEST_CASE("clap rules: processing starts and stops on the audio thread", "[plugin][clap-rules][engine]")
{
    Fixture fx;
    REQUIRE(fx->instances == 0);
    DsoRegistry reg;
    auto rig = std::make_unique<EngineRig>();
    auto tracks = std::make_unique<plugin::host::PluginTracks>(reg, *rig->bridge, 44100.0);
    REQUIRE(tracks->mount(0, kTrack, plugintest::effectFixture(), "test.instrument"));
    CHECK(fx.delta(&P::starts) == 0); // mounting it on the message thread does not start it
    rig->note(100);
    rig->block();
    CHECK(rig->block() > 0.1f);
    CHECK(fx.delta(&P::starts) == 1);
    CHECK(fx.delta(&P::heldKeys) == 1);

    SECTION("retired: unmounted")
    {
        tracks->unmount(0, kTrack);
        for (int k = 0; k < 8 && tracks->busy(); ++k)
        {
            rig->block();
            tracks->idle(0);
        }
        REQUIRE_FALSE(tracks->busy());
        CHECK(fx.delta(&P::stops) == 1);
        for (int k = 0; k < 4; ++k)
            rig->block();
        rig->bridge->collect();
        CHECK(fx.delta(&P::instances) == 0);
    }
    SECTION("focus switches keep populated rack live; explicit unmount stops and retires")
    {
        rig->switchTo(1);
        tracks->setScenes(1, -1);
        CHECK(tracks->live(0, kTrack));
        CHECK(fx.delta(&P::stops) == 0);
        CHECK(fx.delta(&P::instances) == 1);

        tracks->unmount(0, kTrack);
        std::uint32_t now = 0;
        for (int k = 0; k < 200 && tracks->busy(); ++k)
        {
            rig->block();
            tracks->idle(now += 50);
        }
        REQUIRE_FALSE(tracks->busy());
        CHECK(fx.delta(&P::stops) == 1);
        CHECK(fx.delta(&P::heldKeys) == 0);
        for (int k = 0; k < 4; ++k)
            rig->block();
        rig->bridge->collect();
        CHECK(fx.delta(&P::instances) == 0);
    }
    SECTION("still installed when the engine is torn down: stopped by its destructor as its last audio call")
    {
        tracks.reset();
        rig.reset(); // no audio thread is left
        CHECK(fx.delta(&P::stops) == 1);
        CHECK(fx.delta(&P::instances) == 0);
    }
    CHECK(fx.delta(&P::processing) == 0);
    fx.checkInTurn();
}

TEST_CASE("clap rules: an active plug-in's flush is the audio thread's", "[plugin][clap-rules]")
{
    Fixture fx;
    // Inactive: flushed on the main thread at once (CLAP allows it there only then).
    {
        DsoRegistry reg;
        auto idle = make(reg, "test.instrument");
        REQUIRE(idle->setValue(kGain, 30.0));
        CHECK(fx.delta(&P::inactiveFlushes) == 1);
        // Its own request_flush (sp16plugins 6.7 / 10.3): flushed by the next idle(), on the main thread, once.
        fx.requestFlush();
        CHECK(fx.delta(&P::inactiveFlushes) == 1);
        idle->idle(0);
        CHECK(fx.delta(&P::inactiveFlushes) == 2);
        idle->idle(1);
        CHECK(fx.delta(&P::inactiveFlushes) == 2);
    }
    Node n; // the newest instance: the one the fixture's request_flush asks for
    // Active and asleep (nothing started it): the plug-in's request is delivered by the next audio block.
    REQUIRE_FALSE(n.inst().processingNow());
    const int calls = fx->processCalls;
    fx.requestFlush();
    n.inst().idle(0);
    CHECK(fx.delta(&P::activeFlushes) == 0); // never from the main thread while active
    n.block();
    CHECK(fx->processCalls - calls + fx.delta(&P::activeFlushes) >= 1);
    REQUIRE(n.inst().setValue(kGain, 60.0));
    n.inst().idle(1);
    n.block();
    double v = 0.0;
    const auto* params = static_cast<const clap_plugin_params_t*>(n.inst().extension(CLAP_EXT_PARAMS));
    REQUIRE(params->get_value(n.inst().plugin(), kGain, &v));
    CHECK(v == 60.0);

    // Bypassed: still delivered on the audio thread.
    n.node->setBypass(true);
    fx.requestFlush();
    REQUIRE(n.inst().setValue(kGain, 70.0));
    n.inst().idle(2);
    n.block();
    REQUIRE(params->get_value(n.inst().plugin(), kGain, &v));
    CHECK(v == 70.0);
    fx.checkInTurn();
}

TEST_CASE("clap rules: BYPASS ends the notes an instrument holds; nothing reaches it under BYPASS",
          "[plugin][clap-rules][bypass]")
{
    Fixture fx;
    Node n;
    CHECK(n.heard({plugintest::note(NK::On, 0, 60, 127, 1)}) > 0.1f);
    CHECK(fx.delta(&P::heldKeys) == 1);

    n.node->setBypass(true);
    // PR-C3: click-free 1-block AllOff fade-out (not a hard Choke). Block 1 runs the fade 1 -> 0
    // (immediate-release fixture: silent but still runs the fade block); block 2 is fully silent.
    const bool fadeWrote = n.block();
    CHECK(fadeWrote); // fade block ran (its output ramped to silence)
    CHECK(n.out.peak() == 0.0f);
    CHECK(fx.delta(&P::chokes) == 0); // AllOff, not a hard Choke
    CHECK(fx.delta(&P::heldKeys) == 0);
    CHECK_FALSE(n.block()); // block 2: bypassGain 0, unheard flush only
    CHECK(n.heard() == 0.0f);
    // Released under BYPASS: the note-off does not reach the plug-in; nor does a note struck under BYPASS.
    CHECK(n.heard({plugintest::note(NK::Off, 0, 60, 0, 1), plugintest::note(NK::On, 3, 64, 127, 2)}) == 0.0f);
    CHECK(n.heard({plugintest::note(NK::Off, 0, 64, 0, 2)}) == 0.0f);
    CHECK(fx.delta(&P::chokes) == 0); // one AllOff per BYPASS, never a Choke
    CHECK(fx.delta(&P::noteOns) == 1);
    CHECK(fx.delta(&P::heldKeys) == 0);
    CHECK(n.node->bypassed());

    n.node->setBypass(false);
    CHECK(n.heard() == 0.0f); // nothing is left sounding
    CHECK(n.heard({plugintest::note(NK::On, 0, 62, 127, 3)}) > 0.1f);
    CHECK(fx.delta(&P::heldKeys) == 1);
    n.node->setBypass(true); // a note struck in this very block is released after it (dropped push + AllOff)
    CHECK(n.heard({plugintest::note(NK::On, 10, 65, 127, 4)}) == 0.0f);
    CHECK(fx.delta(&P::chokes) == 0);
    CHECK(fx.delta(&P::heldKeys) == 0);
    fx.checkInTurn();
}

TEST_CASE("clap rules: a detach (restart, unmount) ends the notes the plug-in holds", "[plugin][clap-rules]")
{
    Fixture fx;
    Node n;
    CHECK(n.heard({plugintest::note(NK::On, 0, 60, 127, 1)}) > 0.1f);
    CHECK(fx.delta(&P::heldKeys) == 1);
    REQUIRE_FALSE(n.inst().detach());
    n.block(); // fades out and stops processing
    REQUIRE(n.inst().detach());
    CHECK(fx.delta(&P::heldKeys) == 0);
    n.block({plugintest::note(NK::Off, 0, 60, 0, 1)}); // released while detached: dropped
    n.inst().attach();
    CHECK_FALSE(n.inst().sounding());
    CHECK(n.heard() == 0.0f);
    CHECK(fx.delta(&P::heldKeys) == 0);
    fx.checkInTurn();
}

TEST_CASE("clap rules: an instrument the engine drops from its fades lets go at once", "[plugin][clap-rules]")
{
    Fixture fx;
    Node n;
    CHECK(n.heard({plugintest::note(NK::On, 0, 60, 127, 1)}) > 0.1f);
    CHECK(fx.delta(&P::heldKeys) == 1);
    REQUIRE(n.inst().processingNow());
    n.audio.run([&] { n.node->drop(n.ctx); }); // pushed out by newer fades: never rendered again
    CHECK_FALSE(n.inst().processingNow());
    CHECK(fx.delta(&P::heldKeys) == 0);
    CHECK(n.inst().detach());                  // the host can retire it now
    n.audio.run([&] { n.node->drop(n.ctx); }); // a second drop does nothing
    CHECK(fx.delta(&P::heldKeys) == 0);
    fx.checkInTurn();
}

TEST_CASE("clap rules: the transport declares the time signature it fills", "[plugin][clap-rules]")
{
    Fixture fx;
    Node n;
    n.ctx.bpm = 96.0;
    n.ctx.playing = true;
    n.block({plugintest::note(NK::On, 0, 60, 127, 1)});
    CHECK(fx->tsigNum == 4);
    CHECK(fx->tsigDenom == 4);
    CHECK(fx->tempo == 96.0);
    CHECK(fx->playing);
}

TEST_CASE("clap rules: a plug-in that cannot start processing is silent, takes its edits, is logged once",
          "[plugin][clap-rules]")
{
    Fixture fx;
    struct Restore
    {
        P& p;
        ~Restore() { p.refuseStarts = false; }
    } restore{fx.probe()};
    fx->refuseStarts = true;
    const std::string log = (std::filesystem::temp_directory_path() / "clap-rules-start.log").string();
    std::filesystem::remove(log);
    REQUIRE(base::Log::instance().openFile(log));

    Node n; // created and activated: mounted
    CHECK(n.heard({plugintest::note(NK::On, 0, 60, 127, 1)}) == 0.0f);
    CHECK(n.heard() == 0.0f);
    for (std::uint32_t t = 0; t < 3; ++t)
        n.inst().idle(t);
    CHECK(n.inst().startRefused());
    base::Log::instance().sync();
    CHECK(logLines(log, "cannot start processing") == 1);

    // More edits than the edit queue holds, one per block: each reaches it by a flush on the audio thread.
    for (int i = 1; i <= 600; ++i)
    {
        REQUIRE(n.inst().setValue(kGain, i % 100));
        n.block();
        n.inst().idle(static_cast<std::uint32_t>(i));
    }
    CHECK_FALSE(n.inst().editsPending());
    double v = -1.0;
    const auto* params = static_cast<const clap_plugin_params_t*>(n.inst().extension(CLAP_EXT_PARAMS));
    REQUIRE(params->get_value(n.inst().plugin(), kGain, &v));
    CHECK(v == 0.0);
    CHECK(fx.delta(&P::activeFlushes) >= 600);
    CHECK(fx.delta(&P::processCalls) == 0);
    CHECK(fx.delta(&P::noteOns) == 0);
    CHECK(fx.delta(&P::starts) == 0);
    base::Log::instance().sync();
    CHECK(logLines(log, "cannot start processing") == 1);
    fx.checkInTurn();
}

TEST_CASE("clap rules: a plug-in that cannot start is not detached while the audio thread is inside its flush",
          "[plugin][clap-rules]")
{
    Fixture fx;
    struct Restore
    {
        P& p;
        ~Restore()
        {
            p.refuseStarts = false;
            p.holdFlush = false;
        }
    } restore{fx.probe()};
    fx->refuseStarts = true;
    Node n;
    REQUIRE(n.inst().setValue(kGain, 40.0));
    n.block(); // refused: the edit arrives by a flush on the audio thread
    REQUIRE(n.inst().startRefused());

    // The next edit's flush is held inside the plug-in while the main thread detaches it and restarts it.
    REQUIRE(n.inst().setValue(kGain, 50.0));
    fx->holdFlush = true;
    std::thread audio([&] { n.block(); });
    for (int k = 0; k < 5000 && ! fx->inFlush; ++k)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(fx->inFlush);
    CHECK_FALSE(n.inst().detach()); // it lets go when the flush returns
    n.inst().requestRestart();
    n.inst().idle(0); // the restart waits for it too: no deactivate meanwhile
    fx->holdFlush = false;
    audio.join();
    CHECK(n.inst().detach());
    for (std::uint32_t t = 1; t < 4 && n.inst().restartPending(); ++t)
        n.inst().idle(t);
    CHECK_FALSE(n.inst().restartPending());
    CHECK(n.inst().restarts() == 1);
    double v = 0.0;
    const auto* params = static_cast<const clap_plugin_params_t*>(n.inst().extension(CLAP_EXT_PARAMS));
    REQUIRE(params->get_value(n.inst().plugin(), kGain, &v));
    CHECK(v == 50.0);
    CHECK(fx.delta(&P::starts) == 0);
    fx.checkInTurn();
}

TEST_CASE("clap rules: a note the main thread's detach kept from an asleep plug-in is not counted as held",
          "[plugin][clap-rules]")
{
    Fixture fx;
    Node n;
    REQUIRE_FALSE(n.inst().processingNow());
    n.audio.run([&] { n.node->push(plugintest::note(NK::On, 0, 60, 127, 1)); }); // this block's note, then:
    REQUIRE(n.inst().detach()); // asleep: detached at once, before the block renders
    n.block();                  // the note is not delivered
    n.inst().attach();
    CHECK_FALSE(n.inst().sounding()); // nothing it holds keeps it awake
    CHECK(fx.delta(&P::noteOns) == 0);
    CHECK(n.heard({plugintest::note(NK::On, 0, 62, 127, 2)}) > 0.1f);
    CHECK(n.heard({plugintest::note(NK::Off, 0, 62, 0, 2)}) >= 0.0f);
    CHECK(fx.delta(&P::heldKeys) == 0);
    fx.checkInTurn();
}

TEST_CASE("clap rules: edits beyond one block's event list wait for the next block; only delivered ones count",
          "[plugin][clap-rules][state]")
{
    Fixture fx;
    Node n;
    n.block({plugintest::note(NK::On, 0, 60, 127, 1)}); // processing
    // 300 events: more than one block's list holds.
    for (int i = 1; i <= 100; ++i)
        REQUIRE(n.inst().setValue(kGain, i));
    n.block();
    CHECK(n.inst().editsUndelivered()); // a settled save still waits for the rest
    CHECK(n.inst().editsPending());
    n.block();
    CHECK_FALSE(n.inst().editsUndelivered());
    CHECK_FALSE(n.inst().editsPending());
    CHECK(n.inst().droppedEvents() == 0);
    double v = 0.0;
    const auto* params = static_cast<const clap_plugin_params_t*>(n.inst().extension(CLAP_EXT_PARAMS));
    REQUIRE(params->get_value(n.inst().plugin(), kGain, &v));
    CHECK(v == 100.0);
    fx.checkInTurn();
}

TEST_CASE("clap rules: a plug-in that cannot be activated again after a restart stays detached",
          "[plugin][clap-rules][restart]")
{
    Fixture fx;
    struct Restore
    {
        P& p;
        ~Restore() { p.refuseActivates = false; }
    } restore{fx.probe()};
    Node n;
    CHECK(n.heard({plugintest::note(NK::On, 0, 60, 127, 1)}) > 0.1f);
    fx->refuseActivates = true;
    n.inst().requestRestart();
    for (std::uint32_t t = 0; t < 8 && n.inst().restartPending(); ++t)
    {
        n.block();
        n.inst().idle(t);
    }
    REQUIRE_FALSE(n.inst().restartPending());
    CHECK_FALSE(n.inst().active());
    // Nothing reaches an inactive plug-in: no start_processing, no process, no flush.
    const int calls = fx->processCalls;
    CHECK(n.heard({plugintest::note(NK::On, 0, 62, 127, 2)}) == 0.0f);
    REQUIRE(n.inst().setValue(kGain, 60.0));
    n.block();
    n.inst().attach(); // nor once something asks for it again
    n.block();
    CHECK(fx->processCalls == calls);
    CHECK(fx.delta(&P::starts) == 1);
    fx.checkInTurn();
}
