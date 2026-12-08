// RENDER AUDIO with CLAP plug-ins (domain::render over app/PluginHost::forRender): a render of a PLUGIN track's
// instrument through a CLAP gain on its insert and on MASTER equals the live engine's output of the same blocks (the
// MIX, and the track's stem against a live engine without MASTER); it hears the plug-ins as they are live now, not as
// last saved (a state held in memory, a preset with no state included), and leaves the autosave its work; its own
// instances take clap.render's offline mode (where a plug-in may allocate in its audio calls) and get their main-thread
// work between blocks on the render's clock; a render cancelled midway releases every instance at once and in turn (the
// strict fixture's CLAP rules); a plug-in that cannot be loaded renders as missing, as live, and the render says
// which; RENDER AUDIO through the router hosts them.
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/os/DynLib.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/rt/RealtimeContract.h"
#include "base/threads/ThreadMap.h"
#include "domain/FxEdits.h"
#include "domain/Render.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "gui/screens/render/RenderHost.h"
#include "model/Project.h"
#include "plugin/clap/Presets.h"
#include "plugin/host/PluginRef.h"
#include "unit/plugin/PluginTestUtil.h"

#include "fixtures/clap/FixtureProbe.h"

#include <clap/ext/render.h>
#include <clap/factory/preset-discovery.h>

#include "plugin/clap/StateFiles.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
namespace rd = domain::render;
constexpr int kSynth = 2;
const int kFx1 = engine::fxbank::insertSlot(kSynth, 0);
constexpr int kMaster = engine::fxbank::kMasterSlot;
constexpr clap_id kGain = 42;     // the effect fixture's gain: 0–100 %, 25 by default
constexpr clap_id kSynthGain = 1; // the behaviour fixture's: 0–2, 1 by default

model::EffectSlot& fxOf(model::Project& p, int slot, int scene, int track)
{
    return const_cast<model::EffectSlot&>(domain::fxSlotOf(p, slot, scene, track)); // the test's own project
}

// One bar at 120 BPM: track 3 a PLUGIN track playing `synth` on every beat, effect `insert` in its FX1 and `master` on
// MASTER ("" = none), both at MIX 100 %.
std::unique_ptr<model::Project> song(const std::string& synth, const std::string& insert, const std::string& master)
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    for (std::size_t s = 0; s < 16; s += 4)
        pat.cells[kSynth][s].trig = model::Trig::Full;
    auto& t = p->scenes[0].tracks[kSynth];
    t.type = model::TrackType::Plugin;
    t.plugin.id = synth;
    const auto put = [&](int slot, int track, const std::string& id) {
        if (id.empty())
            return;
        auto& fx = fxOf(*p, slot, 0, track);
        fx.type = model::EffectType::Plugin;
        fx.params[5] = 1.0;
        fx.plugin.id = id;
    };
    put(0, kSynth, insert);
    put(3, 0, master);
    return p;
}

// The live side: the CLAP folder (the behaviour and effect fixtures), the live engine with the project installed by
// its EngineSync, and app/PluginHost on it.
struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("render-plugins-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen";
    plugin::clap::DsoRegistry libraries; // outlives the engines
    app::EngineHost engine {2, 0, 44100.0};
    edit::CommandBus bus;
    std::unique_ptr<app::PluginHost> host;
    std::uint32_t now = 0;
    std::vector<std::vector<float>> bufs =
        std::vector<std::vector<float>>(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};

    Rig()
    {
        fs::remove_all(dir);
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap", clapDir / "effects.clap");
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
    }
    ~Rig()
    {
        host.reset();
        bus.setApplyHook({});
        fs::remove_all(dir);
    }
    void open(std::unique_ptr<model::Project> p)
    {
        bus.replaceProject(std::move(p));
        if (! host)
        {
            app::PluginHost::Options o;
            plugintest::setProbe(o.scan, CLAP_PROBE_TOOL);
            o.scan.workDir = dir.string();
            o.searchPaths = {clapDir.string()};
            o.background = false;
            o.autosaveMs = 1u << 30; // save() by hand
            o.sessionFolder = (dir / "session").string();
            host = std::make_unique<app::PluginHost>(
                libraries, engine.bridge(), 44100.0, bus, [this] { return bundle; }, std::move(o));
        }
        frame();
    }
    void frame() { host->frame(now += 16, 0, -1); }
    // One live block (the test's thread as the audio thread, as a render's own), then the UI frame.
    void block()
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = engine::Engine::kInputs;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt;
            engine.engine().process(io);
        }
        frame();
    }
    // The live engine driven as a render drives its own (domain/Render.cpp): scene 1 pattern 1 asked for, 16 stopped
    // blocks, PLAY, then `frames` of the main output.
    rd::Rendered take(std::size_t frames)
    {
        engine::bridge::SwitchMsg m;
        m.op = engine::bridge::SwitchOp::Request;
        REQUIRE(engine.bridge().post(m));
        for (int k = 0; k < 16; ++k)
            block();
        REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
        rd::Rendered t;
        const auto port = static_cast<std::size_t>(2 * static_cast<int>(engine::OutPort::Main));
        while (t.left.size() < frames)
        {
            block();
            t.left.insert(t.left.end(), bufs[port].begin(), bufs[port].end());
            t.right.insert(t.right.end(), bufs[port + 1].begin(), bufs[port + 1].end());
        }
        t.left.resize(frames);
        t.right.resize(frames);
        return t;
    }
};

rd::Rendered render(const model::Project& p, const rd::Job& job, const rd::Plugins& plugins,
                    const rd::SampleLookup& samples = {})
{
    rd::OfflineRender r(p, job, samples, plugins);
    for (int guard = 0; r.step(256) && guard < 100000; ++guard)
    {
    }
    REQUIRE(r.done());
    return r.take();
}

float peak(const std::vector<float>& v)
{
    float m = 0;
    for (float x : v)
        m = std::max(m, std::fabs(x));
    return m;
}

// Plug-ins from the build's fixture folder directly (no scan): the binary by the plug-in id's fixture, no stored
// states.
rd::Plugins fixturePlugins(plugin::clap::DsoRegistry& registry)
{
    rd::Plugins with;
    with.registry = &registry;
    with.binary = [](const plugin::host::PluginRef& ref) -> base::Result<std::string> {
        if (ref.pluginId.rfind("test.synth.", 0) == 0)
            return plugintest::behaviourFixture();
        return plugintest::effectFixture();
    };
    with.state = [](const std::string& id) {
        return base::Result<std::vector<std::byte>>::failure("The plug-in state is missing", id);
    };
    return with;
}

// A burst of `frames` at 0.5 (mono).
struct Burst
{
    explicit Burst(std::int64_t frames)
    {
        buffer = dsp::allocateSampleBuffer(frames, 1, 44100.0);
        float* c = dsp::writableChannel(buffer, 0);
        for (std::int64_t i = 0; i < frames; ++i)
            c[i] = 0.5f;
    }
    ~Burst() { dsp::freeSampleBuffer(buffer); }
    Burst(const Burst&) = delete;
    Burst& operator= (const Burst&) = delete;
    dsp::SampleBuffer* buffer = nullptr;
};

// The strict effect fixture's probe (FixtureProbe.h), the library held open by the test: counts since construction.
class Strict
{
public:
    using Count = std::atomic<int> ClapFixtureProbe::*;
    Strict()
    {
        auto lib = base::os::DynLib::open(plugintest::effectFixture());
        REQUIRE(lib);
        lib_ = std::move(lib.value());
        const auto fn = lib_.function<ClapFixtureProbeFn>("clap_fixture_probe");
        REQUIRE(fn != nullptr);
        probe_ = fn();
        for (Count c : kCounts)
            was_.emplace_back(c, (probe_->*c).load());
    }
    const ClapFixtureProbe* operator->() const noexcept { return probe_; }
    int delta(Count c) const
    {
        for (const auto& [k, v] : was_)
            if (k == c)
                return (probe_->*c).load() - v;
        return 0;
    }

private:
    static constexpr Count kCounts[] = {&ClapFixtureProbe::inits,
                                        &ClapFixtureProbe::deinits,
                                        &ClapFixtureProbe::instances,
                                        &ClapFixtureProbe::processing,
                                        &ClapFixtureProbe::starts,
                                        &ClapFixtureProbe::stops,
                                        &ClapFixtureProbe::outOfTurn,
                                        &ClapFixtureProbe::wrongThread,
                                        &ClapFixtureProbe::heldKeys,
                                        &ClapFixtureProbe::refusedInits,
                                        &ClapFixtureProbe::strayDeinits,
                                        &ClapFixtureProbe::deinitsWithLiveInstances,
                                        &ClapFixtureProbe::activeFlushesOffAudio,
                                        &ClapFixtureProbe::processCalls};
    base::os::DynLib lib_;
    ClapFixtureProbe* probe_ = nullptr;
    std::vector<std::pair<Count, int>> was_;
};
} // namespace

TEST_CASE("Render with plug-ins: the MIX and a stem equal the live engine's output of the same blocks")
{
    Rig rig;
    auto full = song("test.synth.clap", "test.stereo", "test.stereo");
    auto live = std::make_unique<model::Project>(*full);
    rd::Job job;
    SECTION("MIX") {}
    SECTION("the track's stem")
    {
        // The stem's engine has no MASTER (domain/Render.cpp): the live one plays it the same way.
        job.source = rd::Source::Track;
        job.track = kSynth;
        fxOf(*live, 3, 0, 0).type = model::EffectType::Off;
    }
    rig.open(std::move(live));
    REQUIRE(rig.host->tracks().live(0, kSynth));
    REQUIRE(rig.host->fx().live(0, kFx1));
    // A live edit of each plug-in, not saved: the render hears it too.
    REQUIRE(rig.host->tracks().node(0, kSynth)->instance().setValue(kSynthGain, 0.5));
    REQUIRE(rig.host->fx().node(0, kFx1)->instance().setValue(kGain, 60.0));
    if (rig.host->fx().live(0, kMaster))
        REQUIRE(rig.host->fx().node(0, kMaster)->instance().setValue(kGain, 50.0));
    for (int k = 0; k < 4; ++k)
        rig.block(); // stopped: the edits reach the plug-ins

    auto copy = std::make_unique<model::Project>(*full); // the whole project, MASTER too: a stem's job drops it
    const auto offline = render(*copy, job, rig.host->forRender(*copy));
    REQUIRE(offline.left.size() == 88200);
    CHECK(offline.missing.empty());
    REQUIRE(peak(offline.left) > 0.01f);

    const auto heard = rig.take(offline.left.size());
    std::size_t first = 0;
    while (first < heard.left.size() && heard.left[first] == offline.left[first] &&
           heard.right[first] == offline.right[first])
        ++first;
    INFO("first difference at frame " << first);
    CHECK(heard.left == offline.left);
    CHECK(heard.right == offline.right);
}

TEST_CASE("Render with plug-ins: the plug-ins as they are live now, not as last saved; the autosave keeps its work")
{
    Rig rig;
    rig.open(song("test.synth.clap", "", "test.stereo"));
    REQUIRE(rig.host->fx().live(0, kMaster));
    rd::Job job;
    // Inside the first note (past the block in which MASTER wakes and fades from its dry path into the plug-in).
    const auto level = [](const rd::Rendered& r) { return r.left.at(1000); };
    auto before = std::make_unique<model::Project>(rig.bus.project());
    const float saved = level(render(*before, job, rig.host->forRender(*before))); // the defaults: gain 25 %
    REQUIRE(saved > 0.01f);

    // Edited live, not saved: the project still names the default state.
    REQUIRE(rig.host->fx().node(0, kMaster)->instance().setValue(kGain, 60.0));
    REQUIRE(rig.host->tracks().node(0, kSynth)->instance().setValue(kSynthGain, 0.5));
    for (int k = 0; k < 4; ++k)
        rig.block();
    REQUIRE(rig.bus.project().masterFx.plugin.state.empty());
    auto copy = std::make_unique<model::Project>(rig.bus.project());
    const auto plugins = rig.host->forRender(*copy);
    const auto& master = copy->masterFx.plugin.state;
    CHECK(master.rfind("sha256:", 0) == 0);
    CHECK(copy->scenes[0].tracks[kSynth].plugin.state.rfind("sha256:", 0) == 0);
    CHECK(rig.bus.project().masterFx.plugin.state.empty()); // the copy only
    CHECK_FALSE(fs::exists(rig.bundle / "plugins"));                  // nothing written
    CHECK(plugin::clap::StateStore((rig.dir / "session").string()).ids().empty());
    const float now = level(render(*copy, job, plugins));
    CHECK(now == Catch::Approx(saved * 0.5f * 60.0f / 25.0f).epsilon(1e-4));

    // The autosave still writes what the render heard, under the same id.
    CHECK(rig.host->save() == 2);
    CHECK(rig.bus.project().masterFx.plugin.state == master);
    CHECK(rig.bus.project().scenes[0].tracks[kSynth].plugin.state == copy->scenes[0].tracks[kSynth].plugin.state);
}

TEST_CASE("Render with plug-ins: a slot's state held in memory (no bundle yet) and a preset with no state, as live")
{
    Rig rig;
    rd::Job job;
    const auto level = [](const rd::Rendered& r) { return r.left.at(1000); };
    SECTION("a state held in memory, which the project names again before a UI frame mounted it")
    {
        rig.bundle.clear(); // a project never saved: the states the host keeps are in memory
        rig.open(song("test.synth.clap", "test.stereo", ""));
        REQUIRE(rig.host->fx().live(0, kFx1));
        auto before = std::make_unique<model::Project>(rig.bus.project());
        const float plain = level(render(*before, job, rig.host->forRender(*before))); // gain 25 %
        REQUIRE(rig.host->fx().node(0, kFx1)->instance().setValue(kGain, 60.0));
        for (int k = 0; k < 4; ++k)
            rig.block();
        REQUIRE(domain::selectFxType(rig.bus, 0, 0, kSynth, model::EffectType::Chorus)); // its state of now: held
        rig.frame();
        REQUIRE_FALSE(rig.bus.project().scenes[0].tracks[kSynth].insertFx[0].plugin.state.empty());
        REQUIRE(rig.bus.undo()); // PLUGIN again, rendered before the next UI frame mounts it
        auto copy = std::make_unique<model::Project>(rig.bus.project());
        const auto plugins = rig.host->forRender(*copy);
        CHECK(level(render(*copy, job, plugins)) == Catch::Approx(plain * 60.0f / 25.0f).epsilon(1e-4));
    }
    SECTION("a preset and no state (a plug-in that cannot save one): the preset, as the live host loads it")
    {
        plugin::clap::DsoRegistry libraries;
        const float plain = level(render(*song("test.synth.clap", "", ""), job, fixturePlugins(libraries)));
        fs::create_directories(rig.dir);
        std::ofstream(rig.dir / "half.tsyp") << "name=Half\ngain=0.5\n";
        auto p = song("test.synth.clap", "", "");
        p->scenes[0].tracks[kSynth].plugin.preset =
            plugin::clap::presetRef(CLAP_PRESET_DISCOVERY_LOCATION_FILE, (rig.dir / "half.tsyp").string(), "");
        CHECK(level(render(*p, job, fixturePlugins(libraries))) == Catch::Approx(plain * 0.5f).epsilon(1e-4));
    }
}

TEST_CASE("Render with plug-ins: a knob turn still queued for the audio thread is in the render")
{
    Rig rig;
    rig.open(song("test.synth.clap", "", "test.stereo"));
    REQUIRE(rig.host->fx().live(0, kMaster));
    rd::Job job;
    const auto level = [](const rd::Rendered& r) { return r.left.at(1000); };
    auto before = std::make_unique<model::Project>(rig.bus.project());
    const float saved = level(render(*before, job, rig.host->forRender(*before))); // gain 25 %
    REQUIRE(saved > 0.01f);
    // Turned, and RENDER AUDIO started before the audio thread ran a block: the turn is still queued.
    REQUIRE(rig.host->fx().node(0, kMaster)->instance().setValue(kGain, 60.0));
    auto copy = std::make_unique<model::Project>(rig.bus.project());
    const float now = level(render(*copy, job, rig.host->forRender(*copy)));
    CHECK(now == Catch::Approx(saved * 60.0f / 25.0f).epsilon(1e-4));
}

TEST_CASE("Render with plug-ins: its own instances run in offline mode, their main-thread work between blocks")
{
    plugin::clap::DsoRegistry libraries;
    // The fixture's report (one per library): through an instance of it that the render does not use.
    auto probe = plugin::clap::Instance::create(libraries, plugintest::behaviourFixture(), "test.synth.clap",
                                                plugin::clap::Role::Instrument);
    REQUIRE(probe);
    auto& fx = plugintest::introspect(*probe.value());
    fx.reset();
    rd::Job job;
    const auto r = render(*song("test.synth.clap", "", ""), job, fixturePlugins(libraries));
    CHECK(r.missing.empty());
    CHECK(peak(r.left) > 0.1f);
    CHECK(fx.renderMode == CLAP_RENDER_OFFLINE);
    CHECK(fx.renderSetsOffMain == 0);
    CHECK(fx.mainThreadCallbacks == 1); // activate asked for one: answered between blocks
    // Its 10 ms timer on the render's clock: about every 10 ms of the bar (and the 16 blocks before it), however fast
    // the render ran.
    CHECK(fx.timerTicks >= 195);
    CHECK(fx.timerTicks <= 205);
    CHECK(fx.starts >= 1);
    CHECK(fx.stops == fx.starts); // released with the render
    CHECK(fx.wrongThread == 0);
}

TEST_CASE("Render with plug-ins: a plug-in in offline mode may allocate in its audio calls; a live one may not")
{
    plugin::clap::DsoRegistry libraries;
    auto probe = plugin::clap::Instance::create(libraries, plugintest::behaviourFixture(), "test.synth.clap",
                                                plugin::clap::Role::Instrument);
    REQUIRE(probe);
    auto& fx = plugintest::introspect(*probe.value());
    fx.reset();
    struct Restore
    {
        FixtureIntrospect& fx;
        ~Restore()
        {
            fx.allocateInProcess = false;
            base::rt::setAbortOnViolation(true);
        }
    } restore{fx};
    base::rt::setAbortOnViolation(false); // the live instance's allocation below is counted, not fatal
    fx.allocateInProcess = true;
    const auto before = base::rt::violationCount();
    rd::Job job;
    const auto r = render(*song("test.synth.clap", "", ""), job, fixturePlugins(libraries));
    CHECK(r.missing.empty());
    CHECK(peak(r.left) > 0.1f);
    CHECK(fx.offlineAllocations > 100); // every block of the render
    CHECK(base::rt::violationCount() == before);
#if APP_RT_CHECKS
    // The check still holds for a plug-in that is not in offline mode, on a real-time thread.
    plugintest::Hosted live(plugintest::behaviourFixture(), "test.synth.clap");
    plugintest::Block b;
    live.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    CHECK(fx.liveAllocations == 1);
    CHECK(base::rt::violationCount() > before);
#endif
}

TEST_CASE("Render with plug-ins: cancelled midway, every instance is released at once and in turn")
{
    Strict fx;
    {
        INFO("an earlier test left an instance of the strict fixture alive");
        REQUIRE(fx->instances == 0);
    }
    {
        plugin::clap::DsoRegistry libraries;
        auto p = song("test.instrument", "test.stereo", "test.mono");
        rd::Job job;
        job.repeats = 8;
        rd::OfflineRender r(*p, job, {}, fixturePlugins(libraries));
        CHECK(r.done() == false);
        CHECK(fx.delta(&ClapFixtureProbe::instances) == 3);
        for (int k = 0; k < 40; ++k)
            REQUIRE(r.step(64));
        CHECK(fx.delta(&ClapFixtureProbe::starts) >= 2); // the instrument, its insert: playing
        CHECK(fx.delta(&ClapFixtureProbe::processing) >= 1);
        r.cancel();
        CHECK_FALSE(r.step(64));
        CHECK(r.done());
        // Released with the job, not when the render object goes.
        CHECK(fx.delta(&ClapFixtureProbe::instances) == 0);
        CHECK(fx.delta(&ClapFixtureProbe::processing) == 0);
        CHECK(fx.delta(&ClapFixtureProbe::stops) == fx.delta(&ClapFixtureProbe::starts));
        CHECK(fx.delta(&ClapFixtureProbe::heldKeys) == 0);
        CHECK(r.take().cancelled);
    }
    CHECK(fx.delta(&ClapFixtureProbe::inits) == 1);
    CHECK(fx.delta(&ClapFixtureProbe::deinits) == 1);
    CHECK(fx.delta(&ClapFixtureProbe::processCalls) > 0);
    CHECK(fx.delta(&ClapFixtureProbe::outOfTurn) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::wrongThread) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::refusedInits) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::strayDeinits) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::deinitsWithLiveInstances) == 0);
    CHECK(fx.delta(&ClapFixtureProbe::activeFlushesOffAudio) == 0);
}

TEST_CASE("Render with plug-ins: one that cannot be loaded renders as missing, as live, and the render says which")
{
    Rig rig;
    // Not installed (an instrument, MASTER), refused (an instrument in an FX slot); track 1 plays a burst.
    auto p = song("no.such.plugin", "test.instrument", "no.such.master");
    p->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
    rig.open(std::move(p));
    CHECK_FALSE(rig.host->tracks().mounted(0, kSynth)); // live: none of them either
    CHECK_FALSE(rig.host->fx().mounted(0, kFx1));
    CHECK_FALSE(rig.host->fx().mounted(0, kMaster));
    Burst b(2000);
    const rd::SampleLookup samples = [&](int s, int t) { return s == 0 && t == 0 ? b.buffer : nullptr; };
    rd::Job job;
    auto copy = std::make_unique<model::Project>(rig.bus.project());
    const auto r = render(*copy, job, rig.host->forRender(*copy), samples);
    REQUIRE(r.missing.size() == 3);
    CHECK(std::find(r.missing.begin(), r.missing.end(),
                    "scene 1 track 3 no.such.plugin: The plug-in is not installed") != r.missing.end());
    CHECK(std::find(r.missing.begin(), r.missing.end(), "scene 1 track 3 FX1 test.instrument: Not an audio effect") !=
          r.missing.end());
    CHECK(std::find(r.missing.begin(), r.missing.end(),
                    "scene 1 MASTER FX no.such.master: The plug-in is not installed") != r.missing.end());
    // A missing MASTER passes its input: the burst as without the plug-in host at all.
    REQUIRE(peak(r.left) > 0.05f);
    const auto bare = render(*copy, job, {}, samples);
    CHECK(bare.missing.size() == 3);
    CHECK(bare.left == r.left);
}

TEST_CASE("Render with plug-ins: RENDER AUDIO through the router hosts the PLUGIN track's instrument")
{
    Rig rig;
    rig.open(song("test.synth.clap", "", ""));
    app::SampleHost samples(base::threads::ThreadMap {}, rig.dir / "lib", [] { return fs::path {}; });
    app::AppContext context;
    context.bus = &rig.bus;
    context.samples = &samples;
    context.plugins = rig.host.get();
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& host = *static_cast<const gui::screens::RenderView*>(router.view("render"))->host;
    gui::screens::RenderRequest req;
    req.mix = true;
    REQUIRE(host.start(req));
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
        router.frame(frame);
    REQUIRE_FALSE(host.status().failed);
    CHECK(host.status().written == 1);
    CHECK(host.status().peakDb > -30.0); // the synth (a silent file: −120)
}
#endif
