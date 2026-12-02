// A plug-in's state taken while host edits still wait in the queue to the audio thread (plugin/clap/Instance.h
// "State"): such a save keeps the dirty flag (the next autosave writes the edits); an explicit save
// (saveSettledState) waits for the audio thread to take them, or, when nothing renders, saves through a temporary
// inactive instance that gets them by a main-thread flush. A plug-in without clap.state saves from the value cache,
// which holds them already, and the values the plug-in reported itself since the last UI frame. Through PluginTracks:
// an autosave right after a knob turn writes the turn on its next round; a settled save (a user SAVE) writes it at
// once.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Enums.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginTracks.h"

#include "base/os/DynLib.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include "fixtures/clap/FixtureProbe.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>
#include <vector>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugintest::Hosted;

namespace
{
constexpr const char* kSynthId = "test.synth.clap";
constexpr clap_id kGain = 1;

// Gain in the behaviour fixture's clap.state ("TSY1" + a double); -1 when it is not one.
double gainIn(const std::vector<std::byte>& state)
{
    double g = 0.0;
    if (state.size() != 4 + sizeof g || std::memcmp(state.data(), "TSY1", 4) != 0)
        return -1.0;
    std::memcpy(&g, state.data() + 4, sizeof g);
    return g;
}
} // namespace

TEST_CASE("queued state: a save before the audio thread took a knob turn keeps the dirty flag; a settled one has it",
          "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    h.block();
    h.inst->clearDirty();
    REQUIRE(h.inst->setValue(kGain, 0.5)); // queued: no block has run since
    CHECK(h.inst->editsUndelivered());
    CHECK(h.inst->value(kGain) == 0.5); // the cache has it, the plug-in not yet

    auto stale = h.inst->saveState();
    REQUIRE(stale);
    CHECK(gainIn(stale.value()) == 1.0); // the plug-in's own state: without the turn
    CHECK(h.inst->stateDirty());         // so the next save writes it again

    // Nothing renders: no wait (0), the state through a temporary copy with the queued value applied.
    auto settled = h.inst->saveSettledState(0);
    REQUIRE(settled);
    CHECK(gainIn(settled.value()) == 0.5);
    CHECK(h.inst->stateDirty()); // the live plug-in itself has not taken it yet
    CHECK(h.inst->editsUndelivered());

    // The block takes it: now the plug-in's own state has it and a save clears the flag.
    h.block();
    CHECK_FALSE(h.inst->editsUndelivered());
    auto now = h.inst->saveState();
    REQUIRE(now);
    CHECK(gainIn(now.value()) == 0.5);
    CHECK_FALSE(h.inst->stateDirty());
    CHECK(plugintest::introspect(*h.inst).wrongThread == 0);
    CHECK(h.inst->hostThreadViolations() == 0);
}

TEST_CASE("queued state: a settled save waits for a rendering audio thread to take the turn", "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    h.block();
    h.inst->clearDirty();
    std::atomic<bool> stop {false};
    std::thread renderer([&] {
        while (! stop.load())
        {
            h.block();
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
    });
    REQUIRE(h.inst->setValue(kGain, 1.25));
    auto settled = h.inst->saveSettledState(2000);
    stop = true;
    renderer.join();
    REQUIRE(settled);
    CHECK(gainIn(settled.value()) == 1.25);
    CHECK_FALSE(h.inst->stateDirty()); // the live plug-in's own state, delivered: no copy was needed
    CHECK(h.inst->hostThreadViolations() == 0);
}

TEST_CASE("queued state: a plug-in without clap.state saves the queued turn from the cache", "[plugin][state][queued]")
{
    Hosted h(plugintest::effectFixture(), "test.instrument");
    h.block();
    h.inst->clearDirty();
    REQUIRE(h.inst->setValue(42, 80.0));
    auto st = h.inst->saveState();
    REQUIRE(st);
    CHECK(std::string(reinterpret_cast<const char*>(st.value().data()), st.value().size()) == "params-v1:[[42, 80.0]]");
    CHECK_FALSE(h.inst->stateDirty());
}

TEST_CASE("queued state: a save right after the plug-in changed a value itself has the new value",
          "[plugin][state][queued]")
{
    Hosted h(plugintest::effectFixture(), "test.instrument"); // no clap.state: params-v1 from the value cache
    auto lib = base::os::DynLib::open(plugintest::effectFixture());
    REQUIRE(lib);
    const auto probeFn = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe");
    REQUIRE(probeFn != nullptr);
    ClapFixtureProbe* probe = probeFn();
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b); // processing
    h.inst->idle(0);
    h.inst->clearDirty();
    probe->outputGain = 66; // its own interface moves it: an output event of the next block
    h.block();
    auto st = h.inst->saveState(); // in the same UI frame: no idle() took the event into the cache yet
    REQUIRE(st);
    CHECK(std::string(reinterpret_cast<const char*>(st.value().data()), st.value().size()) == "params-v1:[[42, 66.0]]");
    CHECK(h.inst->value(42) == 66.0);
    h.inst->idle(1);
    CHECK_FALSE(h.inst->stateDirty()); // saved with it: nothing left for the autosave
}

namespace
{
struct Rig
{
    plugintest::AudioThread audio;
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);
    Rig()
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    }
    void block()
    {
        std::array<float*, engine::Engine::kOutputs> out {};
        out[0] = l.data();
        out[1] = r.data();
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        audio.run([&] { e->process(io); });
    }
};
} // namespace

TEST_CASE("queued state: an autosave right after a knob turn writes it on its next round; a settled save at once",
          "[plugin][state][queued][tracks]")
{
    namespace fs = std::filesystem;
    const fs::path dir =
        fs::path(base::os::tempDirectory()) / ("queued-state-" + std::to_string(base::os::processId()));
    fs::remove_all(dir);
    const plugin::clap::StateStore store((dir / "states").string());
    DsoRegistry reg;
    Rig rig;
    {
        plugin::host::PluginTracks tracks(reg, *rig.bridge, 44100.0);
        tracks.setScenes(0, -1);
        REQUIRE(tracks.mount(0, 0, plugintest::behaviourFixture(), kSynthId));
        REQUIRE(tracks.live(0, 0));
        for (int k = 0; k < 4; ++k)
            rig.block();
        tracks.idle(0);
        auto& inst = tracks.node(0, 0)->instance();
        const auto stored = [&] { return gainIn(store.get(tracks.ref(0, 0)->stateFile).value()); };

        // Autosave in the same frame as the turn: the plug-in's state without it, but still dirty.
        REQUIRE(inst.setValue(kGain, 0.25));
        auto n = tracks.saveDirty(store);
        REQUIRE(n);
        CHECK(n.value() == 1);
        CHECK(stored() == 1.0);
        CHECK(inst.stateDirty());
        // The audio thread takes the turn; the next autosave writes it.
        rig.block();
        n = tracks.saveDirty(store);
        REQUIRE(n);
        CHECK(n.value() == 1);
        CHECK(stored() == 0.25);
        CHECK_FALSE(inst.stateDirty());

        // A user SAVE right after a turn (settle): written with it at once.
        REQUIRE(inst.setValue(kGain, 1.5));
        n = tracks.saveDirty(store, true);
        REQUIRE(n);
        CHECK(n.value() == 1);
        CHECK(stored() == 1.5);
        // The slot's state for a caller (PluginTracks::state) has a queued turn too.
        REQUIRE(inst.setValue(kGain, 0.75));
        auto st = tracks.state(0, 0);
        REQUIRE(st);
        CHECK(gainIn(st.value()) == 0.75);
        rig.block();
    }
    rig.block();
    rig.bridge->collect();
    fs::remove_all(dir);
}
