// SPEC-RED-08B: LoadMeter decimates clock reads in background when CPU view is hidden and restores per-block
// precision when CPU view becomes visible.
#include "engine/LoadMeter.h"

#include <catch2/catch_test_macros.hpp>

using engine::LoadMeter;

TEST_CASE("perf: LoadMeter decimates sampling when CPU USAGE is hidden and restores per-block when visible",
          "[perf][red08]")
{
    LoadMeter meter;
    meter.prepare(44100.0, 64);
    meter.setBackgroundDecimation(true, 16);
    meter.setCpuViewVisible(false);

    REQUIRE(meter.backgroundDecimation());
    REQUIRE(meter.stride() == 16);
    REQUIRE_FALSE(meter.cpuViewVisible());

    for (int i = 0; i < 160; ++i)
    {
        meter.begin();
        meter.end(64);
    }
    const auto bgSamples = meter.samples();
    const auto bgStats = meter.snapshot();
    CHECK(bgStats.blocks == 160);
    // Stride 16 across 160 blocks -> 10 sampled blocks (16x reduction)
    CHECK(bgSamples == 10);

    // Opening CPU USAGE restores 1:1 per-block sampling immediately
    meter.setCpuViewVisible(true);
    CHECK(meter.cpuViewVisible());
    for (int i = 0; i < 32; ++i)
    {
        meter.begin();
        meter.end(64);
    }
    CHECK(meter.samples() == bgSamples + 32);
    CHECK(meter.snapshot().blocks == 192);
}
