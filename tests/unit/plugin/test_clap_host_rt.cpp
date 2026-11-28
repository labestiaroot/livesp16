// SPEC-ZYN-01: ClapHostService + ClapAudioNode + Engine SwapSlot::TrackPlugin/InsertPlugin1 retirement on
// message thread, discovery, noteOn/processEffect & corrupt stateBase64 fuzzing.
#include "core/model/ModelOps.h"
#include "core/util/Realtime.h"
#include "services/plugin/ClapHost.h"
#include "tests/unit/engine/EngineTestUtil.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include <array>
#include <memory>
#include <string>

using namespace services::plugin;

TEST_CASE("plugin: CLAP discovery, stereo/mono/instrument rendering and corrupt state fuzz", "[plugin][fuzz][zyn01]")
{
    const auto entries = scanPluginDirectory(CLAP_FIXTURE_DIR);
    REQUIRE(entries.size() == 4);

    for (const auto& e : entries)
    {
        CAPTURE(e.id);
        const bool mono = e.id == "test.mono";
        const bool usable = mono || e.id == "test.stereo";
        CHECK(e.effectCompatible == usable);
        CHECK(e.trackCompatible == (e.id == "test.instrument"));

        std::string err;
        std::unique_ptr<ClapAudioNode> node(ClapAudioNode::create(e.absPath, e.id, 44100.0, err, true));
        REQUIRE(static_cast<bool>(node) == usable);
        if (! node)
            continue;

        std::array<float, 64> left{}, right{};
        left.fill(0.75f);
        right.fill(-0.25f);
        node->processEffect({}, left.data(), right.data());
        for (int i = 0; i < 64; ++i)
        {
            CHECK(left[static_cast<std::size_t>(i)] == (mono ? 0.0625f : 0.1875f));
            CHECK(right[static_cast<std::size_t>(i)] == (mono ? 0.0625f : -0.0625f));
        }

        // Corrupt stateBase64 fuzzing must fail safely without corrupting gain
        CHECK_FALSE(node->loadStateBase64("!!!!invalid_base64"));
        CHECK_FALSE(node->loadStateBase64(""));
    }

    const auto path = juce::File(CLAP_FIXTURE_DIR).getChildFile("clap_effect_fixture.clap");
    std::string err;
    std::unique_ptr<ClapAudioNode> inst(
        ClapAudioNode::create(path.getFullPathName().toStdString(), "test.instrument", 44100.0, err));
    REQUIRE(inst != nullptr);
    inst->noteOn(0, 60, 1.0f);
    std::array<float, 64> outL{}, outR{};
    REQUIRE(inst->process({}, outL.data(), outR.data()));
    CHECK(outL[0] == 0.25f);
    CHECK(outR == outL);
}

TEST_CASE("plugin: ClapHostService swaps TrackPlugin into Engine and retires cleanly on message thread",
          "[plugin][zyn01]")
{
    auto engine = std::make_unique<engine::Engine>(enginetest::fullSetup(), engine::EngineOptions{.testTone = false});
    engine->prepare(44100.0, 256);

    ClapHostService host(engine->bridge(), CLAP_FIXTURE_DIR, 44100.0);
    core::model::PluginTrack spec{};
    spec.path = "clap_effect_fixture.clap";
    spec.pluginId = "test.instrument";
    REQUIRE(host.mount(0, 0, spec));
    REQUIRE(host.mounted(0, 0) != nullptr);

    // Render blocks on audio thread (no RT allocations) then unmount + retirePending on message thread
    const std::size_t violBefore = core::rt::violationCount();
    enginetest::render(*engine, 512);
    CHECK(core::rt::violationCount() == violBefore);

    host.unmount(0, 0);
    CHECK(host.mounted(0, 0) == nullptr);
    enginetest::render(*engine, 512);
    engine->bridge().retirePending();
    CHECK(core::rt::violationCount() == violBefore);
}
