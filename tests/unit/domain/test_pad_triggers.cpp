// domain::PadTriggers, the pads' fast path (plan §7.3): a hit from the panel's reader thread goes through the pad
// curve straight to the engine's note queue; a release ends the note; the settings arrive atomically.
// Covers PAD-001/002.
#include "domain/PadTriggers.h"

#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <thread>
#include <vector>

namespace
{
std::vector<engine::notes::NoteEvent> block(engine::Engine& e)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    engine::AudioIO io;
    io.out = out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;
    {
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
    const auto& ev = e.router().blockEvents();
    return {ev.begin(), ev.end()};
}
} // namespace

TEST_CASE("the fast path plays a pad through the pad curve and releases it")
{
    auto eng = std::make_unique<engine::Engine>();
    eng->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*eng);
    domain::PadTriggers triggers(bridge);

    domain::PadFeel feel;
    feel.curve = domain::VelocityCurve::Fixed;
    feel.fixed = 64;
    triggers.setFeel(feel);
    CHECK(triggers.feel().curve == domain::VelocityCurve::Fixed);
    CHECK(triggers.feel().fixed == 64);
    CHECK(triggers.feel().velocityOn);

    std::thread reader([&] { triggers.padHit(base::PadIndex::fromNumber(3), 120, 0); }); // another thread, as the panel's
    reader.join();
    auto ev = block(*eng);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == engine::notes::NoteKind::On);
    CHECK(ev[0].track == 2);
    CHECK(ev[0].velocity == 64);
    CHECK(triggers.hits() == 1);

    triggers.padRelease(base::PadIndex::fromNumber(3), 0);
    triggers.padHit(base::PadIndex {}, 100, 0); // not a pad: ignored
    block(*eng);
    CHECK(triggers.dropped() == 0);

    feel.velocityOn = false; // VELOCITY OFF: every hit full
    feel.curve = domain::VelocityCurve::Linear;
    triggers.setFeel(feel);
    triggers.padHit(base::PadIndex::fromNumber(1), 10, 0);
    ev = block(*eng);
    REQUIRE_FALSE(ev.empty());
    CHECK(ev[0].velocity == 127);
}
