// The unit's screen arithmetic: RGB565 conversion of the soft surface and the backlight's raw values.
#include "platform/imx6/io/ScreenMath.h"

#include <catch_amalgamated.hpp>

#include <array>

using namespace platform::imx6::io;

TEST_CASE("XRGB8888 rows convert to RGB565 by dropping the low bits")
{
    const std::array<std::uint32_t, 5> in {0x00ffffffu, 0x00000000u, 0x00ff0000u, 0x0000ff00u, 0xff0000ffu};
    std::array<std::uint16_t, 5> out {};
    toRgb565(in.data(), out.data(), static_cast<int>(in.size()));
    CHECK(out[0] == 0xffff);
    CHECK(out[1] == 0x0000);
    CHECK(out[2] == 0xf800);
    CHECK(out[3] == 0x07e0);
    CHECK(out[4] == 0x001f); // the X byte is ignored
    std::array<std::uint16_t, 1> mid {};
    const std::uint32_t grey = 0x00848284u; // 0x84 → 5 bits 16, 0x82 → 6 bits 32
    toRgb565(&grey, mid.data(), 1);
    CHECK(mid[0] == static_cast<std::uint16_t>((16u << 11) | (32u << 5) | 16u));
}

TEST_CASE("The backlight's raw value: rounded, never black above zero, clamped")
{
    CHECK(backlightValue(1.0f, 248) == 248);
    CHECK(backlightValue(0.5f, 248) == 124);
    CHECK(backlightValue(0.0f, 248) == 0);
    CHECK(backlightValue(0.001f, 248) == 1);
    CHECK(backlightValue(2.0f, 7) == 7);
    CHECK(backlightValue(-1.0f, 7) == 0);
    CHECK(backlightValue(0.5f, 0) == 0); // no device
}

#include "platform/imx6/io/TouchCalibrationFile.h"
#include "platform/imx6/io/TouchDecoder.h"

TEST_CASE("The saved touch calibration round-trips and refuses damaged or impossible maps")
{
    const auto factory = factoryTouchCalibration();
    const auto text = formatTouchCalibration(factory);
    const auto back = parseTouchCalibration(text);
    REQUIRE(back.has_value());
    CHECK(back->a == Catch::Approx(factory.a));
    CHECK(back->b == Catch::Approx(factory.b));
    CHECK(back->c == Catch::Approx(factory.c));
    CHECK(back->d == Catch::Approx(factory.d));
    CHECK(back->e == Catch::Approx(factory.e));
    CHECK(back->f == Catch::Approx(factory.f));

    CHECK_FALSE(parseTouchCalibration(""));
    CHECK_FALSE(parseTouchCalibration("1 0 0 0 1 0\n"));                                  // no header
    CHECK_FALSE(parseTouchCalibration("livesp16-touch-calibration 1\n1 0 0 0 1\n"));     // five numbers
    CHECK_FALSE(parseTouchCalibration("livesp16-touch-calibration 1\n1 0 0 nan 1 0\n")); // not finite
    CHECK_FALSE(parseTouchCalibration("livesp16-touch-calibration 1\n1 2 0 2 4 0\n"));   // folded flat
    CHECK_FALSE(parseTouchCalibration("livesp16-touch-calibration 1\n1 0 5000 0 1 0\n")); // centre off the screen
}
