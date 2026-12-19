// PR-C3 CLAP hardening: OutputEvents overflow drop counter, PluginEffect::process frame clamping,
// Instance::queueParam NaN/Inf rejection, PluginTracks::generation() bump.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "plugin/adapters/PluginEffect.h"
#include "plugin/clap/Events.h"
#include "plugin/clap/Instance.h"
#include "plugin/host/PluginTracks.h"

#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;

namespace
{
std::unique_ptr<Instance> makeInst(DsoRegistry& reg, const std::string& path, const char* id, Role role)
{
    auto r = Instance::create(reg, path, id, role);
    REQUIRE(r);
    return std::move(r.value());
}
} // namespace

TEST_CASE("pr_c3.clap.events.outputEvents.overflow.drop.counter", "[plugin][pr_c3]")
{
    plugin::clap::OutputEvents out;
    auto push = [&out](clap_id id, double v) {
        clap_event_param_value_t e {};
        e.header.size = sizeof(e);
        e.header.type = CLAP_EVENT_PARAM_VALUE;
        e.header.time = 0;
        e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        e.param_id = id;
        e.value = v;
        return out.list()->try_push(out.list(), &e.header);
    };
    for (clap_id i = 0; i < plugin::clap::OutputEvents::kCapacity; ++i)
        REQUIRE(push(i, 1.0));
    CHECK_FALSE(push(999, 2.0));
    CHECK(out.dropped() == 1u);
    // note-end overflow also counts.
    {
        plugin::clap::OutputEvents out2;
        clap_event_note_t n {};
        n.header.size = sizeof(n);
        n.header.type = CLAP_EVENT_NOTE_END;
        n.header.time = 0;
        n.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        for (std::uint32_t i = 0; i < plugin::clap::OutputEvents::kCapacity; ++i)
            REQUIRE(out2.list()->try_push(out2.list(), &n.header));
        CHECK_FALSE(out2.list()->try_push(out2.list(), &n.header));
        CHECK(out2.dropped() == 1u);
    }
}

TEST_CASE("pr_c3.clap.pluginEffect.process.frame.clamping", "[plugin][pr_c3]")
{
    DsoRegistry reg;
    plugintest::AudioThread audio;
    auto inst = makeInst(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
    REQUIRE(inst->activate(44100.0));
    plugin::adapters::PluginEffect* node = new plugin::adapters::PluginEffect(std::move(inst));

    std::array<float, engine::kBlockFrames> l {};
    std::array<float, engine::kBlockFrames> r {};
    l.fill(0.25f);
    r.fill(0.25f);
    std::array<float, engine::kBlockFrames> l0 = l;
    std::array<float, engine::kBlockFrames> r0 = r;

    engine::BlockContext ctx0 {};
    ctx0.frames = 0;
    audio.run([&] { node->process(ctx0, l.data(), r.data()); });
    CHECK(l == l0);
    CHECK(r == r0);

    engine::BlockContext ctxNeg {};
    ctxNeg.frames = -8;
    audio.run([&] { node->process(ctxNeg, l.data(), r.data()); });
    CHECK(l == l0);
    CHECK(r == r0);

    node->release();
}

TEST_CASE("pr_c3.clap.instance.queueParam.nan.inf.rejection", "[plugin][pr_c3]")
{
    DsoRegistry reg;
    auto inst = makeInst(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
    REQUIRE(inst->activate(44100.0));
    REQUIRE_FALSE(inst->params().empty());
    const clap_id id = inst->params().front().id;

    CHECK_FALSE(inst->edit(id, std::numeric_limits<double>::quiet_NaN()));
    CHECK_FALSE(inst->edit(id, std::numeric_limits<double>::infinity()));
    CHECK_FALSE(inst->edit(id, -std::numeric_limits<double>::infinity()));
    // setValue also rejects non-finite.
    CHECK_FALSE(inst->setValue(id, std::numeric_limits<double>::quiet_NaN()));
}

TEST_CASE("pr_c3.clap.pluginTracks.generation.bump", "[plugin][pr_c3]")
{
    DsoRegistry reg;
    // Minimal engine rig.
    plugintest::AudioThread audio;
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    for (int s = 0; s < base::kScenes; ++s)
        e->router().setTrackParam(s, 2, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));

    plugin::host::PluginTracks tracks(reg, *bridge, 44100.0);
    const std::string synth = plugintest::behaviourFixture();

    CHECK(tracks.generation(0, 2) == 0u);
    REQUIRE(tracks.mount(0, 2, synth, "test.synth.clap"));
    tracks.setScenes(0, -1);
    for (int k = 0; k < 50 && !tracks.live(0, 2); ++k)
    {
        tracks.idle(k * 16u);
        // pump engine
        std::array<float*, engine::Engine::kOutputs> out {};
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        out[0] = l.data(); out[1] = r.data();
        engine::AudioIO io; io.out = out.data(); io.numOut = engine::Engine::kOutputs; io.frames = engine::kBlockFrames;
        audio.run([&] { e->process(io); });
    }
    REQUIRE(tracks.live(0, 2));
    const std::uint64_t g1 = tracks.generation(0, 2);
    CHECK(g1 >= 1u);

    std::uint32_t now = 0;
    tracks.unmount(0, 2);
    for (int k = 0; k < 50 && tracks.busy(); ++k)
    {
        tracks.idle(now += 16u);
        std::array<float*, engine::Engine::kOutputs> out {};
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        out[0] = l.data(); out[1] = r.data();
        engine::AudioIO io; io.out = out.data(); io.numOut = engine::Engine::kOutputs; io.frames = engine::kBlockFrames;
        audio.run([&] { e->process(io); });
    }
    CHECK(tracks.generation(0, 2) > g1);
}