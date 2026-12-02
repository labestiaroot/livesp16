// Amp-envelope time map, storage and sync lengths (ENV-001/002/003/011).
#include "model/EnvTime.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <string>

using namespace model::ampenv;

TEST_CASE("ampenv.time: the stock firmware's table, a unit = 125 ms", "[ampenv]")
{
    // FW 1.6 tables 0x008a8c48 (attack) / 0x008a8e48 (hold, release): the breakpoints and a step of each part.
    const std::pair<int, double> both[] = {{0, 0}, {1, 0.05}, {20, 1}, {21, 1.1}, {30, 2}, {31, 2.2}, {60, 8}, {61, 8.25}, {92, 16}};
    for (const auto s : {EnvStage::Attack, EnvStage::Hold, EnvStage::Release})
        for (const auto& [i, u] : both)
            CHECK(envUnits(s, static_cast<std::uint8_t>(i)) == Catch::Approx(u));
    const std::pair<int, double> attack[] = {{93, 16.5}, {98, 19}, {99, 20}, {111, 32}, {112, 34}, {127, 64}};
    for (const auto& [i, u] : attack)
        CHECK(envUnits(EnvStage::Attack, static_cast<std::uint8_t>(i)) == Catch::Approx(u));
    const std::pair<int, double> hold[] = {{93, 16.5}, {96, 18}, {97, 19}, {110, 32}, {111, 34}, {126, 64}, {127, 65}};
    for (const auto& [i, u] : hold)
        CHECK(envUnits(EnvStage::Release, static_cast<std::uint8_t>(i)) == Catch::Approx(u));
    CHECK(envSeconds(EnvStage::Hold, 18, false, 120) == Catch::Approx(0.1125)); // the stock's HOLD 18 (18 / 127)
    CHECK(envSeconds(EnvStage::Attack, 127, false, 60) == Catch::Approx(8.0));  // free: the tempo does not matter
    for (const auto s : {EnvStage::Attack, EnvStage::Hold, EnvStage::Release})
        for (int i = 1; i <= 127; ++i)
            CHECK(envSecondsExact(s, static_cast<std::uint8_t>(i), false, 120) >
                  envSecondsExact(s, static_cast<std::uint8_t>(i - 1), false, 120));
}

TEST_CASE("ampenv.time: HOLD and RELEASE have INFINITY at 128, ATTACK clamps to 127", "[ampenv]")
{
    CHECK(std::isinf(envSeconds(EnvStage::Hold, kInfinityIndex, false, 120)));
    CHECK(std::isinf(envSeconds(EnvStage::Release, kInfinityIndex, true, 120)));
    CHECK(envSeconds(EnvStage::Attack, kInfinityIndex, false, 120) == envSeconds(EnvStage::Attack, 127, false, 120));
    CHECK(clampIndex(EnvStage::Attack, 200.0f) == 127);
    CHECK(clampIndex(EnvStage::Hold, 200.0f) == 128);
    CHECK(clampIndex(EnvStage::Release, 127.6f) == 128);
    CHECK(clampIndex(EnvStage::Release, -3.0f) == 0);
    CHECK(clampIndex(EnvStage::Hold, std::nanf("")) == 0);
    CHECK(clampIndex(EnvStage::Attack, 63.5f) == 64);
}

TEST_CASE("ampenv.storage: the model's 0–1 values; INFINITY is exactly 1.0 (ENV-001/002)", "[ampenv]")
{
    // Hold and release: index / 128, finite values below 1.0.
    for (const auto s : {EnvStage::Hold, EnvStage::Release})
    {
        CHECK(storedFromIndex(s, 0) == 0.0);
        CHECK(storedFromIndex(s, 64) == 0.5);
        CHECK(storedFromIndex(s, 127) < 1.0);
        CHECK(storedFromIndex(s, kInfinityIndex) == 1.0);
        for (int i = 0; i <= 128; ++i)
            CHECK(indexFromStored(s, storedFromIndex(s, static_cast<std::uint8_t>(i))) == i);
        CHECK(indexFromStored(s, 1.5) == 128);
        CHECK(indexFromStored(s, 0.9999) == 127); // a finite stored value never reads back as INFINITY
        CHECK(indexFromStored(s, -0.1) == 0);
        CHECK(indexFromStored(s, std::nan("")) == 0);
    }
    // Attack: index / 127 (no INFINITY), as the catalogue's modelScale.
    CHECK(storedFromIndex(EnvStage::Attack, 127) == 1.0);
    CHECK(storedFromIndex(EnvStage::Attack, kInfinityIndex) == 1.0);
    for (int i = 0; i <= 127; ++i)
        CHECK(indexFromStored(EnvStage::Attack, storedFromIndex(EnvStage::Attack, static_cast<std::uint8_t>(i))) == i);
    CHECK(indexFromStored(EnvStage::Attack, 1.5) == 127);
}

TEST_CASE("ampenv.sync: the units are 1/16 notes of the tempo (ENV-003)", "[ampenv]")
{
    CHECK(envSeconds(EnvStage::Attack, 20, true, 120.0) == Catch::Approx(0.125));  // one 1/16 at 120 bpm
    CHECK(envSeconds(EnvStage::Release, 92, true, 60.0) == Catch::Approx(4.0));    // 16 × 1/16 = a bar at 60 bpm
    CHECK(envSeconds(EnvStage::Hold, 126, true, 120.0) == Catch::Approx(8.0));     // 64 × 1/16 = 4 bars
    CHECK(envSeconds(EnvStage::Attack, 72, true, 5.0) == envSeconds(EnvStage::Attack, 72, true, 20.0)); // clamped
}

TEST_CASE("ampenv.format: captions of the stage values", "[ampenv]")
{
    char buf[16];
    auto f = [&](EnvStage s, int i, bool sync = false)
    {
        const int n = formatEnvTime(s, static_cast<std::uint8_t>(i), sync, buf, sizeof buf);
        return std::string(buf, static_cast<std::size_t>(n));
    };
    CHECK(f(EnvStage::Attack, 0) == "0 ms");
    CHECK(f(EnvStage::Attack, 1) == "6.2 ms");
    CHECK(f(EnvStage::Hold, 18) == "112 ms");
    CHECK(f(EnvStage::Attack, 64) == "1.12 s");
    CHECK(f(EnvStage::Attack, 127) == "8.00 s");
    CHECK(f(EnvStage::Hold, 128) == "INF");
    CHECK(f(EnvStage::Release, 126) == "8.00 s");
    CHECK(f(EnvStage::Release, 20, true) == "1 ST");
    CHECK(f(EnvStage::Release, 1, true) == "0.05 ST");
}
