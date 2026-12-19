// PR-C0a: EngineBridge::selectStretchBackend applies audio.stretchBackend to StretcherBank.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"

#include <catch_amalgamated.hpp>

#include <string>

using engine::Engine;

TEST_CASE("PR-C0a: EngineBridge::selectStretchBackend applies wsola/pvoc/none", "[engine][pr-c0a][stretch]")
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig cfg;
    e->prepare(cfg);
    engine::bridge::EngineBridge bridge(*e);

    const auto installs0 = e->stretchBank().installs();
    auto install = [&]() {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    };

    CHECK(bridge.selectStretchBackend("pvoc"));
    install();
    CHECK(e->stretchBank().installedName() == "pvoc");
    CHECK(e->stretchBank().selected() == std::string("pvoc"));
    CHECK(e->stretchBank().lane(0) != nullptr); // PVOC stretches MASTER TEMPO
    CHECK(e->stretchBank().installs() != installs0);

    CHECK(bridge.selectStretchBackend("none"));
    install();
    CHECK(e->stretchBank().installedName() == "none");
    CHECK(e->stretchBank().lane(0) == nullptr); // "none": MASTER TEMPO plays as RESAMPLE, no lane is used
    CHECK(e->stretchBank().selected() == std::string("none"));

    CHECK(bridge.selectStretchBackend("wsola"));
    install();
    CHECK(e->stretchBank().installedName() == "wsola");
    CHECK(e->stretchBank().lane(0) != nullptr);
    // The retired sets are freed after the swap grace, not leaked (message-thread collect).
    e->stretchBank().collect();
    bridge.collect();

    // Idempotent same-backend select.
    CHECK(bridge.selectStretchBackend("wsola"));
    CHECK(e->stretchBank().selected() == std::string("wsola"));

    // Unknown backend rejected, no change.
    CHECK_FALSE(bridge.selectStretchBackend("no-such-backend"));
    CHECK(e->stretchBank().selected() == std::string("wsola"));
    install();
    CHECK(e->stretchBank().installedName() == "wsola");
}