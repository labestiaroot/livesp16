// SPEC-RED-01C: DAC7811 50 ms IIR slew, ExponentialLut vs Cubic, H-05 write-only pins & clamp [4..3276].
#include "platform/imx6/panel/AnalogBoard.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <limits>

using platform::imx6::panel::AnalogBoard;

TEST_CASE("panel: DAC7811 curve modes, clamp [4..3276], H-05 pins and active-low select", "[panel][fuzz][red01]")
{
    CHECK(AnalogBoard::kDacMin == 4);
    CHECK(AnalogBoard::kDacMax == 3276);
    CHECK(AnalogBoard::kSlewTauMs == 50.0f);
    CHECK(AnalogBoard::kWriteOnlyPins == std::array<int, 5>{5, 93, 126, 133, 134});
    CHECK(AnalogBoard::selectLevel(true) == 0);
    CHECK(AnalogBoard::selectLevel(false) == 1);
    CHECK(AnalogBoard::dacWriteOk(0));
    CHECK(AnalogBoard::dacWriteOk(2));
    CHECK_FALSE(AnalogBoard::dacWriteOk(-1));

    for (auto mode : {AnalogBoard::DacCurveMode::ExponentialLut, AnalogBoard::DacCurveMode::Cubic})
    {
        unsigned prev = 0;
        for (int i = 0; i <= 1023; ++i)
        {
            const unsigned code = AnalogBoard::dacCode(i, mode);
            REQUIRE(code >= static_cast<unsigned>(AnalogBoard::kDacMin));
            REQUIRE(code <= static_cast<unsigned>(AnalogBoard::kDacMax));
            REQUIRE(code >= prev);
            prev = code;
        }
        CHECK(AnalogBoard::dacCode(0, mode) == static_cast<unsigned>(AnalogBoard::kDacMin));
        CHECK(AnalogBoard::dacCode(1023, mode) == static_cast<unsigned>(AnalogBoard::kDacMax));

        // Adversarial out-of-range integer fuzzing
        for (int bad : {-100000, -1, 1024, 999999, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()})
        {
            const unsigned c = AnalogBoard::dacCode(bad, mode);
            CHECK(c >= static_cast<unsigned>(AnalogBoard::kDacMin));
            CHECK(c <= static_cast<unsigned>(AnalogBoard::kDacMax));
        }
    }

    AnalogBoard board;
    board.setEnabled(true);
    board.setLoop(true);
    board.setLimit(true);
    board.setDacCurveMode(AnalogBoard::DacCurveMode::ExponentialLut);
    CHECK(board.enabled());
    CHECK(board.loop());
    CHECK(board.dacCurveMode() == AnalogBoard::DacCurveMode::ExponentialLut);
    // H-05: unwritten pins stay -1 in RAM shadow; attempting write without /dev/gpiodrv on host never crashes.
    for (int pin : AnalogBoard::kWriteOnlyPins)
        CHECK(board.shadowPin(pin) == -1);
    CHECK(board.shadowPin(999) == -1);
    board.setFilterIn(true);
    board.setHpCutoff(512);
}
