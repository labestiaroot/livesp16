// The saved touch calibration (TOUCH PANEL CALIBRATION): our own text file in the configuration directory, read at
// start and written whenever a calibration is set. Pure text form here (tested); Imx6Platform does the file I/O.
//
//   livesp16-touch-calibration 1
//   <a> <b> <c> <d> <e> <f>            x' = a·x + b·y + c, y' = d·x + e·y + f (raw → 800 × 480)
#pragma once

#include "hal/Input.h"

#include <optional>
#include <string>
#include <string_view>

namespace platform::imx6::io
{
inline constexpr const char* kTouchCalibrationFile = "touch-calibration";

std::string formatTouchCalibration(const hal::TouchCalibration& c);
// Nothing for a foreign or damaged text, or a map that cannot be a screen's (not finite, folded flat, or sending the
// raw contact rectangle's centre off the screen).
std::optional<hal::TouchCalibration> parseTouchCalibration(std::string_view text);
} // namespace platform::imx6::io
