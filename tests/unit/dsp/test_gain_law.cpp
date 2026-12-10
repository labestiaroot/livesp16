// Gain law of the 0-127 level controls (01-architecture/audio-engine.md "Gain law").
#include "dsp/GainLaw.h"

#include <catch_amalgamated.hpp>

#include <bit>
#include <cstdint>
#include <limits>

using dsp::GainLaw;

TEST_CASE("gain law anchors", "[gainlaw]")
{
    CHECK(GainLaw::gainExact(0) == 0.0);
    CHECK(GainLaw::gainExact(100) == Catch::Approx(1.0));         // index 100 = 0 dB (default)
    CHECK(GainLaw::gainExact(127) == Catch::Approx(2.0).epsilon(1e-9)); // 127 = x2 (+6.02 dB)
    CHECK(GainLaw::decibels(1) == Catch::Approx(-54.0));
    CHECK(GainLaw::decibels(9) == Catch::Approx(-41.0));
    CHECK(GainLaw::gainExact(50) == Catch::Approx(0.25)); // (i/100)^2
}

TEST_CASE("gain law is monotonic and the table matches the formula", "[gainlaw]")
{
    for (int i = 1; i <= 127; ++i)
    {
        CHECK(GainLaw::gainExact(i) > GainLaw::gainExact(i - 1));
        CHECK(GainLaw::gain(i) == Catch::Approx(GainLaw::gainExact(i)).epsilon(1e-6));
    }
    CHECK(GainLaw::gain(-5) == 0.0f);
    CHECK(GainLaw::gain(500) == GainLaw::gain(127));
}

TEST_CASE("gain law constexpr bit-table matches IEEE-754 anchors and exact float cast bit-for-bit", "[gainlaw]")
{
    static_assert(std::bit_cast<std::uint32_t>(GainLaw::kGainBits[0]) == 0x00000000u);
    static_assert(GainLaw::kGainBits[50] == 0x3e800000u);
    static_assert(GainLaw::kGainBits[100] == 0x3f800000u);
    static_assert(GainLaw::kGainBits[127] == 0x40000000u);

    CHECK(std::bit_cast<std::uint32_t>(GainLaw::gain(0)) == 0x00000000u);
    CHECK(std::bit_cast<std::uint32_t>(GainLaw::gain(50)) == 0x3e800000u);
    CHECK(std::bit_cast<std::uint32_t>(GainLaw::gain(100)) == 0x3f800000u);
    CHECK(std::bit_cast<std::uint32_t>(GainLaw::gain(127)) == 0x40000000u);

    for (int i = 0; i <= GainLaw::kMaxIndex; ++i)
    {
        const auto tableBits = std::bit_cast<std::uint32_t>(GainLaw::gain(i));
        const auto exactBits = std::bit_cast<std::uint32_t>(static_cast<float>(GainLaw::gainExact(i)));
        INFO("index " << i);
        CHECK(tableBits == exactBits);
    }

    CHECK(std::bit_cast<std::uint32_t>(GainLaw::gain(-1.0f)) == 0x00000000u);
    CHECK(std::bit_cast<std::uint32_t>(GainLaw::gain(200.0f)) == 0x40000000u);
    CHECK(std::bit_cast<std::uint32_t>(GainLaw::gain(std::numeric_limits<float>::quiet_NaN())) == 0x00000000u);
    CHECK(std::bit_cast<std::uint32_t>(GainLaw::gain(std::numeric_limits<float>::infinity())) == 0x00000000u);
}
