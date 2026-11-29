// A CLAP plug-in as a PLUGIN track in the engine (plugin/adapters/PluginInstrument): installed through the bridge,
// played by live notes routed to the track, heard on MAIN, retired when replaced and destroyed with the last
// reference on the message thread (PR #16's "renders audio on triggers and retires cleanly", re-hosted on v2's
// InstrumentSource).
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "plugin/adapters/PluginInstrument.h"
#include "plugin/clap/DsoRegistry.h"

#include <catch_amalgamated.hpp>

#include <vector>

using plugin::adapters::PluginInstrument;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;

namespace
{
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
    void note(int track, int velocity)
    {
        engine::notes::LiveNote n;
        n.track = static_cast<std::uint8_t>(track);
        n.velocity = static_cast<std::uint8_t>(velocity);
        n.key = 64;
        REQUIRE(bridge->postNote(n));
    }
};
} // namespace

TEST_CASE("plugin track: a CLAP instrument plays on a PLUGIN track and retires cleanly", "[plugin][engine]")
{
    DsoRegistry reg;
    EngineRig rig;
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& fx = plugintest::introspect(node->instance());
    fx.reset();
    fx.statusMode = 1; // CONTINUE_IF_NOT_QUIET

    rig.e->router().setTrackParam(0, 2, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    REQUIRE(node->installInto(*rig.bridge, 0, 2));
    CHECK(node->refs() == 2);
    rig.note(2, 127);
    rig.block();
    CHECK(fx.noteOns == 1);
    CHECK(fx.lastKey == 64);
    CHECK(rig.block() > 0.1f);
    CHECK((rig.e->buffers().activeTracks & (1u << 2)) != 0);

    rig.note(2, 0); // release: the router pairs the off with the note's id
    rig.block();
    CHECK(fx.noteOffs == 1);
    for (int k = 0; k < 6; ++k)
        rig.block();
    CHECK_FALSE(node->instance().processingNow()); // asleep after the release
    CHECK(rig.block() == 0.0f);

    // Unmount: detach first (the audio thread stops processing), then install nothing; the engine's reference is
    // retired and released by collect() on this thread.
    rig.note(2, 127);
    rig.block();
    REQUIRE(node->instance().processingNow());
    while (! node->instance().detach())
        rig.block();
    REQUIRE(rig.bridge->installRaw(engine::bridge::InstallKind::Instrument, 0, 2, nullptr, nullptr));
    rig.block();
    rig.block();
    rig.block();
    rig.bridge->collect();
    CHECK(node->refs() == 1);
    CHECK(fx.wrongThread == 0);
    CHECK(node->instance().hostThreadViolations() == 0);
    node->release(); // destroyed here, on the message thread
    CHECK(rig.block() == 0.0f);
}

TEST_CASE("plugin track: the bridge's destructor releases an installed instrument", "[plugin][engine]")
{
    DsoRegistry reg;
    auto rig = std::make_unique<EngineRig>();
    auto made = Instance::create(reg, plugintest::effectFixture(), "test.instrument", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    REQUIRE(node->installInto(*rig->bridge, 3, 0));
    rig->block();
    CHECK(rig->e->instrument(3, 0) == node);
    CHECK(node->refs() == 2);
    rig->bridge.reset();
    CHECK(node->refs() == 1);
    node->release();
}
