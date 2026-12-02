// The unit's screen arithmetic: RGB565 conversion of the soft surface and the backlight's raw values.
#include "platform/imx6/io/ScreenMath.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <vector>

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

TEST_CASE("XRGB8888 toRgb565 matches toRgb565Scalar bit-for-bit across aligned and tail pixel counts",
          "[imx6][screen]")
{
    constexpr std::array<std::uint32_t, 6> kExtremes {
        0x00000000u, 0xffffffffu, 0x00ff0000u, 0x0000ff00u, 0x000000ffu, 0x12345678u,
    };
    constexpr std::array<int, 10> kSizes {0, 1, 7, 15, 16, 17, 31, 32, 33, 800};

    // Zero-pixel call must be a clean no-op even with null pointers.
    toRgb565(nullptr, nullptr, 0);
    toRgb565Scalar(nullptr, nullptr, 0);

    for (const int pixels : kSizes)
    {
        INFO("pixels=" << pixels);
        std::vector<std::uint32_t> src(static_cast<std::size_t>(pixels));
        for (int i = 0; i < pixels; ++i)
        {
            if (i < static_cast<int>(kExtremes.size()))
            {
                src[static_cast<std::size_t>(i)] = kExtremes[static_cast<std::size_t>(i)];
            }
            else
            {
                const std::uint32_t x = static_cast<std::uint32_t>((i * 53) & 0xff) << 24;
                const std::uint32_t r = static_cast<std::uint32_t>((i * 19 + 7) & 0xff) << 16;
                const std::uint32_t g = static_cast<std::uint32_t>((i * 37 + 11) & 0xff) << 8;
                const std::uint32_t b = static_cast<std::uint32_t>((i * 61 + 23) & 0xff);
                src[static_cast<std::size_t>(i)] = x | r | g | b;
            }
        }

        constexpr std::uint16_t kSentinel = 0xA55Au;
        std::vector<std::uint16_t> outSimd(static_cast<std::size_t>(pixels) + 2u, kSentinel);
        std::vector<std::uint16_t> outScalar(static_cast<std::size_t>(pixels) + 2u, kSentinel);

        toRgb565(src.data(), outSimd.data(), pixels);
        toRgb565Scalar(src.data(), outScalar.data(), pixels);

        for (int i = 0; i < pixels; ++i)
        {
            INFO("i=" << i << " src=" << src[static_cast<std::size_t>(i)]);
            REQUIRE(outSimd[static_cast<std::size_t>(i)] == outScalar[static_cast<std::size_t>(i)]);
        }
        CHECK(outSimd[static_cast<std::size_t>(pixels)] == kSentinel);
        CHECK(outSimd[static_cast<std::size_t>(pixels) + 1u] == kSentinel);
        CHECK(outScalar[static_cast<std::size_t>(pixels)] == kSentinel);
        CHECK(outScalar[static_cast<std::size_t>(pixels) + 1u] == kSentinel);
    }
}
