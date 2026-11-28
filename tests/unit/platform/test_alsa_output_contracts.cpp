// SPEC-RED-03 & SPEC-RED-09: AlsaOutputConfig unlinked aux/capture contracts, port map fuzzing & clean stop().
#include "platform/common/audio/AlsaOutput.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace platform::common;

TEST_CASE("platform: AlsaOutputConfig unlinks aux by default, validates port map and fails cleanly on bad device",
          "[platform][fuzz][red03][red09]")
{
    AlsaOutputConfig cfg;
    CHECK_FALSE(cfg.linkAux);
    CHECK(cfg.inDevice.empty());
    CHECK(cfg.loopDevice.empty());
    CHECK(cfg.auxDevice.empty());

    auto map = mainOnly(12, 14);
    REQUIRE(parsePortMap("main:12/14,out34:8/10,out56:4/6,out78:0/2,phones:0/1,filtersend:0/1", map));
    CHECK(map[static_cast<std::size_t>(platform::AudioPort::Main)].left == 12);
    CHECK(map[static_cast<std::size_t>(platform::AudioPort::Main)].right == 14);
    CHECK(map[static_cast<std::size_t>(platform::AudioPort::Out34)].left == 8);
    CHECK(map[static_cast<std::size_t>(platform::AudioPort::Phones)].left == 0);
    CHECK(map[static_cast<std::size_t>(platform::AudioPort::FilterSend)].right == 1);

    // Malformed port map leaves base untouched
    const auto snapshot = map;
    for (const char* bad : {"main:bad", "unknown:0/1", "main:12", "phones:1/2/3"})
    {
        auto probe = snapshot;
        CHECK_FALSE(parsePortMap(bad, probe));
        for (std::size_t i = 0; i < probe.size(); ++i)
        {
            CHECK(probe[i].left == snapshot[i].left);
            CHECK(probe[i].right == snapshot[i].right);
        }
    }

    // Attempting start() with a non-existent ALSA PCM fails cleanly without dangling aux/capture handles
    struct NullProc final : engine::AudioProcessor
    {
        void prepare(double, int) override {}
        void process(const engine::AudioIO&) noexcept override {}
    } proc;
    AlsaOutputConfig badCfg;
    badCfg.device = "nonexistent_pcm_device_for_test";
    badCfg.inDevice = "nonexistent_in_device";
    badCfg.auxDevice = "nonexistent_aux_device";
    badCfg.linkAux = false;
    AlsaOutput out(badCfg);
    std::string info;
    CHECK_FALSE(out.start(platform::AudioConfig{}, proc, info));
    CHECK_FALSE(info.empty());
    CHECK_FALSE(out.auxOpen());
    CHECK_FALSE(out.captureOpen());
    out.stop(); // idempotent teardown
    CHECK(out.xruns() == 0);
    CHECK(out.captureDrops() == 0);
}
