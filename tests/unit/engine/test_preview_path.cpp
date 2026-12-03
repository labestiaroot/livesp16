// The BROWSE preview path (LIB-011): EngineBridge::installPreview hands a retained buffer to the engine's preview
// voice, which plays it once into aux (added after the master fader, so it reaches MAIN); null fades it out; the
// gain control scales it; every reference is given back.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <vector>

using engine::Engine;

namespace
{
// Peak of MAIN L over `blocks` blocks.
float run(Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    float peak = 0;
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        for (float v : bufs[0])
            peak = std::max(peak, std::abs(v));
    }
    return peak;
}
} // namespace

TEST_CASE("engine: a preview buffer plays through the bridge into MAIN, stops on null, gives its reference back",
          "[engine][preview]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* buf = dsp::allocateSampleBuffer(44100, 1, 44100.0);
    REQUIRE(buf != nullptr);
    float* ch = dsp::writableChannel(buf, 0);
    for (int i = 0; i < 44100; ++i)
        ch[i] = 0.25f * static_cast<float>(std::sin(i * 0.05));
    CHECK(run(*e, 4) < 1e-6f);
    REQUIRE(bridge->installPreview(buf));
    const float loud = run(*e, 8);
    CHECK(loud > 0.05f);
    REQUIRE(bridge->control(engine::bridge::ControlId::PreviewGain, 0.25f));
    run(*e, 2);
    CHECK(run(*e, 8) < loud * 0.5f);
    REQUIRE(bridge->installPreview(nullptr));
    run(*e, 4); // the 2 ms fade
    CHECK(run(*e, 4) < 1e-6f);
    bridge->collect();
    CHECK(buf->refs.load() == 0);
    bridge.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("engine: the live sampling controls reach the LiveSampler through the bridge", "[engine][live]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    using engine::bridge::ControlId;
    REQUIRE(bridge->control(ControlId::LiveMode, 0, true));
    REQUIRE(bridge->control(ControlId::LiveArm, 0, false, 0, 2));
    run(*e, 1);
    CHECK(e->sampling().live().mode());
    CHECK(e->sampling().live().state() == base::capture::LiveState::Armed);
    REQUIRE(bridge->control(ControlId::LiveDisarm, 0));
    run(*e, 1);
    CHECK(e->sampling().live().state() == base::capture::LiveState::Idle);
    REQUIRE(bridge->control(ControlId::LiveRetro, 0, true));
    run(*e, 1);
    CHECK(e->sampling().live().retro());
    REQUIRE(bridge->control(ControlId::LiveRetro, 0, false));
    run(*e, 1);
    CHECK_FALSE(e->sampling().live().retro());
    REQUIRE(bridge->control(ControlId::LiveMode, 0, false));
    run(*e, 1);
    CHECK_FALSE(e->sampling().live().mode());
}
