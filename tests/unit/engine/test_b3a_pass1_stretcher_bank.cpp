#include "engine/voice/stretch/StretcherBank.h"

#include <catch_amalgamated.hpp>

#include <cstdint>

using namespace engine::voice::stretch;

TEST_CASE("b3a.stretcher_bank: 32 lanes acquire/release with full 0xFFFFFFFF mask", "[b3a][engine][stretch]")
{
    StretcherBank unprepared;
    CHECK(unprepared.acquireLane() == -1);

    StretcherBank bank;
    bank.prepare(44100.0, 64);

    CHECK(bank.leasedLanesMask() == 0u);

    for (int i = 0; i < StretcherBank::kLanes; ++i)
    {
        const int lane = bank.acquireLane();
        REQUIRE(lane == i);
    }

    CHECK(bank.leasedLanesMask() == 0xFFFFFFFFu);
    CHECK(bank.acquireLane() == -1); // 33rd acquire

    // Release lane 31 (MSB) and a middle lane, verifying UB-free bit shifts.
    bank.releaseLane(31);
    CHECK((bank.leasedLanesMask() & (std::uint32_t{1} << 31)) == 0u);
    CHECK(bank.leasedLanesMask() == 0x7FFFFFFFu);
    CHECK(bank.acquireLane() == 31);
    CHECK(bank.leasedLanesMask() == 0xFFFFFFFFu);

    bank.releaseLane(7);
    CHECK((bank.leasedLanesMask() & (std::uint32_t{1} << 7)) == 0u);
    CHECK(bank.acquireLane() == 7);
    CHECK(bank.leasedLanesMask() == 0xFFFFFFFFu);

    // Release all and verify mask clears; external hold blocks lane acquisition.
    for (int i = 0; i < StretcherBank::kLanes; ++i)
        bank.releaseLane(i);
    CHECK(bank.leasedLanesMask() == 0u);

    bank.setExternalHold(true);
    CHECK(bank.acquireLane() == -1);
    CHECK(bank.leasedLanesMask() == 0u);
    bank.setExternalHold(false);

    // Out-of-range release is a no-op.
    bank.releaseLane(-1);
    bank.releaseLane(StretcherBank::kLanes);
    CHECK(bank.leasedLanesMask() == 0u);
}

TEST_CASE("b3a.stretcher_bank: calibrated governor deadline is 1445442 cycles", "[b3a][engine][stretch][governor]")
{
    constexpr auto cfg = GovernorConfig::cortexA9Calibrated();
    STATIC_REQUIRE(cfg.deadlineCycles == 1445442.0);
    CHECK(cfg.voiceCycles[0] == 15200.0);
    CHECK(cfg.voiceCycles[1] == 11400.0);

    constexpr auto post = GovernorConfig::postE1DCalibrated();
    STATIC_REQUIRE(post.deadlineCycles == 1445442.0);
}
